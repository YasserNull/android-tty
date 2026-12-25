#!/usr/bin/env python3
"""Extract pinned Debian libvterm development archive locally; no host install."""
from pathlib import Path
import hashlib
import subprocess
ROOT=Path(__file__).resolve().parents[1]
directory=ROOT/'build/deps';directory.mkdir(parents=True,exist_ok=True)
archive=directory/'libvterm-dev_0.3.3-3+b1_arm64.deb'
expected='2c6c65a1d3ed14b3108ddc33a5e8b1cc0e7a5be00d5fa67188dd5281b96611d6'
if not archive.exists():
    subprocess.run(['apt-get','download','libvterm-dev=0.3.3-3+b1'],cwd=directory,check=True)
assert hashlib.sha256(archive.read_bytes()).hexdigest()==expected
subprocess.run(['dpkg-deb','-x',str(archive),str(directory/'vterm')],check=True)
print('libvterm 0.3.3 development archive hash verified and extracted locally')
