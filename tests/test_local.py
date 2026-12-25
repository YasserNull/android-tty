#!/usr/bin/env python3
import json
from pathlib import Path
import subprocess
import sys
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from build import entries, sha
work=Path((ROOT/'build/latest.txt').read_text().strip())
r=json.loads((work/'verification.json').read_text())
assert sha(Path(r['original']))==r['original_sha256']
assert sha(Path(r['output']))==r['output_sha256']
a=entries(work/'unpack/ramdisk.cpio'); b=entries(work/'verify/ramdisk.cpio')
assert a==b
assert b['init']==(0o100755,(work/'screen-test-init').read_bytes())
# ELF64 e_machine = AArch64; no PT_INTERP (standalone static payload).
data=b['init'][1]
assert data[:5]==b'\x7fELF\x02' and int.from_bytes(data[18:20],'little')==183
phoff=int.from_bytes(data[32:40],'little')
phsize=int.from_bytes(data[54:56],'little'); count=int.from_bytes(data[56:58],'little')
assert all(int.from_bytes(data[phoff+i*phsize:phoff+i*phsize+4],'little')!=3 for i in range(count))
subprocess.run([str(work/'screen-test-init'),'--self-test'],check=True)
p=subprocess.run([str(work/'screen-test-init')],capture_output=True)
assert p.returncode==2 and b'PID 1' in p.stderr
print('Original/output hashes, unpacked payload, static AArch64 ELF, safe host guard passed')
