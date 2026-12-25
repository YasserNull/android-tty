#!/usr/bin/env python3
"""Offline archive, init-state model and real-process watchdog fault injection."""
import argparse
import hashlib
import json
import lzma
import os
from pathlib import Path
import re
import signal
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import struct
import zlib
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from build import entries,sha
from build_tty import check_static_aarch64
from image_metadata import avb_metadata,restore_samsung_trailer
from build_dualboot import PROFILE,ramdisk_margin

def test_samsung_metadata():
    trailer=b'SEANDROIDENFORCE'+b'SignerVer02'+bytes((i%251)+1 for i in range(544-27))
    assert len(trailer)==544
    def fixture(tail):
        image=bytearray(4096);image[512:512+len(tail)]=tail;image[2048:2052]=b'AVB0'
        image[-64:]=struct.pack('>4sIIQQQ28s',b'AVBf',1,0,512+len(tail),2048,256,b'\0'*28)
        return image
    with tempfile.TemporaryDirectory(prefix='dualboot-samsung-') as tmp:
        original=Path(tmp)/'original';candidate=Path(tmp)/'candidate'
        original.write_bytes(fixture(trailer));candidate.write_bytes(fixture(trailer[:-16]))
        before=original.read_bytes();assert restore_samsung_trailer(original,candidate)==16
        restored=candidate.read_bytes();assert restored[512:1056]==trailer
        assert avb_metadata(restored)['original_image_size']==1056
        assert original.read_bytes()==before and restore_samsung_trailer(original,candidate)==0
        bad=fixture(trailer[:-16]);bad[550]^=1;candidate.write_bytes(bad)
        try:restore_samsung_trailer(original,candidate)
        except ValueError:pass
        else:raise AssertionError('changed signer prefix accepted')
        assert candidate.read_bytes()==bad
    print('Samsung trailer: restore truncated bytes in zero padding; update footer; reject unexpected changes')

def test_ramdisk_window(work,report):
    profile=json.loads(PROFILE.read_text())
    assert ramdisk_margin(profile,14421790)>0 and ramdisk_margin(profile,17825792)==0
    for size in (17825793,18455937,18754544):
        try:ramdisk_margin(profile,size)
        except ValueError:pass
        else:raise AssertionError(f'ramdisk of {size} bytes accepted over the device tree')
    packed=(work/'repack/ramdisk.cpio').read_bytes()
    assert packed[:6]==b'\xfd7zXZ\0' and packed[7]==1
    assert len(packed)==report['ramdisk_compressed_bytes'] and ramdisk_margin(profile,len(packed))==report['ramdisk_window_margin']
    assert lzma.decompress(packed)==(work/'unpack/ramdisk.cpio').read_bytes()
    print('bootloader ramdisk window: stock size fits, failed 2026-12-04 size rejected, margin',report['ramdisk_window_margin'])

class InitModel:
    def __init__(self,rc):
        self.props={};self.services={};self.actions=[];self.commands=[];self.deadline=None;self.now=0
        for section in re.split(r'\n(?=service |on )','\n'+rc):
            lines=[x.strip() for x in section.strip().splitlines() if x.strip()]
            if not lines:continue
            if lines[0].startswith('on '):self.actions.append((lines[0][3:],lines[1:]))
            elif lines[0].startswith('service '):self.services[lines[0].split()[1]]='stopped'
        self.queue=[]
        self.props.update({'init.svc.'+name:'stopped' for name in self.services})
    def prop(self,k,v):
        if self.props.get(k)==v:return
        self.props[k]=v
        for trigger,commands in self.actions:
            conditions=trigger.split(' && ')
            if all(c.startswith('property:') for c in conditions) and any(c==f'property:{k}={v}' for c in conditions):
                if all(self.props.get(c[9:].split('=',1)[0])==c.split('=',1)[1] for c in conditions):self.queue.append(commands)
    def drain(self):
        for _ in range(100):
            if not self.queue:return
            for line in self.queue.pop(0):
                self.commands.append(line);p=line.split()
                if p[0]=='setprop':self.prop(p[1],p[2])
                elif p[0] in ('start','stop','restart'):
                    self.services[p[1]]='stopped' if p[0]=='stop' else 'running'
                    if p[1]=='dualboot-deadline':self.deadline=None if p[0]=='stop' else self.now+6
                    self.prop('init.svc.'+p[1],self.services[p[1]])
        raise AssertionError('init action loop')
    def boot(self):
        self.queue.extend(c for t,c in self.actions if t=='boot');self.drain()
    def tick(self,n):
        self.now+=n
        if self.deadline is not None and self.now>=self.deadline:
            self.deadline=None;self.prop('init.svc.dualboot-deadline','stopped');self.drain()
    def fallback(self):
        assert self.props['sys.dualboot.active']=='0'
        assert self.services['recovery']=='running'
        assert self.services['dualboot-supervisor']=='stopped'
        assert self.commands.count('start recovery')==1

def test_init(rc):
    assert 'timeout_period 6' in rc
    assert 'onrestart stop dualboot-supervisor' in rc
    assert not any(x in rc for x in ('critical','reboot_on_failure','setenforce','permissive'))
    for failure in ['missing-supervisor','supervisor-hang','supervisor-crash','menu-failure','tty-failure','normal-recovery','deadline-crash']:
        m=InitModel(rc);m.boot()
        if failure in ('missing-supervisor','supervisor-hang'):m.tick(6)
        elif failure=='supervisor-crash':m.prop('init.svc.dualboot-supervisor','stopped');m.drain()
        elif failure=='deadline-crash':m.prop('init.svc.dualboot-deadline','stopped');m.drain()
        else:m.prop('sys.dualboot.fallback','1');m.drain()
        m.fallback();m.tick(30);m.prop('sys.dualboot.lease','a');m.drain();m.fallback()
    m=InitModel(rc);m.boot()
    for i in range(20):m.tick(1);m.prop('sys.dualboot.lease','a' if i%2==0 else 'b');m.drain()
    assert m.props['sys.dualboot.active']=='1' and 'recovery' not in m.services
    m.tick(6);m.fallback()
    print('init action model: default fallback, leases, supervisor/deadline failures, one-way latch passed')

def test_process(work):
    with tempfile.TemporaryDirectory(prefix='dualboot-fixtures-') as tmp:
        fixture=Path(tmp)/'fixture'
        fixture.write_text('#!'+sys.executable+'\n'+'''import os,socket,sys,time,signal,struct
s=socket.socket(fileno=3)
mode=sys.argv[1]
if mode=='startup-hang':time.sleep(5)
if mode=='crash':os.kill(os.getpid(),signal.SIGKILL)
if mode=='exit':sys.exit(0)
s.send(b'R'+struct.pack('<Q',1))
if mode=='ready-hang':time.sleep(5)
if mode=='replay':
 s.send(b'H'+struct.pack('<Q',1));time.sleep(5)
if mode=='bad-packet':
 s.send(b'invalid');time.sleep(5)
if mode=='idle-healthy':
 for i in range(2,32):s.send(b'H'+struct.pack('<Q',i));time.sleep(.04)
sys.exit(0)
''');fixture.chmod(0o755)
        for mode,expected in [('startup-hang','TimedOut'),('ready-hang','TimedOut'),('replay','Other'),('bad-packet','Other'),('crash','exit=-1'),('exit','exit=0'),('idle-healthy','exit=0')]:
            before=time.monotonic();p=subprocess.run([str(work/'supervisor-probe'),str(fixture),mode],capture_output=True,text=True,timeout=5,check=True)
            assert expected in p.stdout,(mode,p.stdout,p.stderr)
            if mode=='idle-healthy':assert p.stdout.count('LEASE')>=2 and time.monotonic()-before>=1
            print('watchdog process:',mode,'passed')
        missing=subprocess.run([str(work/'supervisor-probe'),str(Path(tmp)/'missing'),'exit'],capture_output=True)
        assert missing.returncode!=0
    print('real process tests: startup/ready hangs, crashes, malformed/replayed heartbeats and idle health passed')

def test_manifest(work):
    with tempfile.TemporaryDirectory(prefix='dualboot-manifest-') as tmp:
        base=Path(tmp);shutil.copytree(work/'ttyroot',base/'tty',symlinks=True);shutil.copyfile(work/'tty.manifest',base/'tty.manifest')
        command=[str(work/'supervisor-probe'),'--manifest',str(base)]
        assert subprocess.run(command,capture_output=True).returncode==0
        busybox=base/'tty/bin/busybox';saved=busybox.read_bytes()
        busybox.unlink();assert subprocess.run(command,capture_output=True).returncode!=0
        busybox.write_bytes(saved);busybox.chmod(0o755)
        busybox.write_bytes(saved+b'corruption');assert subprocess.run(command,capture_output=True).returncode!=0
        busybox.write_bytes(saved)
        old_manifest=(base/'tty.manifest').read_text()
        wrong=bytearray(saved);wrong[18:20]=struct.pack('<H',62);busybox.write_bytes(wrong)
        changed=old_manifest.replace(hashlib.sha256(saved).hexdigest()+' x tty/bin/busybox',hashlib.sha256(wrong).hexdigest()+' x tty/bin/busybox')
        assert changed!=old_manifest;(base/'tty.manifest').write_text(changed)
        assert subprocess.run(command,capture_output=True).returncode!=0
    print('production TTY manifest: Python/Rust hashes agree; missing/corrupt/wrong-architecture BusyBox rejected')

def main():
    p=argparse.ArgumentParser();p.add_argument('--work',type=Path);args=p.parse_args()
    work=args.work or Path((ROOT/'build/latest-dualboot.txt').read_text().strip())
    report=json.loads((work/'verification.json').read_text())
    test_samsung_metadata();test_ramdisk_window(work,report)
    assert sha(Path(report['original']))==report['original_sha256']==sha(Path(report['backup']))
    a=entries(work/'unpack/ramdisk.cpio')
    inventory=json.loads((work/'source-inventory.json').read_text())
    assert set(inventory)<=set(a)
    for n,old in inventory.items():
        if n not in report['changed_original_entries']:assert a[n][0]==int(old['mode'],8) and hashlib.sha256(a[n][1]).hexdigest()==old['sha256'],n
    for n in ['init','system/bin/init','system/bin/recovery','sepolicy','prop.default','plat_file_contexts','plat_property_contexts']:
        assert hashlib.sha256(a[n][1]).hexdigest()==inventory[n]['sha256'],n
    for n,key in [('dualboot/boot-menu','menu_sha256'),('dualboot/boot-supervisor','supervisor_sha256'),('dualboot/tty/init','tty_sha256')]:
        assert hashlib.sha256(a[n][1]).hexdigest()==report[key];check_static_aarch64(work/'unpack'/n if (work/'unpack'/n).exists() else work/'tty-init' if n.endswith('tty/init') else work/'rust/release'/n.split('/')[-1])
    rc=a['system/etc/init/hw/init.rc'][1].decode()
    assert rc.startswith('import /init.dualboot.rc\n')
    block=re.search(r'^service recovery [^\n]+\n((?:[ \t].*\n|\n)*)',rc,re.M)[0]
    assert block.count('disabled')==1 and 'socket recovery stream 422 system system' in block and 'seclabel u:r:recovery:s0' in block
    test_init(a['init.dualboot.rc'][1].decode());test_process(work);test_manifest(work)
    preview=work/'menu-preview.ppm'
    subprocess.run([str(work/'supervisor-probe'),'--preview',str(preview)],check=True)
    data=preview.read_bytes().split(b'\n',3)[3];assert len(data)==1080*2400*3
    def chunk(tag,payload):return struct.pack('>I',len(payload))+tag+payload+struct.pack('>I',zlib.crc32(tag+payload)&0xffffffff)
    png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1080,2400,8,2,0,0,0))
    raw=b''.join(b'\0'+data[i:i+3240] for i in range(0,len(data),3240))
    (work/'menu-preview.png').write_bytes(png+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
    for binary in ('boot-menu','boot-supervisor'):
        refused=subprocess.run([str(work/'rust/release'/binary)],capture_output=True,timeout=3)
        assert refused.returncode!=0
    subprocess.run([str(work/'tty-init'),'--self-test'],check=True)
    assert subprocess.run([str(work/'tty-init'),'--supervised'],capture_output=True).returncode==2
    testroot=work/'tty-app-test-root'
    if not testroot.exists():shutil.copytree(work/'ttyroot',testroot,symlinks=True)
    env=os.environ.copy();env.update(TTY_TEST_WORK=str(work),TTY_TEST_ROOT=str(testroot))
    subprocess.run([sys.executable,str(ROOT/'tests/test_terminal_apps.py')],env=env,check=True)
    if report['image_generated']:
        assert sha(Path(report['output']))==report['output_sha256']
        assert entries(work/'verify/ramdisk.cpio')==a
        assert int.from_bytes(Path(report['output']).read_bytes()[16:20],'little')==report['ramdisk_compressed_bytes']
    print('dual-boot offline checks passed; hardware and Android init runtime NOT tested')

if __name__=='__main__':main()
