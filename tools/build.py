#!/usr/bin/env python3
"""Build a standalone screen-test recovery, preserving the source image."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def run(args, cwd):
    subprocess.run([str(a) for a in args], cwd=cwd, check=True)
def entries(path):
    data = path.read_bytes()
    result = {}
    offset = 0
    while True:
        assert data[offset:offset+6] in (b'070701', b'070702'), 'invalid newc archive'
        fields = [int(data[offset+6+i*8:offset+14+i*8],16) for i in range(13)]
        size, namesize = fields[6], fields[11]
        name = data[offset+110:offset+110+namesize-1].decode()
        start = (offset+110+namesize+3)&~3
        if name == 'TRAILER!!!':
            break
        result[name] = (fields[1], data[start:start+size])
        offset = (start+size+3)&~3
    return result

def main():
    original = Path(sys.argv[1] if len(sys.argv)>1 else ROOT/'recovery.img').resolve()
    before = sha(original)
    (ROOT/'build').mkdir(exist_ok=True)
    # Fresh directory prevents stale components from entering a repack.
    work = Path(tempfile.mkdtemp(prefix=f'screen-test-{before[:12]}-', dir=ROOT/'build'))
    unpack = work/'unpack'; unpack.mkdir()
    verify = work/'verify'; verify.mkdir()
    magisk = ROOT/'libmagiskboot.so'
    run([magisk,'unpack','-h',original],unpack)
    source_entries = entries(unpack/'ramdisk.cpio')
    payload = work/'screen-test-init'
    run(['aarch64-linux-gnu-gcc','-static','-Os','-Wall','-Wextra','-Werror',
         ROOT/'src/screen_test.c','-o',payload], ROOT)
    run([payload,'--self-test'],ROOT)
    run([magisk,'cpio','ramdisk.cpio',f'add 0755 init {payload}'],unpack)
    output = work/'recovery-screen-shutdown-test.img'
    run([magisk,'repack',original,output],unpack)
    run([magisk,'unpack','-h',output],verify)
    new_entries = entries(verify/'ramdisk.cpio')
    assert set(source_entries)==set(new_entries)
    assert new_entries['init']==(0o100755,payload.read_bytes())
    for name in source_entries:
        if name!='init':
            assert source_entries[name]==new_entries[name], name
    preserved = []
    for name in ('kernel','kernel_dtb','dtb','recovery_dtbo','second','extra','header'):
        if (unpack/name).exists():
            assert (unpack/name).read_bytes()==(verify/name).read_bytes(), name
            preserved.append(name)
    assert sha(original)==before, 'source image changed'
    assert output.stat().st_size <= original.stat().st_size, 'output exceeds original size'
    report = {'original':str(original),'original_sha256':before,
              'output':str(output),'output_sha256':sha(output),
              'payload_sha256':sha(payload),'entries':len(new_entries),
              'changed_entries':['init'],'preserved_components':preserved,
              'hardware_tested':False}
    (work/'verification.json').write_text(json.dumps(report,indent=2)+'\n')
    (ROOT/'build/latest.txt').write_text(str(work)+'\n')
    print(json.dumps(report,indent=2))
if __name__=='__main__':
    main()
