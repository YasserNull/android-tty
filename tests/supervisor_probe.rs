use recovery_dual_boot::safety;
use std::{io, path::Path, time::Duration};
fn main() -> io::Result<()> {
    let args: Vec<_> = std::env::args().collect();
    if args.len() < 3 {
        return Err(io::Error::other("fixture executable and mode required"));
    }
    if args[1] == "--manifest" {
        safety::validate_manifest(Path::new(&args[2]), "tty.manifest")?;
        println!("MANIFEST OK");
        return Ok(());
    }
    if args[1] == "--preview" {
        use recovery_dual_boot::{
            display::{paint, Geometry},
            Choice,
        };
        use std::io::Write;
        let g = Geometry {
            width: 1080,
            height: 2400,
            stride: 1080 * 4,
            bytes: 4,
            offset: 0,
            fields: [(0, 8), (8, 8), (16, 8), (24, 8)],
        };
        let mut b = vec![0u8; g.stride * g.height];
        paint(&mut b, &g, Choice::Recovery, 10);
        let mut file = std::fs::File::create(&args[2])?;
        file.write_all(b"P6\n1080 2400\n255\n")?;
        for p in b.chunks_exact(4) {
            file.write_all(&p[..3])?;
        }
        return Ok(());
    }
    let (mut child, socket) = safety::spawn(Path::new(&args[1]), &[&args[2]])?;
    let result = safety::watch(
        &mut child,
        &socket,
        Duration::from_secs(2),
        Duration::from_millis(500),
        || {
            println!("LEASE");
            Ok(())
        },
    );
    safety::stop(&mut child);
    println!(
        "FALLBACK {}",
        match result {
            Ok(s) => format!("exit={}", s.code().unwrap_or(-1)),
            Err(e) => format!("{:?}", e.kind()),
        }
    );
    Ok(())
}
