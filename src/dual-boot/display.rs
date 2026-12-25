use crate::{linux, Choice};
use std::{
    fs::{self, File, OpenOptions},
    io,
    os::{
        fd::AsRawFd,
        unix::fs::{FileTypeExt, MetadataExt},
    },
    path::Path,
};
include!(env!("DUALBOOT_FONT"));

#[repr(C)]
#[derive(Default, Clone)]
struct Fix {
    id: [u8; 16],
    start: usize,
    len: u32,
    kind: u32,
    aux: u32,
    visual: u32,
    xpan: u16,
    ypan: u16,
    ywrap: u16,
    stride: u32,
    mmio: usize,
    mmio_len: u32,
    accel: u32,
    cap: u16,
    reserved: [u16; 2],
}

pub struct Geometry {
    pub width: usize,
    pub height: usize,
    pub stride: usize,
    pub bytes: usize,
    pub offset: usize,
    pub fields: [(u32, u32); 4],
}
pub fn geometry(v: &[u32; 40], stride: usize, len: usize, kind: u32) -> io::Result<Geometry> {
    let error = || io::Error::other("unsupported framebuffer layout");
    let w = v[0] as usize;
    let h = v[1] as usize;
    let bytes = (v[6] / 8) as usize;
    if !(480..=4096).contains(&w)
        || !(480..=8192).contains(&h)
        || !(2..=4).contains(&bytes)
        || v[6] as usize != bytes * 8
        || v[7] != 0
        || v[20] != 0
        || kind != 0
        || len > 128 * 1024 * 1024
    {
        return Err(error());
    }
    if (v[4] as u64 + w as u64) * bytes as u64 > stride as u64
        || (v[5] as u64 + h as u64) * stride as u64 > len as u64
    {
        return Err(error());
    }
    let mut used = 0u32;
    let mut fields = [(0, 0); 4];
    for i in 0..4 {
        let p = 8 + i * 3;
        let (off, bits) = (v[p], v[p + 1]);
        if bits > 8 || off > v[6] || bits > v[6] - off || v[p + 2] != 0 || (i < 3 && bits == 0) {
            return Err(error());
        }
        let mask = if bits == 0 {
            0
        } else {
            ((1u32 << bits) - 1) << off
        };
        if mask & used != 0 {
            return Err(error());
        }
        used |= mask;
        fields[i] = (off, bits);
    }
    Ok(Geometry {
        width: w,
        height: h,
        stride,
        bytes,
        offset: v[5] as usize * stride + v[4] as usize * bytes,
        fields,
    })
}
pub fn device_matches(sys: &Path, node: &Path) -> bool {
    let Some((major, minor)) = fs::read_to_string(sys).ok().and_then(|s| {
        let (a, b) = s.trim().split_once(':')?;
        Some((a.parse::<u64>().ok()?, b.parse::<u64>().ok()?))
    }) else {
        return false;
    };
    let Ok(meta) = fs::metadata(node) else {
        return false;
    };
    let d = meta.rdev();
    let ma = ((d >> 8) & 0xfff) | ((d >> 32) & 0xfffff000);
    let mi = (d & 0xff) | ((d >> 12) & 0xffffff00);
    meta.file_type().is_char_device() && ma == major && mi == minor
}

trait Mode {
    fn var(&self, var: &mut [u32; 40]) -> io::Result<()>;
    fn set(&self, var: &mut [u32; 40]) -> io::Result<()>;
    fn fix(&self, fix: &mut Fix) -> io::Result<()>;
    fn pan(&self, var: &mut [u32; 40]) -> io::Result<()>;
}
impl Mode for File {
    fn var(&self, var: &mut [u32; 40]) -> io::Result<()> {
        linux::check(unsafe { linux::ioctl(self.as_raw_fd(), 0x4600, var.as_mut_ptr()) })
    }
    fn set(&self, var: &mut [u32; 40]) -> io::Result<()> {
        linux::check(unsafe { linux::ioctl(self.as_raw_fd(), 0x4601, var.as_mut_ptr()) })
    }
    fn fix(&self, fix: &mut Fix) -> io::Result<()> {
        linux::check(unsafe { linux::ioctl(self.as_raw_fd(), 0x4602, &mut *fix) })
    }
    fn pan(&self, var: &mut [u32; 40]) -> io::Result<()> {
        linux::check(unsafe { linux::ioctl(self.as_raw_fd(), 0x4606, var.as_mut_ptr()) })
    }
}
const FORCE_NOW: u32 = 128;
fn configure(device: &impl Mode) -> io::Result<(Geometry, [u32; 40], Fix)> {
    let mut var = [0u32; 40];
    device.var(&mut var)?;
    var[4] = 0;
    var[5] = 0;
    var[21] = FORCE_NOW;
    if let Err(e) = device.set(&mut var) {
        linux::log(&format!("display mode set: {e}"));
    }
    let mut fix = Fix::default();
    device.var(&mut var)?;
    device.fix(&mut fix)?;
    linux::log(&format!(
        "display {}x{} virtual {}x{} offset {},{} bpp {} rgba {}:{} {}:{} {}:{} {}:{} stride {} length {} type {} visual {}",
        var[0], var[1], var[2], var[3], var[4], var[5], var[6], var[8], var[9], var[11], var[12],
        var[14], var[15], var[17], var[18], fix.stride, fix.len, fix.kind, fix.visual
    ));
    let geo = geometry(&var, fix.stride as usize, fix.len as usize, fix.kind)?;
    Ok((geo, var, fix))
}
fn push(device: &impl Mode, var: &[u32; 40]) -> io::Result<()> {
    let mut request = *var;
    request[21] = FORCE_NOW;
    device.set(&mut request).or_else(|_| {
        request = *var;
        request[21] = 0;
        device.pan(&mut request)
    })
}

pub struct Display {
    file: File,
    map: *mut u8,
    len: usize,
    pub geo: Geometry,
    var: [u32; 40],
}
impl Display {
    pub fn open() -> io::Result<Self> {
        Self::open_paths(
            Path::new("/sys/class/graphics"),
            &[Path::new("/dev/graphics"), Path::new("/dev")],
        )
    }
    fn open_paths(sys: &Path, roots: &[&Path]) -> io::Result<Self> {
        for root in roots {
            let node = root.join("fb0");
            if device_matches(&sys.join("fb0/dev"), &node) {
                return Self::open_node(&node);
            }
        }
        Err(io::Error::other("primary framebuffer fb0 not found"))
    }
    fn open_node(node: &Path) -> io::Result<Self> {
        let file = OpenOptions::new().read(true).write(true).open(node)?;
        let (geo, var, fix) = configure(&file)?;
        let len = fix.len as usize;
        let p = unsafe { linux::mmap(std::ptr::null_mut(), len, 3, 1, file.as_raw_fd(), 0) };
        if p as isize == -1 {
            return Err(io::Error::last_os_error());
        }
        let d = Self {
            file,
            map: p.cast(),
            len,
            geo,
            var,
        };
        linux::check(unsafe { linux::ioctl(d.file.as_raw_fd(), 0x4611, 0) })
            .map_err(|e| io::Error::other(format!("display unblank: {e}")))?;
        Ok(d)
    }
    pub fn render(&mut self, selection: Choice, remaining: u64) -> io::Result<()> {
        let mut pixels = vec![0u8; self.geo.stride * self.geo.height];
        paint(&mut pixels, &self.geo, selection, remaining);
        for y in 0..self.geo.height {
            let a = y * self.geo.stride;
            let width = self.geo.width * self.geo.bytes;
            unsafe {
                std::ptr::copy_nonoverlapping(
                    pixels[a..a + width].as_ptr(),
                    self.map.add(self.geo.offset + a),
                    width,
                );
            }
        }
        push(&self.file, &self.var).map_err(|e| io::Error::other(format!("display update: {e}")))
    }
}
impl Drop for Display {
    fn drop(&mut self) {
        unsafe {
            linux::munmap(self.map.cast(), self.len);
        }
    }
}

pub fn option_rect(width: usize, height: usize, row: usize) -> (usize, usize, usize, usize) {
    (
        width / 12,
        height / 3 + row * (height / 7),
        width * 5 / 6,
        height / 9,
    )
}
pub fn hit(width: usize, height: usize, x: usize, y: usize) -> Option<usize> {
    (0..2).find(|r| {
        let (a, b, w, h) = option_rect(width, height, *r);
        x >= a && x < a + w && y >= b && y < b + h
    })
}
fn pixel(out: &mut [u8], g: &Geometry, x: usize, y: usize, color: [u8; 3]) {
    if x >= g.width || y >= g.height {
        return;
    }
    let mut p = 0u32;
    for (i, (off, bits)) in g.fields.iter().enumerate() {
        if *bits > 0 {
            let c = if i == 3 { 255 } else { color[i] as u32 };
            p |= ((c * ((1 << bits) - 1) + 127) / 255) << off;
        }
    }
    let at = y * g.stride + x * g.bytes;
    out[at..at + g.bytes].copy_from_slice(&p.to_le_bytes()[..g.bytes]);
}
fn rect(out: &mut [u8], g: &Geometry, r: (usize, usize, usize, usize), color: [u8; 3]) {
    for y in r.1..r.1 + r.3 {
        for x in r.0..r.0 + r.2 {
            pixel(out, g, x, y, color);
        }
    }
}
fn text(out: &mut [u8], g: &Geometry, x: usize, y: usize, s: &str, scale: usize, color: [u8; 3]) {
    for (i, c) in s.bytes().enumerate() {
        if !(32..128).contains(&c) {
            continue;
        }
        for yy in 0..22 {
            for xx in 0..12 {
                if FONT[(c - 32) as usize][yy] & (1 << xx) != 0 {
                    rect(
                        out,
                        g,
                        (
                            x + i * 12 * scale + xx * scale,
                            y + yy * scale,
                            scale,
                            scale,
                        ),
                        color,
                    );
                }
            }
        }
    }
}
pub fn paint(out: &mut [u8], g: &Geometry, selection: Choice, remaining: u64) {
    out.fill(0);
    let scale = (g.width / 480).min(g.height / 480).clamp(1, 3);
    let left = g.width / 12;
    text(
        out,
        g,
        left,
        g.height / 7,
        "RECOVERY BOOT MENU",
        scale,
        [235, 238, 242],
    );
    for (row, label) in ["Recovery (Default)", "TTY"].iter().enumerate() {
        let r = option_rect(g.width, g.height, row);
        let selected = (row == 0) == (selection == Choice::Recovery);
        rect(
            out,
            g,
            r,
            if selected { [30, 42, 55] } else { [14, 17, 22] },
        );
        if selected {
            rect(out, g, (r.0, r.1, 4 * scale, r.3), [83, 181, 235]);
        }
        text(
            out,
            g,
            r.0 + 16 * scale,
            r.1 + (r.3 - 22 * scale) / 2,
            label,
            scale,
            [235, 238, 242],
        );
    }
    let y = g.height * 2 / 3;
    for (i, line) in [
        format!("Recovery in {remaining}s"),
        "Vol +/-: move   Power: confirm".into(),
        "Touch an option to boot".into(),
        "Both volume keys: Recovery".into(),
    ]
    .iter()
    .enumerate()
    {
        text(
            out,
            g,
            left,
            y + i * 30 * scale,
            line,
            scale,
            [180, 190, 200],
        );
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::{Cell, RefCell};
    struct Decon {
        var: RefCell<[u32; 40]>,
        visual: Cell<u32>,
        on: Cell<bool>,
        frames: Cell<u32>,
        broken_set: bool,
    }
    fn decon() -> Decon {
        let mut v = [0u32; 40];
        (v[0], v[1], v[2], v[3], v[6]) = (1080, 2400, 1080, 4800, 32);
        (v[8], v[9], v[11], v[12], v[15], v[17], v[18]) = (16, 8, 8, 8, 8, 24, 8);
        Decon {
            var: RefCell::new(v),
            visual: Cell::new(0),
            on: Cell::new(false),
            frames: Cell::new(0),
            broken_set: false,
        }
    }
    impl Mode for Decon {
        fn var(&self, var: &mut [u32; 40]) -> io::Result<()> {
            *var = *self.var.borrow();
            Ok(())
        }
        fn set(&self, var: &mut [u32; 40]) -> io::Result<()> {
            if self.broken_set {
                return Err(io::Error::from_raw_os_error(22));
            }
            if var[21] & 128 == 0 && *var == *self.var.borrow() {
                return Ok(());
            }
            *self.var.borrow_mut() = *var;
            self.visual.set(2);
            self.pan(var)
        }
        fn fix(&self, fix: &mut Fix) -> io::Result<()> {
            *fix = Fix {
                len: 20_738_048,
                stride: 4320,
                visual: self.visual.get(),
                ..Fix::default()
            };
            Ok(())
        }
        fn pan(&self, _: &mut [u32; 40]) -> io::Result<()> {
            if self.on.get() {
                self.frames.set(self.frames.get() + 1);
            }
            Ok(())
        }
    }
    #[test]
    fn phone_panel_reports_no_visual_until_mode_set() {
        let d = decon();
        let mut same = *d.var.borrow();
        d.set(&mut same).unwrap();
        assert_eq!(d.visual.get(), 0);
        let (geo, var, fix) = configure(&d).unwrap();
        assert_eq!((geo.width, geo.height, geo.stride), (1080, 2400, 4320));
        assert_eq!((geo.offset, fix.visual), (0, 2));
        push(&d, &var).unwrap();
        assert_eq!(d.frames.get(), 0);
        d.on.set(true);
        for shown in 1..=3 {
            push(&d, &var).unwrap();
            assert_eq!(d.frames.get(), shown);
        }
    }
    #[test]
    fn refused_mode_set_still_draws() {
        let mut d = decon();
        d.broken_set = true;
        d.on.set(true);
        let (_, var, fix) = configure(&d).unwrap();
        assert_eq!(fix.visual, 0);
        push(&d, &var).unwrap();
        assert_eq!(d.frames.get(), 1);
    }
    #[test]
    fn external_display_is_never_selected() {
        let dir = std::env::temp_dir().join(format!("dualboot-external-{}", std::process::id()));
        fs::create_dir_all(dir.join("fb1")).unwrap();
        fs::write(dir.join("fb1/dev"), "1:3\n").unwrap();
        fs::create_dir(dir.join("nodes")).unwrap();
        std::os::unix::fs::symlink("/dev/null", dir.join("nodes/fb1")).unwrap();
        let error = Display::open_paths(&dir, &[&dir.join("nodes")])
            .err()
            .unwrap();
        assert!(error.to_string().contains("fb0 not found"));
        fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn missing_and_failed_display() {
        let dir = std::env::temp_dir().join(format!("dualboot-display-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        assert!(Display::open_paths(&dir, &[&dir]).is_err());
        fs::create_dir(dir.join("fb0")).unwrap();
        fs::write(dir.join("fb0/dev"), "1:3\n").unwrap();
        fs::create_dir(dir.join("nodes")).unwrap();
        std::os::unix::fs::symlink("/dev/null", dir.join("nodes/fb0")).unwrap();
        assert!(Display::open_paths(&dir, &[&dir.join("nodes")]).is_err());
        fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn bounds_formats_and_hitboxes() {
        assert_eq!(std::mem::size_of::<Fix>(), 80);
        for bits in [16, 24, 32] {
            let mut v = [0u32; 40];
            v[0] = 480;
            v[1] = 800;
            v[6] = bits;
            v[8] = if bits == 16 { 11 } else { 16 };
            v[9] = if bits == 16 { 5 } else { 8 };
            v[11] = if bits == 16 { 5 } else { 8 };
            v[12] = if bits == 16 { 6 } else { 8 };
            v[15] = if bits == 16 { 5 } else { 8 };
            let stride = 480 * (bits / 8) as usize + 16;
            let g = geometry(&v, stride, stride * 800, 0).unwrap();
            let mut data = vec![0x55; stride * 800 + 64];
            paint(&mut data[..stride * 800], &g, Choice::Recovery, 10);
            assert!(data[stride * 800..].iter().all(|b| *b == 0x55));
            v[5] = 1;
            assert!(geometry(&v, stride, stride * 800, 0).is_err());
        }
        let (x, y, w, h) = option_rect(1080, 2400, 1);
        assert_eq!(hit(1080, 2400, x + w / 2, y + h / 2), Some(1));
        assert_eq!(hit(1080, 2400, 0, 0), None);
    }
}
