use std::{
    ffi::{c_char, c_int, c_ulong, c_void, CString},
    fs::{File, OpenOptions},
    io::{self, Write},
    os::fd::{AsRawFd, RawFd},
    sync::OnceLock,
};
static KERNEL_LOG: OnceLock<File> = OnceLock::new();
pub const O_NOFOLLOW: i32 = 0o100000;
extern "C" {
    pub fn ioctl(fd: c_int, req: c_ulong, ...) -> c_int;
    pub fn mmap(
        addr: *mut c_void,
        len: usize,
        prot: c_int,
        flags: c_int,
        fd: c_int,
        off: i64,
    ) -> *mut c_void;
    pub fn munmap(addr: *mut c_void, len: usize) -> c_int;
    pub fn prctl(option: c_int, ...) -> c_int;
    pub fn dup2(old: c_int, new: c_int) -> c_int;
    pub fn close(fd: c_int) -> c_int;
    pub fn fcntl(fd: c_int, cmd: c_int, ...) -> c_int;
    pub fn kill(pid: c_int, sig: c_int) -> c_int;
    pub fn getpid() -> c_int;
    pub fn getppid() -> c_int;
    pub fn unshare(flags: c_int) -> c_int;
    pub fn mount(
        src: *const c_char,
        dst: *const c_char,
        typ: *const c_char,
        flags: c_ulong,
        data: *const c_void,
    ) -> c_int;
    fn capset(h: *const CapHeader, d: *const [CapData; 2]) -> c_int;
}
#[repr(C)]
struct CapHeader {
    version: u32,
    pid: i32,
}
#[repr(C)]
#[derive(Clone, Copy)]
struct CapData {
    effective: u32,
    permitted: u32,
    inheritable: u32,
}
pub fn check(n: i32) -> io::Result<()> {
    if n < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}
pub fn open_log() {
    if let Ok(file) = OpenOptions::new().write(true).open("/dev/kmsg") {
        let _ = KERNEL_LOG.set(file);
    }
    std::panic::set_hook(Box::new(|info| log(&format!("panic: {info}"))));
}
pub fn log(message: &str) {
    let line = format!("<12>dualboot: {}\n", message.replace('\n', " "));
    match KERNEL_LOG.get() {
        Some(mut file) => {
            let _ = file.write_all(line.as_bytes());
        }
        None => eprint!("{}", &line[4..]),
    }
}
pub fn log_as_stderr() {
    if let Some(file) = KERNEL_LOG.get() {
        unsafe { dup2(file.as_raw_fd(), 2) };
    }
}
pub fn parent_death() -> io::Result<()> {
    let parent = unsafe { getppid() };
    check(unsafe { prctl(1, 9) })?;
    if unsafe { getppid() } != parent {
        return Err(io::Error::other("parent died"));
    }
    Ok(())
}
pub fn heartbeat_fd() -> io::Result<RawFd> {
    if std::env::var("DUALBOOT_HEARTBEAT_FD").as_deref() != Ok("3") {
        return Err(io::Error::other("supervisor required"));
    }
    Ok(3)
}
pub fn drop_privileges() -> io::Result<()> {
    check(unsafe { prctl(38, 1, 0, 0, 0) })?;
    let zero = CapData {
        effective: 0,
        permitted: 0,
        inheritable: 0,
    };
    check(unsafe {
        capset(
            &CapHeader {
                version: 0x20080522,
                pid: 0,
            },
            &[zero; 2],
        )
    })
}
pub fn mount_fs(src: &str, dst: &str, typ: &str, flags: u64, data: &str) -> io::Result<()> {
    let s = CString::new(src)?;
    let d = CString::new(dst)?;
    let t = CString::new(typ)?;
    let a = CString::new(data)?;
    check(unsafe {
        mount(
            s.as_ptr(),
            d.as_ptr(),
            if typ.is_empty() {
                std::ptr::null()
            } else {
                t.as_ptr()
            },
            flags as c_ulong,
            a.as_ptr().cast(),
        )
    })
}
pub fn ior(kind: u32, n: u32, size: usize) -> c_ulong {
    ((2u32 << 30) | ((size as u32) << 16) | (kind << 8) | n) as c_ulong
}
