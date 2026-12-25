#!/usr/bin/env python3
"""Build, validate, then repack an dual-boot recovery image."""
import argparse
import gzip
import hashlib
import json
import lzma
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from build import ROOT, entries, run, sha
from build_tty import prepare_rootfs, check_static_aarch64
from image_metadata import avb_metadata,cpio_metadata,restore_samsung_trailer

PROFILE = ROOT / 'tools/devices/samsung-sm-n770f.json'

def ramdisk_margin(profile,size):
    window=int(profile['bootloader_dtb_address'],16)-int(profile['bootloader_ramdisk_address'],16)
    used=(size+2047)//2048*2048
    if used>window:raise ValueError(f'ramdisk {used} bytes exceeds bootloader window {window} by {used-window}: the device tree would overwrite it')
    return window-used

def compress_ramdisk(work):
    pack=work/'repack';shutil.copytree(work/'unpack',pack)
    data=(work/'unpack/ramdisk.cpio').read_bytes()
    packed=lzma.compress(data,format=lzma.FORMAT_XZ,check=lzma.CHECK_CRC32,preset=6)
    assert lzma.decompress(packed)==data
    (pack/'ramdisk.cpio').write_bytes(packed)
    return len(packed)

def inspect(original, work):
    profile=json.loads(PROFILE.read_text())
    assert profile['display']=='fbdev' and profile['touch_rotation']==0
    source_hash=sha(original)
    backup=ROOT/'build/backups'/f'recovery-{source_hash}.img'
    backup.parent.mkdir(parents=True,exist_ok=True)
    if not backup.exists():shutil.copyfile(original,backup);backup.chmod(0o400)
    assert sha(backup)==source_hash
    unpack=work/'unpack';unpack.mkdir()
    result=subprocess.run([str(ROOT/'libmagiskboot.so'),'unpack','-h',str(original)],cwd=unpack,capture_output=True,text=True,check=True)
    (work/'unpack.log').write_text(result.stdout+result.stderr)
    source=entries(unpack/'ramdisk.cpio')
    assert 'init.dualboot.rc' not in source and not any(n=='dualboot' or n.startswith('dualboot/') for n in source), 'input already contains dual boot'
    shutil.copyfile(unpack/'ramdisk.cpio',work/'source-ramdisk.cpio')
    props=source['prop.default'][1].decode()
    assert re.search(r'^ro.product.system.model='+re.escape(profile['model'])+r'$',props,re.M), 'unreviewed device profile'
    assert re.search(r'^ro.board.platform='+re.escape(profile['platform'])+r'$',props,re.M)
    assert original.read_bytes()[:8]==b'ANDROID!'
    assert int.from_bytes(original.read_bytes()[40:44],'little')==2
    ramdisk_margin(profile,int.from_bytes(original.read_bytes()[16:20],'little'))
    assert source['init'][1]==b'/system/bin/init'
    for name in ('system/bin/init','system/bin/recovery','system/bin/toybox','sepolicy'):
        assert source[name][0]&0o170000==0o100000
    kernel=(unpack/'kernel').read_bytes();a=kernel.find(b'IKCFG_ST');b=kernel.find(b'IKCFG_ED',a)
    assert a>=0 and b>a, 'embedded kernel config required for this profile'
    config=gzip.decompress(kernel[a+8:b]).decode();(work/'kernel.config').write_text(config)
    for key in ('FB','INPUT_EVDEV','PID_NS','NET_NS','NAMESPACES','UNIX98_PTYS','SECURITY_SELINUX','RD_XZ'):
        assert f'CONFIG_{key}=y\n' in config,key
    assert '# CONFIG_DRM is not set\n' in config, 'review display backend for a changed kernel'
    assert 'RAMDISK_FMT     [gzip]' in result.stdout+result.stderr
    (work/'source-inventory.json').write_text(json.dumps({n:{'mode':oct(m),'bytes':len(v),'sha256':hashlib.sha256(v).hexdigest()} for n,(m,v) in source.items()},indent=2))
    return source,source_hash,backup

def rust_build(work,tty,manifest):
    font=work/'font.rs'
    values=[int(n) for n in re.findall(r'\d+', (ROOT/'src/font.h').read_text().split('={',1)[1])]
    assert len(values)==96*22
    font.write_text('const FONT:[[u16;22];96]=['+','.join('['+','.join(map(str,values[i:i+22]))+']' for i in range(0,len(values),22))+'];\n')
    env=os.environ.copy();env.update(DUALBOOT_FONT=str(font),DUALBOOT_TTY_SHA256=sha(tty),
        DUALBOOT_MENU_SHA256='0'*64,DUALBOOT_MANIFEST_SHA256=sha(manifest),
        CARGO_TARGET_DIR=str(work/'rust'),RUSTFLAGS='-C target-feature=+crt-static -C relocation-model=static -C link-arg=-static')
    cargo=shutil.which('cargo');assert cargo
    cargo_args=[cargo,'--offline','--manifest-path',str(ROOT/'src/dual-boot/Cargo.toml')]
    def cmd(action,*args):subprocess.run([cargo,action,*cargo_args[1:],*args],env=env,check=True)
    cmd('build','--release','--bin','boot-menu')
    menu=work/'rust/release/boot-menu';check_static_aarch64(menu)
    env['DUALBOOT_MENU_SHA256']=sha(menu)
    cmd('build','--release','--bin','boot-supervisor')
    supervisor=work/'rust/release/boot-supervisor';check_static_aarch64(supervisor)
    cmd('test','--lib')
    cmd('build','--release','--example','supervisor-probe')
    shutil.copyfile(work/'rust/release/examples/supervisor-probe',work/'supervisor-probe')
    (work/'supervisor-probe').chmod(0o755)
    return menu,supervisor

def policy_check(source,work):
    policy=work/'sepolicy';policy.write_bytes(source['sepolicy'][1])
    results={}
    for name,args in {
        'property':['-t','system_prop','-c','property_service','-p','set'],
        'execute':['-t','rootfs','-c','file','-p','execute_no_trans'],
        'capability':['-c','capability','-p','sys_admin'],
        'graphics':['-t','graphics_device','-c','chr_file','-p','write'],
        'input':['-t','input_device','-c','chr_file','-p','read'],
        'kernel log':['-t','kmsg_device','-c','chr_file','-p','write'],
        'device discovery':['-t','sysfs','-c','file','-p','read'],
        'terminal master':['-t','ptmx_device','-c','chr_file','-p','ioctl'],
        'terminal slave':['-t','devpts','-c','chr_file','-p','open'],
        'workspace mountpoint':['-t','rootfs','-c','dir','-p','mounton'],
        'workspace mount':['-t','tmpfs','-c','filesystem','-p','mount'],
        'workspace files':['-t','tmpfs','-c','file','-p','create'],
        'partitions':['-t','block_device','-c','blk_file','-p','write'],
        'reboot command':['-t','powerctl_prop','-c','property_service','-p','set'],
    }.items():
        out=subprocess.check_output(['sesearch','-A','-s','recovery',*args,str(policy)],text=True)
        assert 'allow ' in out, 'stock SELinux lacks required '+name
        results[name]=out.strip()
    limits=subprocess.check_output(['sesearch','--allowxperm','-s','recovery','-c','chr_file',str(policy)],text=True)
    assert not re.search(r'ptmx_device:chr_file ioctl',limits),'terminal master ioctls are restricted'
    allowed=[tuple(int(n,16) for n in r.split('-')) for r in re.findall(r'0x[0-9a-f]+(?:-0x[0-9a-f]+)?',re.search(r'domain devpts:chr_file ioctl (.*)',limits)[1])]
    for code in (0x5401,0x5402,0x5403,0x540e,0x540f,0x5410,0x5413,0x5414):assert any(r[0]<=code<=r[-1] for r in allowed),hex(code)
    results['terminal ioctls']=limits.strip()
    (work/'policy-checks.json').write_text(json.dumps(results,indent=2)+'\n')

def integrate(source,work,menu,supervisor,ttyroot):
    unpack=work/'unpack';magisk=ROOT/'libmagiskboot.so'
    rcpath='system/etc/init/hw/init.rc'
    rc=source[rcpath][1].decode()
    matches=list(re.finditer(r'^service recovery (.+)\n((?:[ \t].*\n|\n)*)',rc,re.M))
    assert len(matches)==1
    m=matches[0];assert m[1]=='/system/bin/recovery'
    assert 'disabled' not in m[2] and 'seclabel u:r:recovery:s0' in m[2]
    changed='import /init.dualboot.rc\n'+rc[:m.end(1)+1]+'    disabled\n'+rc[m.end(1)+1:]
    edited=work/'init.rc';edited.write_text(changed)
    add={rcpath:(source[rcpath][0]&0o7777,edited),'init.dualboot.rc':(0o644,ROOT/'src/dual-boot/init.dualboot.rc'),
         'dualboot/boot-menu':(0o555,menu),'dualboot/boot-supervisor':(0o555,supervisor),
         'dualboot/tty.manifest':(0o444,work/'tty.manifest')}
    for name in ('passwd','group'):
        assert 'system/etc/'+name not in source;add['system/etc/'+name]=(0o644,ttyroot/'etc'/name)
    for f in sorted(ttyroot.rglob('*')):
        if f.is_file() and not f.is_symlink():add['dualboot/tty/'+str(f.relative_to(ttyroot))]=(f.stat().st_mode&0o777,f)
    commands=[]
    for name in ['dualboot','root','run','dualboot/tty']:
        if name not in source:commands.append(f'mkdir 0755 {name}')
        else:assert source[name][0]&0o170000==0o40000
    for f in sorted(ttyroot.rglob('*')):
        name='dualboot/tty/'+str(f.relative_to(ttyroot))
        if f.is_symlink():commands.append(f'ln {os.readlink(f)} {name}')
        elif f.is_dir():commands.append(f'mkdir {f.stat().st_mode&0o7777:04o} {name}')
    for name,(mode,f) in add.items():commands.append(f'add {mode:04o} {name} {f}')
    with (work/'cpio.log').open('w') as log:
        subprocess.run([str(magisk),'cpio','ramdisk.cpio',*commands],cwd=unpack,check=True,stdout=log,stderr=subprocess.STDOUT)
    return [rcpath]

def validate_archive(source,work,changed):
    actual=entries(work/'unpack/ramdisk.cpio')
    assert set(source)<=set(actual)
    for name in source:
        if name not in changed:assert actual[name]==source[name],name
    assert set(n for n in source if source[n]!=actual[n])==set(changed)
    assert actual['init']==source['init']
    old_meta=cpio_metadata((work/'source-ramdisk.cpio').read_bytes());new_meta=cpio_metadata((work/'unpack/ramdisk.cpio').read_bytes())
    for name in source:assert old_meta[name]==new_meta[name],f'archive metadata {name}'
    return actual

def publish(original,work,actual,report,published,before,backup,pack,ramdisk_format):
    output=work/published.name
    run([ROOT/'libmagiskboot.so','repack',original,output],pack)
    ramdisk_size=int.from_bytes(output.read_bytes()[16:20],'little')
    margin=ramdisk_margin(json.loads(PROFILE.read_text()),ramdisk_size)
    restored=restore_samsung_trailer(original,output)
    verify=work/'verify';verify.mkdir()
    checked=subprocess.run([str(ROOT/'libmagiskboot.so'),'unpack','-h',str(output)],cwd=verify,capture_output=True,text=True,check=True)
    (work/'verify-unpack.log').write_text(checked.stdout+checked.stderr)
    assert f'RAMDISK_FMT     [{ramdisk_format}]' in checked.stdout+checked.stderr
    assert entries(verify/'ramdisk.cpio')==actual
    preserved=[]
    for name in ('kernel','kernel_dtb','dtb','recovery_dtbo','second','extra','header'):
        if (work/'unpack'/name).exists():
            assert (work/'unpack'/name).read_bytes()==(verify/name).read_bytes(),name
            preserved.append(name)
    src=original.read_bytes();out=output.read_bytes()
    for a,b in [(0,16),(20,576),(608,1636),(1644,1660)]:assert src[a:b]==out[a:b],f'header {a}:{b}'
    assert output.stat().st_size<=original.stat().st_size,'output exceeds source size'
    original_meta=report['source_metadata'];output_meta=avb_metadata(out)
    for key in ['flags','algorithm','rollback_index','rollback_index_location','public_key_sha256','samsung_seandroid','samsung_signer_v2']:
        assert original_meta[key]==output_meta[key],key
    marker=b'SEANDROIDENFORCE';tail=src[src.index(marker):original_meta['original_image_size']]
    assert out[out.index(marker):out.index(marker)+len(tail)]==tail,'Samsung trailer changed'
    assert sha(original)==before and sha(backup)==before
    with tempfile.NamedTemporaryFile(prefix='.'+published.stem+'-',dir=ROOT,delete=False) as staged:
        with output.open('rb') as image:shutil.copyfileobj(image,staged)
        staged.flush();os.fsync(staged.fileno());staged_path=Path(staged.name)
    staged_path.chmod(0o644);os.replace(staged_path,published)
    report.update(output=str(published),output_sha256=sha(published),preserved_components=preserved,image_generated=True,output_metadata=output_meta,samsung_trailer_restored_bytes=restored,
        ramdisk_format=ramdisk_format,ramdisk_compressed_bytes=ramdisk_size,ramdisk_window_margin=margin)
    (work/'verification.json').write_text(json.dumps(report,indent=2)+'\n')

def probe(original,size):
    published=ROOT/('recovery-probe-size.img' if size else 'recovery-probe.img');assert original!=published.resolve() and not published.is_symlink()
    work=Path(tempfile.mkdtemp(prefix='probe-',dir=ROOT/'build'))
    source,before,backup=inspect(original,work)
    marker=work/'dualboot.probe';marker.write_text('Ramdisk change probe. No dual-boot code is present.\n')
    if size:
        with marker.open('ab') as f:f.write(os.urandom(int(size*1048576)));f.write(bytes(int(size*1048576)))
    with (work/'cpio.log').open('w') as log:
        subprocess.run([str(ROOT/'libmagiskboot.so'),'cpio','ramdisk.cpio',f'add 0444 dualboot.probe {marker}'],cwd=work/'unpack',check=True,stdout=log,stderr=subprocess.STDOUT)
    actual=validate_archive(source,work,[])
    assert set(actual)-set(source)=={'dualboot.probe'}
    report={'probe':f'stock ramdisk plus one file: {size} MiB random + {size} MiB zero' if size else 'stock ramdisk plus one text file','original':str(original),'original_sha256':before,'backup':str(backup),'work':str(work),
        'hardware_tested':False,'image_generated':False,'source_metadata':avb_metadata(original.read_bytes())}
    publish(original,work,actual,report,published,before,backup,work/'unpack','gzip')
    report['ramdisk_cpio_bytes']=(work/'unpack/ramdisk.cpio').stat().st_size
    (work/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    assert report['output_sha256']!=before
    (ROOT/'build/latest-probe.txt').write_text(str(work)+'\n')
    print(json.dumps(report,indent=2))

def main():
    p=argparse.ArgumentParser();p.add_argument('image',type=Path,nargs='?',default=ROOT/'recovery.img');p.add_argument('--validate-only',action='store_true');p.add_argument('--probe',action='store_true');p.add_argument('--probe-size',type=float,default=0);args=p.parse_args()
    original=args.image.resolve();assert original.is_file()
    assert os.environ.get('PATCHVBMETAFLAG','').lower() not in ('1','true'), 'refusing AVB weakening'
    (ROOT/'build').mkdir(exist_ok=True)
    if args.probe or args.probe_size:return probe(original,args.probe_size)
    published=ROOT/'recovery-dualboot.img';assert original!=published.resolve() and not published.is_symlink()
    work=Path(tempfile.mkdtemp(prefix='dualboot-',dir=ROOT/'build'))
    source,before,backup=inspect(original,work);policy_check(source,work)
    run(['aarch64-linux-gnu-gcc','-static','-Wall','-Wextra','-Werror',ROOT/'tests/fb_mode.c','-o',work/'fb-mode'],ROOT)
    run([work/'fb-mode'],ROOT)
    run(['aarch64-linux-gnu-gcc','-static',ROOT/'tests/linux_abi.c','-o',work/'linux-abi'],ROOT)
    abi=subprocess.check_output([str(work/'linux-abi')],text=True).strip()
    assert list(map(int,abi.split()))==[32768,524288,2048,1030,80,160,24,24,48,24],abi
    (work/'linux-abi.txt').write_text(abi+'\n')
    ttyroot=work/'ttyroot';ttyroot.mkdir()
    profile=json.loads(PROFILE.read_text());cell=profile['terminal_cell'];inset=profile['terminal_insets']
    tty,busybox,applets=prepare_rootfs(work,ttyroot,[f'-DCELL_W={cell[0]}',f'-DCELL_H={cell[1]}',f'-DTOP_INSET={inset[0]}',f'-DBOTTOM_INSET={inset[1]}'])
    for name in ('reboot','poweroff','halt'):(ttyroot/'bin'/name).unlink()
    (ttyroot/'etc/profile').write_text('export HISTFILE=/root/.ash_history HISTSIZE=1000 HISTFILESIZE=1000\numask 022\nreboot() { /system/bin/reboot "$@"; }\npoweroff() { /system/bin/reboot -p; }\n')
    shutil.copyfile('/usr/share/doc/rustc/copyright',ttyroot/'usr/share/licenses/rustc-copyright')
    (ttyroot/'root/README.txt').write_text('Supervised root TTY with full device access and an on-screen keyboard.\nUse exit or both volume keys to return to Samsung recovery.\nPartitions are not mounted automatically. /root and /run are RAM only.\n')
    manifest=work/'tty.manifest';lines=[]
    for f in sorted(ttyroot.rglob('*')):
        if f.is_symlink():lines.append(f'{hashlib.sha256(os.readlink(f).encode()).hexdigest()} l tty/{f.relative_to(ttyroot)}')
        elif f.is_file():lines.append(f'{sha(f)} {"x" if f.stat().st_mode&0o111 else "f"} tty/{f.relative_to(ttyroot)}')
    manifest.write_text('\n'.join(lines)+'\n')
    menu,supervisor=rust_build(work,tty,manifest)
    changed=integrate(source,work,menu,supervisor,ttyroot)
    actual=validate_archive(source,work,changed)
    ramdisk_size=compress_ramdisk(work);margin=ramdisk_margin(json.loads(PROFILE.read_text()),ramdisk_size)
    report={'original':str(original),'original_sha256':before,'backup':str(backup),'work':str(work),
        'profile':json.loads(PROFILE.read_text()),'changed_original_entries':changed,'original_entries':len(source),
        'new_entries':len(actual)-len(source),'ttyroot':str(ttyroot),'busybox_applets':len(applets),
        'menu_sha256':sha(menu),'supervisor_sha256':sha(supervisor),'tty_sha256':sha(tty),
        'ramdisk_format':'xz','ramdisk_compressed_bytes':ramdisk_size,'ramdisk_window_margin':margin,
        'hardware_tested':False,'image_generated':False,'source_metadata':avb_metadata(original.read_bytes())}
    (work/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    subprocess.run([sys_executable(),str(ROOT/'tests/test_dualboot.py'),'--work',str(work)],check=True)
    assert sha(original)==before and sha(backup)==before
    if not args.validate_only:publish(original,work,actual,report,published,before,backup,work/'repack','xz')
    (ROOT/'build/latest-dualboot.txt').write_text(str(work)+'\n')
    print(json.dumps(report,indent=2))

def sys_executable():
    import sys
    return sys.executable

if __name__=='__main__':main()
