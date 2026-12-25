#!/usr/bin/env python3
"""Feed real PTY app output into the production renderer and return its replies."""
import ctypes as C
import fcntl
import os
from pathlib import Path
import pty
import select
import shlex
import signal
import struct
import subprocess
import sys
import termios
import time
import zlib
ROOT=Path(__file__).resolve().parents[1]
work=Path(os.environ['TTY_TEST_WORK']) if 'TTY_TEST_WORK' in os.environ else Path((ROOT/'build/latest-tty.txt').read_text().strip())
root=Path(os.environ.get('TTY_TEST_ROOT',str(work/'rootfs')))
flags=shlex.split(subprocess.check_output(['pkg-config','--cflags','--libs','freetype2'],text=True))
probe_path=ROOT/'build/terminal_probe.so'
subprocess.run(['aarch64-linux-gnu-gcc','-shared','-fPIC','-O2','-Wall','-Wextra','-Werror',
                '-I',ROOT/'build/deps/vterm/usr/include',ROOT/'tests/terminal_probe.c',
                ROOT/'build/deps/vterm/usr/lib/aarch64-linux-gnu/libvterm.a',*flags,'-o',probe_path],check=True)
lib=C.CDLL(str(probe_path))
lib.probe_new.argtypes=[C.c_int,C.c_int,C.c_char_p];lib.probe_new.restype=C.c_void_p
lib.probe_feed.argtypes=[C.c_void_p,C.c_char_p,C.c_size_t]
lib.probe_free.argtypes=[C.c_void_p]
lib.probe_reply.argtypes=[C.c_void_p,C.c_char_p];lib.probe_reply.restype=C.c_size_t
lib.probe_text.argtypes=[C.c_void_p,C.c_char_p,C.c_size_t];lib.probe_text.restype=C.c_size_t
lib.probe_key.argtypes=[C.c_void_p,C.c_int,C.c_int]
lib.probe_char.argtypes=[C.c_void_p,C.c_uint,C.c_int]
lib.probe_render.argtypes=[C.c_void_p,C.c_void_p]
lib.probe_history.argtypes=[C.c_void_p];lib.probe_history.restype=C.c_int
rows,cols=24,70
probe=lib.probe_new(rows,cols,os.fsencode(root/'usr/share/console-fonts'));assert probe
master,slave=pty.openpty();fcntl.ioctl(slave,termios.TIOCSWINSZ,struct.pack('HHHH',rows,cols,0,0))
def controlling_tty():
    os.setsid();fcntl.ioctl(0,termios.TIOCSCTTY,0)
# App tests run against the host /dev/tty and /proc. Separate chroot tests
# verify that shell/utility execution requires no host libraries or partitions.
command=[str(root/'bin/busybox'),'ash','-i']
if (root/'lib/ld-linux-aarch64.so.1').exists():
    command=[str(root/'lib/ld-linux-aarch64.so.1'),'--library-path',str(root/'lib'),*command]
env={'PATH':str(root/'bin'),'TERM':'xterm-256color','PS1':'probe# ',
     'HOME':str(root/'root'),'HISTFILE':str(root/'root/.probe_history'),'HISTSIZE':'1000'}
child=subprocess.Popen(command,stdin=slave,stdout=slave,stderr=slave,cwd=root/'root',
                       preexec_fn=controlling_tty,env=env)
os.close(slave)
stream=bytearray()
def flush_replies():
    buf=C.create_string_buffer(1024);n=lib.probe_reply(probe,buf)
    if n:os.write(master,buf.raw[:n])
def screen():
    buf=C.create_string_buffer(32768);n=lib.probe_text(probe,buf,len(buf));return buf.raw[:n].decode(errors='replace')
def pump(timeout=0.1):
    ready,_,_=select.select([master],[],[],timeout)
    if ready:
        data=os.read(master,4096);stream.extend(data);lib.probe_feed(probe,data,len(data));flush_replies()
def expect(text,timeout=6):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        if text in screen():return
        pump()
    raise AssertionError(f'Missing {text!r}; rendered screen:\n{screen()}')
def send(data):os.write(master,data)
def key(code,mods=0):lib.probe_key(probe,code,mods);flush_replies()
def ctrl(char):lib.probe_char(probe,ord(char),4);flush_replies()
def png(path):
    width,height=cols*12,rows*24;pixels=C.create_string_buffer(width*height*4);lib.probe_render(probe,pixels)
    data=pixels.raw;raw=bytearray()
    for y in range(height):
        raw.append(0)
        line=data[y*width*4:(y+1)*width*4]
        for x in range(0,len(line),4):raw.extend((line[x+2],line[x+1],line[x]))
    def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data)&0xffffffff)
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',width,height,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
try:
    expect('probe# ')
    send(b"printf 'REAL-%s\\n' PTY\r");expect('REAL-PTY')
    # Erase visible output, then recall command from actual ash history.
    send(b'\x0c');time.sleep(.1);pump()
    key(5) # VTERM_KEY_UP: use terminal's mode-aware key encoder
    key(1) # Enter
    expect('REAL-PTY')
    # Ctrl-Z, jobs and fg exercise the actual kernel PTY process group.
    send(b'sleep 30\r');time.sleep(.2);ctrl('z');expect('Stopped')
    send(b'jobs\r');expect('sleep 30')
    send(b'fg\r');time.sleep(.2);ctrl('c');time.sleep(.1);pump();expect('probe# ')
    file=root/'root/terminal-app-test.txt';file.write_text('ORIGINAL\n')
    send(b'vi terminal-app-test.txt\r');expect('ORIGINAL')
    send(b'i');time.sleep(.15);pump()
    send(b'EDITED-');expect('EDITED-ORIGINAL')
    key(4);time.sleep(.15);pump()
    send(b':wq\r');time.sleep(.2);pump();expect('probe# ')
    assert file.read_text().startswith('EDITED-ORIGINAL'),file.read_text()
    # Real pager with a pipe: it must open the controlling tty for keyboard input.
    send(b"seq 1 80 | awk '{printf \"LINE %02d\\n\", $1}' | less\r")
    expect('LINE 01');key(14) # PageDown
    time.sleep(.2);pump();expect('LINE 24')
    send(b'q');time.sleep(.2);pump();expect('probe# ')
    send(b'top\r');expect('Mem:');send(b'q');time.sleep(.2);pump();expect('probe# ')
    # Draw a deterministic color/style screen through the actual PTY and renderer.
    send(br"printf '\033[2J\033[HRecovery terminal: PTY + libvterm\n\033[1;31mBold red\033[0m  \033[3;32mItalic green\033[0m  \033[4;34mUnderline blue\033[0m\n\033[38;5;208m256-color orange\033[0m  \033[38;2;100;180;255mRGB blue\033[0m\nUTF-8: \342\224\200\342\224\202  \303\251\n'"+b'\r')
    expect('256-color orange');time.sleep(.2);pump();png(work/'terminal-preview.png')
    assert lib.probe_history(probe)>0
    send(b'exit\r');child.wait(timeout=5)
    (work/'terminal-app-stream.bin').write_bytes(stream)
    print('PASS: production emulator + PTY: ash history, Ctrl-Z/jobs/fg/Ctrl-C, vi edit/save, less paging, top, colors and font rendering')
    print('Preview:',work/'terminal-preview.png')
finally:
    (work/'terminal-app-stream.bin').write_bytes(stream)
    (work/'terminal-app-last-screen.txt').write_text(screen())
    if child.poll() is None:os.killpg(child.pid,signal.SIGKILL);child.wait()
    os.close(master);lib.probe_free(probe)
