use crate::{display, linux};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read},
    os::{fd::AsRawFd, unix::fs::OpenOptionsExt},
    path::Path,
};
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    None,
    Previous,
    Next,
    Confirm,
    Touch(usize),
    Emergency,
}
#[repr(C)]
#[derive(Default)]
struct Event {
    sec: i64,
    usec: i64,
    kind: u16,
    code: u16,
    value: i32,
}
#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Axis {
    value: i32,
    min: i32,
    max: i32,
    fuzz: i32,
    flat: i32,
    resolution: i32,
}
pub fn scale(value: i32, min: i32, max: i32, pixels: usize) -> Option<usize> {
    if max <= min || value < min || value > max || pixels == 0 {
        return None;
    }
    Some(((value as i64 - min as i64) * (pixels as i64 - 1) / (max as i64 - min as i64)) as usize)
}
fn bit(b: &[u8], i: usize) -> bool {
    b.get(i / 8)
        .map(|n| n & (1 << (i % 8)) != 0)
        .unwrap_or(false)
}
struct Device {
    file: File,
    up: bool,
    down: bool,
    power: bool,
    keys: bool,
    touch: bool,
    mt: bool,
    slot: i32,
    tracking: bool,
    was_touch: bool,
    x: Option<i32>,
    y: Option<i32>,
    axes: [Axis; 2],
    pressed: Option<usize>,
    dropped: bool,
}

impl Device {
    fn resync(&mut self) {
        let mut held = [0u8; 96];
        let mut slot = Axis::default();
        unsafe {
            linux::ioctl(
                self.file.as_raw_fd(),
                linux::ior(b'E' as u32, 0x18, held.len()),
                held.as_mut_ptr(),
            );
            linux::ioctl(
                self.file.as_raw_fd(),
                linux::ior(b'E' as u32, 0x40 + 0x2f, std::mem::size_of::<Axis>()),
                &mut slot,
            );
        }
        self.up = bit(&held, 115);
        self.down = bit(&held, 114);
        self.power = bit(&held, 116);
        self.slot = slot.value;
        self.tracking = false;
        self.was_touch = false;
        self.x = None;
        self.y = None;
        self.pressed = None;
        self.dropped = false;
    }
    fn event(&mut self, ev: &Event, width: usize, height: usize) -> io::Result<Action> {
        let mut action = Action::None;
        if ev.kind == 0 && ev.code == 3 {
            self.dropped = true;
            return Ok(Action::None);
        }
        if self.dropped {
            if ev.kind == 0 && ev.code == 0 {
                self.resync();
            }
            return Ok(Action::None);
        }
        if ev.kind == 1 && self.keys && [114, 115, 116].contains(&ev.code) {
            let state = match ev.code {
                114 => &mut self.down,
                115 => &mut self.up,
                _ => &mut self.power,
            };
            let prior = *state;
            *state = ev.value != 0;
            if ev.value == 1 && !prior {
                action = match ev.code {
                    115 => Action::Previous,
                    114 => Action::Next,
                    _ => Action::Confirm,
                };
            }
        }
        if self.touch {
            if self.mt && ev.kind == 3 && ev.code == 0x2f {
                self.slot = ev.value;
            }
            if ev.kind == 3 && (!self.mt || self.slot == 0) {
                if ev.code == if self.mt { 0x35 } else { 0 } {
                    self.x = Some(ev.value);
                }
                if ev.code == if self.mt { 0x36 } else { 1 } {
                    self.y = Some(ev.value);
                }
                if self.mt && ev.code == 0x39 {
                    self.tracking = ev.value >= 0;
                    if self.tracking {
                        self.x = None;
                        self.y = None;
                    }
                }
            }
            if !self.mt && ev.kind == 1 && ev.code == 330 {
                self.tracking = ev.value != 0;
            }
            if ev.kind == 0 && ev.code == 0 {
                let row = self
                    .x
                    .zip(self.y)
                    .and_then(|(x, y)| {
                        Some((
                            scale(x, self.axes[0].min, self.axes[0].max, width)?,
                            scale(y, self.axes[1].min, self.axes[1].max, height)?,
                        ))
                    })
                    .and_then(|(x, y)| display::hit(width, height, x, y));
                if self.tracking && !self.was_touch {
                    self.pressed = row;
                }
                if !self.tracking && self.was_touch {
                    if row == self.pressed {
                        if let Some(r) = row {
                            action = Action::Touch(r);
                        }
                    }
                    self.pressed = None;
                    self.x = None;
                    self.y = None;
                }
                self.was_touch = self.tracking;
            }
        }
        if self.up && self.down {
            return Ok(Action::Emergency);
        }
        Ok(action)
    }
}

pub struct Input {
    devices: Vec<Device>,
    width: usize,
    height: usize,
}
impl Input {
    pub fn open(width: usize, height: usize) -> io::Result<Self> {
        Self::open_paths(
            width,
            height,
            Path::new("/sys/class/input"),
            Path::new("/dev/input"),
        )
    }
    fn open_paths(width: usize, height: usize, sys: &Path, dev: &Path) -> io::Result<Self> {
        let mut devices = Vec::new();
        let (mut up, mut down, mut power, mut touch) = (false, false, false, false);
        for entry in fs::read_dir(sys)?.flatten() {
            if devices.len() >= 32 {
                break;
            }
            let name = entry.file_name();
            let Some(name) = name.to_str() else { continue };
            if !name.starts_with("event") {
                continue;
            }
            let node = dev.join(name);
            if !display::device_matches(&entry.path().join("dev"), &node) {
                continue;
            }
            let Ok(file) = OpenOptions::new().read(true).custom_flags(2048).open(node) else {
                continue;
            };
            let fd = file.as_raw_fd();
            let mut keys = [0u8; 96];
            let mut abs = [0u8; 8];
            let mut props = [0u8; 8];
            let mut held = [0u8; 96];
            unsafe {
                linux::ioctl(
                    fd,
                    linux::ior(b'E' as u32, 0x21, keys.len()),
                    keys.as_mut_ptr(),
                );
                linux::ioctl(
                    fd,
                    linux::ior(b'E' as u32, 0x23, abs.len()),
                    abs.as_mut_ptr(),
                );
                linux::ioctl(
                    fd,
                    linux::ior(b'E' as u32, 0x09, props.len()),
                    props.as_mut_ptr(),
                );
                linux::ioctl(
                    fd,
                    linux::ior(b'E' as u32, 0x18, held.len()),
                    held.as_mut_ptr(),
                );
            }
            let mt = bit(&abs, 0x35) && bit(&abs, 0x36) && bit(&abs, 0x39) && bit(&abs, 0x2f);
            let single = bit(&abs, 0) && bit(&abs, 1) && bit(&keys, 330);
            let mut istouch = bit(&props, 1) && (mt || single);
            let haskeys = bit(&keys, 114) || bit(&keys, 115) || bit(&keys, 116);
            let mut axes = [Axis::default(); 2];
            if istouch {
                for (i, a) in axes.iter_mut().enumerate() {
                    if unsafe {
                        linux::ioctl(
                            fd,
                            linux::ior(
                                b'E' as u32,
                                0x40 + if mt { 0x35 + i as u32 } else { i as u32 },
                                std::mem::size_of::<Axis>(),
                            ),
                            &mut *a,
                        )
                    } < 0
                        || a.max <= a.min
                    {
                        istouch = false;
                    }
                }
            }
            if !haskeys && !istouch {
                continue;
            }
            up |= bit(&keys, 115);
            down |= bit(&keys, 114);
            power |= bit(&keys, 116);
            touch |= istouch;
            devices.push(Device {
                file,
                up: bit(&held, 115),
                down: bit(&held, 114),
                power: bit(&held, 116),
                keys: haskeys,
                touch: istouch,
                mt,
                slot: 0,
                tracking: false,
                was_touch: false,
                x: None,
                y: None,
                axes,
                pressed: None,
                dropped: false,
            });
        }
        linux::log(&format!(
            "input devices {} touch {touch} volume-up {up} volume-down {down} power {power}",
            devices.len()
        ));
        if !(touch || (up && down && power)) {
            return Err(io::Error::other("no complete navigation input"));
        }
        Ok(Self {
            devices,
            width,
            height,
        })
    }
    pub fn poll(&mut self) -> io::Result<Action> {
        let mut action = Action::None;
        let mut lost = Vec::new();
        for (index, d) in self.devices.iter_mut().enumerate() {
            for _ in 0..64 {
                let mut ev = Event::default();
                let buf = unsafe {
                    std::slice::from_raw_parts_mut(
                        (&mut ev as *mut Event).cast::<u8>(),
                        std::mem::size_of::<Event>(),
                    )
                };
                match d.file.read(buf) {
                    Ok(0) => {
                        lost.push(index);
                        break;
                    }
                    Ok(n) if n != buf.len() => return Err(io::Error::other("partial evdev event")),
                    Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
                    Err(e) => {
                        linux::log(&format!("input device lost: {e}"));
                        lost.push(index);
                        break;
                    }
                    _ => {}
                }
                let next = d.event(&ev, self.width, self.height)?;
                if next == Action::Emergency
                    || (action != Action::Emergency && next != Action::None)
                {
                    action = next;
                }
            }
        }
        for index in lost.into_iter().rev() {
            self.devices.remove(index);
        }
        if self.devices.is_empty() {
            return Err(io::Error::other("every input device disconnected"));
        }
        if self.devices.iter().any(|d| d.up) && self.devices.iter().any(|d| d.down) {
            return Ok(Action::Emergency);
        }
        Ok(action)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn missing_and_failed_input() {
        let dir = std::env::temp_dir().join(format!("dualboot-input-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        assert!(Input::open_paths(1080, 2400, &dir, &dir).is_err());
        fs::create_dir(dir.join("event0")).unwrap();
        fs::write(dir.join("event0/dev"), "1:3\n").unwrap();
        fs::create_dir(dir.join("nodes")).unwrap();
        std::os::unix::fs::symlink("/dev/null", dir.join("nodes/event0")).unwrap();
        assert!(Input::open_paths(1080, 2400, &dir, &dir.join("nodes")).is_err());
        fs::remove_dir_all(dir).unwrap();
    }
    fn device(mt: bool) -> Device {
        Device {
            file: File::open("/dev/null").unwrap(),
            up: false,
            down: false,
            power: false,
            keys: true,
            touch: true,
            mt,
            slot: 0,
            tracking: false,
            was_touch: false,
            x: None,
            y: None,
            axes: [Axis {
                min: 0,
                max: 1000,
                ..Axis::default()
            }; 2],
            pressed: None,
            dropped: false,
        }
    }
    fn ev(d: &mut Device, kind: u16, code: u16, value: i32) -> Action {
        d.event(
            &Event {
                kind,
                code,
                value,
                ..Event::default()
            },
            1000,
            1000,
        )
        .unwrap()
    }
    #[test]
    fn coordinates() {
        assert_eq!(scale(500, 100, 1100, 1080), Some(431));
        assert_eq!(scale(1100, 100, 1100, 1080), Some(1079));
        assert_eq!(scale(-1, 0, 100, 1080), None);
        assert_eq!(scale(10, 1, 1, 1080), None);
    }
    #[test]
    fn physical_keys_and_held_power() {
        let mut d = device(false);
        assert_eq!(ev(&mut d, 1, 115, 1), Action::Previous);
        assert_eq!(ev(&mut d, 1, 115, 0), Action::None);
        assert_eq!(ev(&mut d, 1, 114, 1), Action::Next);
        assert_eq!(ev(&mut d, 1, 115, 1), Action::Emergency);
        ev(&mut d, 1, 114, 0);
        ev(&mut d, 1, 115, 0);
        d.power = true;
        assert_eq!(ev(&mut d, 1, 116, 1), Action::None);
        ev(&mut d, 1, 116, 0);
        assert_eq!(ev(&mut d, 1, 116, 1), Action::Confirm);
        assert_eq!(ev(&mut d, 1, 116, 2), Action::None);
    }
    #[test]
    fn single_touch_and_multitouch() {
        for mt in [false, true] {
            for (row, y) in [(0, 375), (1, 520)] {
                let mut d = device(mt);
                if mt {
                    ev(&mut d, 3, 0x2f, 0);
                    ev(&mut d, 3, 0x39, 42);
                } else {
                    ev(&mut d, 1, 330, 1);
                }
                ev(&mut d, 3, if mt { 0x35 } else { 0 }, 400);
                ev(&mut d, 3, if mt { 0x36 } else { 1 }, y);
                assert_eq!(ev(&mut d, 0, 0, 0), Action::None);
                if mt {
                    ev(&mut d, 3, 0x39, -1);
                } else {
                    ev(&mut d, 1, 330, 0);
                }
                assert_eq!(ev(&mut d, 0, 0, 0), Action::Touch(row));
            }
        }
        let mut d = device(true);
        ev(&mut d, 3, 0x2f, 1);
        ev(&mut d, 3, 0x39, 2);
        ev(&mut d, 3, 0x35, 400);
        ev(&mut d, 3, 0x36, 520);
        assert_eq!(ev(&mut d, 0, 0, 0), Action::None);
    }
    #[test]
    fn unplugged_device_does_not_end_input() {
        let quiet = File::from(std::os::fd::OwnedFd::from(
            std::os::unix::net::UnixDatagram::pair()
                .map(|(a, b)| {
                    std::mem::forget(b);
                    a.set_nonblocking(true).unwrap();
                    a
                })
                .unwrap(),
        ));
        let mut keys = device(false);
        keys.file = quiet;
        let mut input = Input {
            devices: vec![device(false), keys],
            width: 1,
            height: 1,
        };
        assert_eq!(input.poll().unwrap(), Action::None);
        assert_eq!(input.devices.len(), 1);
        input.devices[0].file = File::open("/dev/null").unwrap();
        assert!(input.poll().is_err());
    }
    #[test]
    fn lost_events_resynchronize_without_ending_the_menu() {
        let mut d = device(true);
        ev(&mut d, 1, 115, 1);
        ev(&mut d, 3, 0x39, 7);
        assert_eq!(ev(&mut d, 0, 3, 0), Action::None);
        assert_eq!(ev(&mut d, 1, 114, 1), Action::None);
        assert_eq!(ev(&mut d, 0, 0, 0), Action::None);
        assert!(!d.up && !d.down && !d.tracking && !d.dropped);
        assert_eq!(ev(&mut d, 1, 114, 1), Action::Next);
    }
}
