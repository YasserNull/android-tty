#!/usr/bin/env python3
"""Verify the artifact and exercise the bundled shell over a real host PTY."""
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import shutil
import struct
import subprocess
import sys
import termios
import time
ROOT=Path(__file__).resolve().parents[1]
CHROOT=shutil.which('chroot')
assert CHROOT
sys.path.insert(0,str(ROOT/'tools'))
from build import entries,sha
work=Path((ROOT/'build/latest-tty.txt').read_text().strip())
r=json.loads((work/'verification.json').read_text());root=Path(r['rootfs'])
assert sha(ROOT/'recovery.img')==r['original_sha256']
assert sha(Path(r['output']))==r['output_sha256']
a=entries(work/'unpack/ramdisk.cpio');b=entries(work/'verify/ramdisk.cpio')
assert a==b and a['init'][1]==(work/'tty-init').read_bytes()
assert a['tmp'][0]==0o41777
assert all(not name.startswith(('system','vendor','data')) for name in a)
assert a['bin/sh']==(0o120777,b'busybox')
# Both PID 1 and BusyBox must be independent static AArch64 ELF executables.
for name in ('init','bin/busybox'):
    elf=a[name][1];assert elf[:5]==b'\x7fELF\x02' and int.from_bytes(elf[18:20],'little')==183
    offset=int.from_bytes(elf[32:40],'little');size=int.from_bytes(elf[54:56],'little');count=int.from_bytes(elf[56:58],'little')
    assert all(int.from_bytes(elf[offset+i*size:offset+i*size+4],'little')!=3 for i in range(count))
assert a['usr/share/terminfo/x/xterm-256color'][1]
subprocess.run([str(work/'tty-init'),'--self-test'],check=True)
assert subprocess.run([str(work/'tty-init')],capture_output=True).returncode==2
# chroot verifies that the static shell and utilities require no external files.
p=subprocess.run([CHROOT,str(root),'/bin/sh','-c',
                  'export PATH=/bin; printf "isolated-shell-ok\\n"; echo abc | tr a-z A-Z; ls /'],
                  capture_output=True,text=True,check=True)
assert 'isolated-shell-ok' in p.stdout and 'ABC' in p.stdout
master,slave=pty.openpty()
fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',24,60,0,0))
def controlling_tty():
    os.setsid();fcntl.ioctl(0,termios.TIOCSCTTY,0)
child=subprocess.Popen([CHROOT,str(root),'/bin/sh','-i'],stdin=slave,stdout=slave,stderr=slave,
                       preexec_fn=controlling_tty,env={'PATH':'/bin','TERM':'xterm-256color','PS1':'test# ','HOME':'/root','ENV':'/etc/profile'})
os.close(slave)
received=bytearray()
def expect(token,timeout=5):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        if token in received:return
        ready,_,_=select.select([master],[],[],0.1)
        if ready:received.extend(os.read(master,4096))
    raise AssertionError((token,bytes(received)))
try:
    expect(b'test# ')
    os.write(master,b"printf 'PTY-%s\\n' OK\r")
    expect(b'PTY-OK')
    received.clear()
    os.write(master,b'\x1b[A\r')
    expect(b'PTY-OK')
    received.clear()
    os.write(master,b"printf 'EDIT-%s\\n' XX\x7f\x7fOK\r")
    expect(b'EDIT-OK')
    received.clear()
    (root/'root/terminal-completion-probe').touch()
    os.write(master,b"printf 'TAB-%s\\n' /root/terminal-comp\t\r")
    expect(b'TAB-/root/terminal-completion-probe')
    received.clear()
    os.write(master,b'history\r')
    expect(b'PTY-%s')
    received.clear()
    os.write(master,b'stty size\r')
    expect(b'24 60')
    received.clear()
    os.write(master,b'sleep 30\r');time.sleep(0.2);os.write(master,b'\x03')
    expect(b'test# ')
    os.write(master,b'exit\r');child.wait(timeout=5)
finally:
    if child.poll() is None:os.killpg(child.pid,signal.SIGKILL);child.wait()
    os.close(master)
history=root/'root/.ash_history'
assert history.exists() and 'PTY-%s' in history.read_text()
# A fresh shell must load saved history from the RAM-backed home directory.
m2,s2=pty.openpty()
p2=subprocess.Popen([CHROOT,str(root),'/bin/sh','-i'],stdin=s2,stdout=s2,stderr=s2,
                    env={'PATH':'/bin','TERM':'xterm-256color','HOME':'/root','ENV':'/etc/profile','PS1':'history# '})
os.close(s2);data=bytearray()
try:
    os.write(m2,b'history\rexit\r')
    deadline=time.monotonic()+5
    while time.monotonic()<deadline:
        ready,_,_=select.select([m2],[],[],.1)
        if ready:
            try:data.extend(os.read(m2,4096))
            except OSError:break
    p2.wait(timeout=2)
    assert b'PTY-%s' in data,bytes(data)
finally:
    if p2.poll() is None:p2.kill();p2.wait()
    os.close(m2)
print('PASS: archive, hashes, clean root, static executables, PTY/winsize, history recall/save/reload, editing, Tab completion, Ctrl-C')
