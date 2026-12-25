use crate::{linux, sha256};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::{
            fs::{MetadataExt, OpenOptionsExt},
            net::{UnixDatagram, UnixStream},
            process::CommandExt,
        },
    },
    path::{Component, Path},
    process::{Child, Command, Stdio},
    time::{Duration, Instant},
};

pub fn validate_file(base: &Path, name: &str, hash: &str, executable: bool) -> io::Result<File> {
    if Path::new(name)
        .components()
        .any(|p| !matches!(p, Component::Normal(_)))
    {
        return Err(io::Error::other("invalid manifest path"));
    }
    let mut parent = base.to_path_buf();
    for part in Path::new(name).parent().unwrap().components() {
        parent.push(part);
        if fs::symlink_metadata(&parent)?.file_type().is_symlink() {
            return Err(io::Error::other("symlink parent"));
        }
    }
    let mut f = OpenOptions::new()
        .read(true)
        .custom_flags(linux::O_NOFOLLOW | 0x80000)
        .open(base.join(name))?;
    let meta = f.metadata()?;
    if !meta.is_file()
        || meta.len() > 32 * 1024 * 1024
        || meta.mode() & 0o022 != 0
        || (executable && meta.mode() & 0o111 == 0)
    {
        return Err(io::Error::other("unsafe manifest file"));
    }
    let mut data = Vec::new();
    f.read_to_end(&mut data)?;
    if sha256::hex(&data) != hash {
        return Err(io::Error::other(format!("integrity: {name}")));
    }
    if executable {
        validate_elf(&data)?;
    }
    let fd = unsafe { linux::fcntl(f.as_raw_fd(), 1030, 16) };
    linux::check(fd)?;
    Ok(unsafe { File::from_raw_fd(fd) })
}
pub fn validate_elf(b: &[u8]) -> io::Result<()> {
    let fail = || io::Error::other("requires static little-endian AArch64 ELF");
    if b.len() < 64
        || &b[..6] != b"\x7fELF\x02\x01"
        || b[18..20] != 183u16.to_le_bytes()
        || ![2, 3].contains(&u16::from_le_bytes(b[16..18].try_into().unwrap()))
    {
        return Err(fail());
    }
    let start = u64::from_le_bytes(b[32..40].try_into().unwrap()) as usize;
    let size = u16::from_le_bytes(b[54..56].try_into().unwrap()) as usize;
    let count = u16::from_le_bytes(b[56..58].try_into().unwrap()) as usize;
    if size != 56
        || count == 0
        || count > 256
        || start
            .checked_add(size * count)
            .filter(|n| *n <= b.len())
            .is_none()
    {
        return Err(fail());
    }
    let mut load = false;
    for p in b[start..start + size * count].chunks_exact(size) {
        let kind = u32::from_le_bytes(p[..4].try_into().unwrap());
        if kind == 3 || kind == 2 {
            return Err(fail());
        }
        if kind == 1 {
            load = true;
        }
    }
    if !load {
        return Err(fail());
    }
    Ok(())
}
pub fn validate_manifest(base: &Path, manifest: &str) -> io::Result<()> {
    let content = fs::read_to_string(base.join(manifest))?;
    if content.len() > 65536 {
        return Err(io::Error::other("manifest too large"));
    }
    let mut count = 0;
    for line in content.lines() {
        let p: Vec<_> = line.split_whitespace().collect();
        if p.len() != 3 || p[0].len() != 64 {
            return Err(io::Error::other("manifest syntax"));
        }
        match p[1] {
            "x" | "f" => {
                validate_file(base, p[2], p[0], p[1] == "x")?;
            }
            "l" => {
                if Path::new(p[2])
                    .components()
                    .any(|c| !matches!(c, Component::Normal(_)))
                {
                    return Err(io::Error::other("invalid link path"));
                }
                let value = fs::read_link(base.join(p[2]))?;
                use std::os::unix::ffi::OsStrExt;
                if sha256::hex(value.as_os_str().as_bytes()) != p[0] {
                    return Err(io::Error::other("link integrity"));
                }
            }
            _ => return Err(io::Error::other("manifest file kind")),
        }
        count += 1;
    }
    if count == 0 {
        return Err(io::Error::other("empty manifest"));
    }
    Ok(())
}

pub fn property(name: &str, value: &str) -> io::Result<()> {
    let mut s = UnixStream::connect("/dev/socket/property_service")?;
    s.set_read_timeout(Some(Duration::from_millis(500)))?;
    s.set_write_timeout(Some(Duration::from_millis(500)))?;
    let mut msg = 0x00020001u32.to_le_bytes().to_vec();
    for x in [name, value] {
        msg.extend_from_slice(&(x.len() as u32).to_le_bytes());
        msg.extend_from_slice(x.as_bytes());
    }
    s.write_all(&msg)?;
    let mut code = [0u8; 4];
    s.read_exact(&mut code)?;
    if u32::from_le_bytes(code) != 0 {
        return Err(io::Error::other("property rejected"));
    }
    Ok(())
}

pub struct Progress {
    pub ready: bool,
    pub last: Instant,
    sequence: u64,
}
impl Progress {
    pub fn new(now: Instant) -> Self {
        Self {
            ready: false,
            last: now,
            sequence: 0,
        }
    }
    pub fn packet(&mut self, b: &[u8], now: Instant) -> io::Result<()> {
        if b.len() != 9 || ![b'R', b'H'].contains(&b[0]) {
            return Err(io::Error::other("bad heartbeat"));
        }
        let seq = u64::from_le_bytes(b[1..].try_into().unwrap());
        if seq <= self.sequence || (!self.ready && b[0] != b'R') || (self.ready && b[0] != b'H') {
            return Err(io::Error::other("stale heartbeat"));
        }
        self.sequence = seq;
        self.ready = true;
        self.last = now;
        Ok(())
    }
    pub fn expired(&self, now: Instant, startup: Duration, live: Duration) -> bool {
        now.duration_since(self.last) >= if self.ready { live } else { startup }
    }
}
pub fn heartbeat(socket: &UnixDatagram, ready: bool, sequence: &mut u64) -> io::Result<()> {
    *sequence += 1;
    let mut b = [0u8; 9];
    b[0] = if ready { b'R' } else { b'H' };
    b[1..].copy_from_slice(&sequence.to_le_bytes());
    socket.send(&b)?;
    Ok(())
}
pub fn inherited_socket() -> io::Result<UnixDatagram> {
    let fd = linux::heartbeat_fd()?;
    let socket = unsafe { UnixDatagram::from_raw_fd(fd) };
    socket.set_nonblocking(true)?;
    Ok(socket)
}
pub fn spawn(path: &Path, args: &[&str]) -> io::Result<(Child, UnixDatagram)> {
    let (rx, tx) = UnixDatagram::pair()?;
    rx.set_nonblocking(true)?;
    let fd = tx.as_raw_fd();
    let parent = unsafe { linux::getpid() };
    let mut cmd = Command::new(path);
    cmd.args(args)
        .env("DUALBOOT_HEARTBEAT_FD", "3")
        .stdin(Stdio::null());
    unsafe {
        cmd.pre_exec(move || {
            linux::parent_death()?;
            if linux::getppid() != parent {
                return Err(io::Error::other("supervisor died before exec"));
            }
            linux::check(linux::dup2(fd, 3))?;
            linux::check(linux::fcntl(3, 2, 0))?;
            Ok(())
        });
    }
    let child = cmd.spawn()?;
    drop(tx);
    Ok((child, rx))
}
pub fn spawn_file(file: &File, args: &[&str]) -> io::Result<(Child, UnixDatagram)> {
    spawn(
        Path::new(&format!("/proc/self/fd/{}", file.as_raw_fd())),
        args,
    )
}
pub struct Completed {
    pub status: std::process::ExitStatus,
    pub ready: bool,
}
impl Completed {
    pub fn code(&self) -> Option<i32> {
        self.status.code()
    }
}
pub fn watch(
    child: &mut Child,
    socket: &UnixDatagram,
    startup: Duration,
    live: Duration,
    mut renew: impl FnMut() -> io::Result<()>,
) -> io::Result<Completed> {
    let mut progress = Progress::new(Instant::now());
    let mut last_renew = Instant::now() - Duration::from_secs(2);
    loop {
        let mut got = false;
        for _ in 0..16 {
            let mut b = [0u8; 32];
            match socket.recv(&mut b) {
                Ok(n) => {
                    progress.packet(&b[..n], Instant::now())?;
                    got = true;
                }
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
                Err(e) => return Err(e),
            }
        }
        if let Some(status) = child.try_wait()? {
            return Ok(Completed {
                status,
                ready: progress.ready,
            });
        }
        if got && last_renew.elapsed() >= Duration::from_secs(1) {
            renew()?;
            last_renew = Instant::now();
        }
        if progress.expired(Instant::now(), startup, live) {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                "event loop heartbeat lost",
            ));
        }
        std::thread::sleep(Duration::from_millis(20));
    }
}
pub fn stop(child: &mut Child) {
    let _ = child.kill();
    let _ = child.wait();
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn heartbeat_is_progress_not_activity() {
        let now = Instant::now();
        let mut p = Progress::new(now);
        assert!(!p.expired(
            now + Duration::from_secs(2),
            Duration::from_secs(3),
            Duration::from_secs(2)
        ));
        let mut b = [0u8; 9];
        b[0] = b'R';
        b[1..].copy_from_slice(&1u64.to_le_bytes());
        p.packet(&b, now).unwrap();
        assert!(p.packet(&b, now).is_err());
        b[0] = b'H';
        b[1..].copy_from_slice(&2u64.to_le_bytes());
        p.packet(&b, now + Duration::from_secs(1)).unwrap();
        assert!(!p.expired(
            now + Duration::from_secs(2),
            Duration::from_secs(3),
            Duration::from_secs(2)
        ));
        assert!(p.expired(
            now + Duration::from_secs(3),
            Duration::from_secs(3),
            Duration::from_secs(2)
        ));
    }
    #[test]
    fn rejects_wrong_arch_and_dynamic() {
        assert!(validate_elf(b"not ELF").is_err());
    }
    #[test]
    fn executable_integrity_permissions_and_architecture() {
        use std::os::unix::fs::PermissionsExt;
        let dir = std::env::temp_dir().join(format!("dualboot-integrity-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let bytes = fs::read(std::env::current_exe().unwrap()).unwrap();
        let hash = sha256::hex(&bytes);
        fs::write(dir.join("payload"), &bytes).unwrap();
        fs::set_permissions(dir.join("payload"), fs::Permissions::from_mode(0o555)).unwrap();
        assert!(validate_file(&dir, "payload", &hash, true).is_ok());
        assert!(validate_file(&dir, "missing", &hash, true).is_err());
        assert!(validate_file(&dir, "payload", &"0".repeat(64), true).is_err());
        assert!(validate_file(&dir, "../payload", &hash, true).is_err());
        std::os::unix::fs::symlink("payload", dir.join("link")).unwrap();
        assert!(validate_file(&dir, "link", &hash, true).is_err());
        let mut bad = bytes.clone();
        bad[18..20].copy_from_slice(&62u16.to_le_bytes());
        assert!(validate_elf(&bad).is_err());
        let start = u64::from_le_bytes(bytes[32..40].try_into().unwrap()) as usize;
        bad = bytes.clone();
        bad[start..start + 4].copy_from_slice(&3u32.to_le_bytes());
        assert!(validate_elf(&bad).is_err());
        fs::set_permissions(dir.join("payload"), fs::Permissions::from_mode(0o666)).unwrap();
        assert!(validate_file(&dir, "payload", &hash, true).is_err());
        fs::remove_dir_all(&dir).unwrap();
    }
}
