use recovery_dual_boot::{display::Display, input::Input, linux, safety, Choice, Menu, BASE};
use std::{
    io,
    os::{fd::AsRawFd, unix::process::CommandExt},
    path::Path,
    process::Command,
    time::{Duration, Instant},
};

fn menu() -> io::Result<Choice> {
    let socket = safety::inherited_socket()?;
    linux::drop_privileges()?;
    let mut display = Display::open().map_err(|e| io::Error::other(format!("display: {e}")))?;
    let mut input = Input::open(display.geo.width, display.geo.height)
        .map_err(|e| io::Error::other(format!("input: {e}")))?;
    let mut menu = Menu::new(Instant::now());
    let mut sequence = 0;
    display.render(Choice::Recovery, 10)?;
    safety::heartbeat(&socket, true, &mut sequence)?;
    linux::log("menu shown");
    let mut next = Instant::now() + Duration::from_millis(250);
    let mut painted = Some((Choice::Recovery, 10));
    loop {
        let now = Instant::now();
        let action = input.poll()?;
        if let Some(choice) = menu.action(action, now) {
            linux::log(&format!("menu result {choice:?} after {action:?}"));
            return Ok(choice);
        }
        let state = (
            menu.selected,
            menu.deadline.duration_since(now).as_millis().div_ceil(1000) as u64,
        );
        if painted != Some(state) {
            display.render(state.0, state.1)?;
            painted = Some(state);
        }
        if now >= next {
            safety::heartbeat(&socket, false, &mut sequence)?;
            next = now + Duration::from_millis(250);
        }
        std::thread::sleep(Duration::from_millis(30));
    }
}
fn mount_step(name: &str, result: io::Result<()>) {
    if let Err(e) = result {
        linux::log(&format!("TTY {name}: {e}"));
    }
}
fn tty_runner() -> io::Result<()> {
    linux::heartbeat_fd()?;
    let payload = safety::validate_file(
        Path::new(BASE),
        "tty/init",
        env!("DUALBOOT_TTY_SHA256"),
        true,
    )?;
    mount_step(
        "mount namespace",
        linux::check(unsafe { linux::unshare(0x00020000) }),
    );
    mount_step(
        "private mounts",
        linux::mount_fs("", "/", "", (1 << 18) | 16384, ""),
    );
    for target in ["/root", "/run"] {
        mount_step(
            target,
            linux::mount_fs("tmpfs", target, "tmpfs", 0, "mode=0755"),
        );
    }
    linux::log_as_stderr();
    let error = Command::new(format!("/proc/self/fd/{}", payload.as_raw_fd()))
        .arg("--supervised")
        .exec();
    Err(io::Error::other(format!("exec: {error}")))
}
fn main() {
    let args: Vec<String> = std::env::args().collect();
    if unsafe { linux::getppid() } == 1 && std::env::var("DUALBOOT_HEARTBEAT_FD").is_err() {
        eprintln!("supervisor required");
        std::process::exit(2);
    }
    linux::open_log();
    if args.get(1).map(String::as_str) == Some("--tty-runner") {
        if let Err(e) = tty_runner() {
            linux::log(&format!("TTY: {e}"));
            std::process::exit(1);
        }
    } else if args.len() == 1 {
        match menu() {
            Ok(Choice::Tty) => std::process::exit(10),
            Ok(Choice::Recovery) => {}
            Err(e) => {
                linux::log(&format!("menu: {e}"));
                std::process::exit(1);
            }
        }
    } else {
        std::process::exit(2);
    }
}
