use recovery_dual_boot::input::{Action, Input};
use recovery_dual_boot::{linux, safety, sha256, BASE};
use std::{fs, io, path::Path, time::Duration};

fn renew(toggle: &mut bool) -> io::Result<()> {
    *toggle = !*toggle;
    safety::property("sys.dualboot.lease", if *toggle { "a" } else { "b" })
}
fn session() -> io::Result<()> {
    linux::check(unsafe { linux::prctl(38, 1, 0, 0, 0) })?;
    let base = Path::new(BASE);
    let menu = safety::validate_file(base, "boot-menu", env!("DUALBOOT_MENU_SHA256"), true)?;
    let mut toggle = false;
    let (mut child, socket) = safety::spawn_file(&menu, &[])?;
    let result = safety::watch(
        &mut child,
        &socket,
        Duration::from_secs(3),
        Duration::from_secs(2),
        || renew(&mut toggle),
    );
    safety::stop(&mut child);
    let status = result?;
    linux::log(&format!(
        "menu exited with code {:?}, ready {}",
        status.code(),
        status.ready
    ));
    if status.code() != Some(10) || !status.ready {
        return Ok(());
    }
    renew(&mut toggle)?;
    let content = fs::read(base.join("tty.manifest"))?;
    if sha256::hex(&content) != env!("DUALBOOT_MANIFEST_SHA256") {
        return Err(io::Error::other("TTY manifest integrity"));
    }
    safety::validate_manifest(base, "tty.manifest")?;
    renew(&mut toggle)?;
    let mut emergency = Input::open(1, 1)?;
    let (mut tty, socket) = safety::spawn_file(&menu, &["--tty-runner"])?;
    let result = safety::watch(
        &mut tty,
        &socket,
        Duration::from_secs(3),
        Duration::from_secs(2),
        || {
            if emergency.poll()? == Action::Emergency {
                return Err(io::Error::other("emergency bypass"));
            }
            renew(&mut toggle)
        },
    );
    safety::stop(&mut tty);
    let status = result?;
    linux::log(&format!(
        "TTY exited with code {:?}, ready {}",
        status.code(),
        status.ready
    ));
    Ok(())
}
fn main() {
    if std::env::args().len() != 1 || unsafe { linux::getppid() } != 1 {
        eprintln!("Android init service only");
        std::process::exit(2);
    }
    linux::open_log();
    if let Err(e) = session() {
        linux::log(&format!("supervisor: {e}"));
    }
    if let Err(e) = safety::property("sys.dualboot.fallback", "1") {
        linux::log(&format!("fallback property: {e}"));
    }
}
