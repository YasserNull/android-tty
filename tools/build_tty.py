#!/usr/bin/env python3
"""Build a minimal independent ramdisk with framebuffer PTY and BusyBox."""
import json
import os
import shlex
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from build import ROOT, entries, run, sha


def archive(root,output):
    result=bytearray(); ino=1
    def add(name,mode,data=b''):
        nonlocal ino
        nb=name.encode()+b'\0'
        fields=[ino,mode,0,0,1,0,len(data),0,0,0,0,len(nb),0];ino+=1
        result.extend(b'070701'+b''.join(f'{n:08x}'.encode() for n in fields)+nb)
        result.extend(b'\0'*((-len(result))%4));result.extend(data);result.extend(b'\0'*((-len(result))%4))
    for p in sorted(root.rglob('*')):
        name=str(p.relative_to(root))
        if p.is_symlink():add(name,0o120777,os.readlink(p).encode())
        elif p.is_dir():add(name,0o40000|(p.stat().st_mode&0o7777))
        else:add(name,0o100000|(p.stat().st_mode&0o777),p.read_bytes())
    add('TRAILER!!!',0)
    output.write_bytes(result)

def check_static_aarch64(path):
    elf=path.read_bytes()
    assert elf[:5]==b'\x7fELF\x02' and int.from_bytes(elf[18:20],'little')==183, str(path)
    offset=int.from_bytes(elf[32:40],'little');size=int.from_bytes(elf[54:56],'little');count=int.from_bytes(elf[56:58],'little')
    assert all(int.from_bytes(elf[offset+i*size:offset+i*size+4],'little')!=3 for i in range(count)), 'dynamic payload: '+str(path)


def prepare_rootfs(work,root,defines=()):
    deps=ROOT/'build/deps/vterm/usr'
    if not (deps/'lib/aarch64-linux-gnu/libvterm.a').exists():
        raise SystemExit('Run python3 tools/prepare_terminal_deps.py first')
    payload=work/'tty-init'
    ft_flags=shlex.split(subprocess.check_output(['pkg-config','--cflags','--libs','--static','freetype2'],text=True))
    run(['aarch64-linux-gnu-gcc','-static','-Os','-Wall','-Wextra','-Werror',*defines,
         '-I',ROOT/'src','-I',deps/'include',ROOT/'src/tty_init.c',ROOT/'src/terminal.c',ROOT/'src/touch_keyboard.c',
         deps/'lib/aarch64-linux-gnu/libvterm.a',*ft_flags,'-o',payload],ROOT)
    check_static_aarch64(payload)
    run([payload,'--self-test'],ROOT)
    for name in ('bin','dev','proc','sys','tmp','run','root','etc','lib','usr','usr/share','usr/share/licenses','usr/share/console-fonts','usr/share/terminfo/x'):
        (root/name).mkdir(parents=True,exist_ok=True)
    (root/'tmp').chmod(0o1777)
    for name,target in {'sbin':'bin','usr/bin':'../bin','usr/sbin':'../bin'}.items():
        (root/name).symlink_to(target)
    shutil.copyfile(payload,root/'init');(root/'init').chmod(0o755)
    busybox=ROOT/'build/deps/busybox-1.37.0/busybox'
    if not busybox.exists():raise SystemExit('Run python3 tools/prepare_busybox.py first')
    check_static_aarch64(busybox)
    shutil.copyfile(busybox,root/'bin/busybox');(root/'bin/busybox').chmod(0o755)
    applets=subprocess.check_output([str(busybox),'--list'],text=True).splitlines()
    for name in applets:
        if name!='busybox':(root/'bin'/name).symlink_to('busybox')
    (root/'etc/passwd').write_text('root:x:0:0:root:/root:/bin/sh\n')
    (root/'etc/group').write_text('root:x:0:\n')
    (root/'etc/profile').write_text('export PATH=/bin:/sbin:/usr/bin\nexport HOME=/root TERM=xterm-256color\nexport HISTFILE=/root/.ash_history HISTSIZE=1000 HISTFILESIZE=1000\numask 022\n')
    (root/'etc/hostname').write_text('recovery\n')
    (root/'etc/issue').write_text('Independent recovery BusyBox (RAM only)\n')
    (root/'root/README.txt').write_text('RAM-only shell; changes disappear on reboot. No partitions auto-mounted.\nUSB keyboard uses US layout. Shutdown: poweroff -f; restart: reboot -f.\nlibvterm terminal; Shift-PageUp/PageDown scrolls output history.\nNo touchscreen, networking setup or Android services.\n')
    licenses=root/'usr/share/licenses'
    shutil.copyfile(ROOT/'build/deps/busybox-1.37.0/LICENSE',licenses/'busybox-LICENSE')
    shutil.copyfile(ROOT/'build/deps/busybox-1.37.0/.config',licenses/'busybox-build.config')
    for package in ('libc6',):
        source=Path('/usr/share/doc')/package/'copyright'
        if source.exists():shutil.copyfile(source,licenses/(package+'-copyright'))
    for source,name in ((deps/'share/doc/libvterm-dev/copyright','libvterm-copyright'),
                        (Path('/usr/share/doc/libfreetype6/copyright'),'freetype-copyright'),
                        (Path('/usr/share/doc/fonts-dejavu-core/copyright'),'dejavu-copyright')):
        shutil.copyfile(source,licenses/name)
    for suffix in ('','-Bold','-Oblique','-BoldOblique'):
        name=f'DejaVuSansMono{suffix}.ttf'
        shutil.copyfile(Path('/usr/share/fonts/truetype/dejavu')/name,root/'usr/share/console-fonts'/name)
    shutil.copyfile('/usr/share/terminfo/x/xterm-256color',root/'usr/share/terminfo/x/xterm-256color')
    (work/'applets.txt').write_text('\n'.join(applets)+'\n')
    return payload,busybox,applets


def main():
    original=Path(sys.argv[1] if len(sys.argv)>1 else ROOT/'recovery.img').resolve()
    published=ROOT/'recovery-tty.img'
    assert original!=published.resolve() and not published.is_symlink()
    before=sha(original)
    work=Path(tempfile.mkdtemp(prefix='tty-',dir=ROOT/'build'))
    unpack=work/'unpack';unpack.mkdir();verify=work/'verify';verify.mkdir();root=work/'rootfs';root.mkdir()
    magisk=ROOT/'libmagiskboot.so'
    run([magisk,'unpack','-h',original],unpack)
    payload,busybox,applets=prepare_rootfs(work,root)
    archive(root,unpack/'ramdisk.cpio')
    output=work/'recovery-tty.img'
    run([magisk,'repack',original,output],unpack)
    run([magisk,'unpack','-h',output],verify)
    assert entries(unpack/'ramdisk.cpio')==entries(verify/'ramdisk.cpio')
    preserved=[]
    for name in ('kernel','kernel_dtb','dtb','recovery_dtbo','second','extra','header'):
        if (unpack/name).exists():
            assert (unpack/name).read_bytes()==(verify/name).read_bytes(),name
            preserved.append(name)
    assert sha(original)==before
    assert output.stat().st_size<=original.stat().st_size
    shutil.copyfile(output,published)
    report={'original_sha256':before,'output':str(published),'output_sha256':sha(published),
            'payload_sha256':sha(payload),'preserved_components':preserved,
            'entries':len(entries(verify/'ramdisk.cpio')),'busybox_applets':len(applets),'terminal_engine':'libvterm 0.3.3',
            'busybox_sha256':sha(busybox),'busybox_config_sha256':sha(busybox.parent/'.config'),
            'hardware_tested':False,'rootfs':str(root)}
    (work/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    (ROOT/'build/latest-tty.txt').write_text(str(work)+'\n')
    print(json.dumps(report,indent=2))
if __name__=='__main__':main()
