#!/usr/bin/env python3
"""Build pinned static BusyBox with real ash editing/history/job-control features."""
from pathlib import Path
import hashlib
import platform
import subprocess
import tarfile
import urllib.request
assert platform.machine()=='aarch64', 'This BusyBox build targets the current AArch64 host'
ROOT=Path(__file__).resolve().parents[1]
directory=ROOT/'build/deps';directory.mkdir(parents=True,exist_ok=True)
archive=directory/'busybox-1.37.0.tar.bz2'
expected='3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4'
if not archive.exists():
    with urllib.request.urlopen('https://busybox.net/downloads/busybox-1.37.0.tar.bz2',timeout=120) as response:
        archive.write_bytes(response.read())
assert hashlib.sha256(archive.read_bytes()).hexdigest()==expected
source=directory/'busybox-1.37.0'
if not source.exists():
    with tarfile.open(archive) as tar:tar.extractall(directory,filter='data')
config=source/'.config'
with (directory/'busybox-config.log').open('w') as log:
    if not config.exists():subprocess.run(['make','defconfig'],cwd=source,stdout=log,stderr=subprocess.STDOUT,check=True)
    # Disable x86 SHA assembly and optional tc code incompatible with this host's headers.
    options={'STATIC':'y','PIE':'n','FEATURE_EDITING':'y','FEATURE_EDITING_HISTORY':'1000',
             'FEATURE_EDITING_SAVEHISTORY':'y','FEATURE_EDITING_SAVE_ON_EXIT':'y',
             'FEATURE_TAB_COMPLETION':'y','FEATURE_USERNAME_COMPLETION':'y',
             'FEATURE_EDITING_FANCY_PROMPT':'y','FEATURE_EDITING_WINCH':'y',
             'FEATURE_EDITING_VI':'y','ASH':'y','ASH_JOB_CONTROL':'y','ASH_EXPAND_PRMT':'y','TC':'n','SHA1_HWACCEL':'n','SHA256_HWACCEL':'n'}
    original=config.read_text();lines=original.splitlines()
    for key,value in options.items():
        key='CONFIG_'+key
        replacement=f'{key}={value}' if value!='n' else '# '+key+' is not set'
        for i,line in enumerate(lines):
            if line.startswith(key+'=') or line=='# '+key+' is not set':lines[i]=replacement;break
        else:lines.append(replacement)
    updated='\n'.join(lines)+'\n'
    if updated!=original:
        config.write_text(updated)
        subprocess.run(['make','oldconfig'],cwd=source,input=b'\n'*5000,stdout=log,stderr=subprocess.STDOUT,check=True)
with (directory/'busybox-build.log').open('w') as log:
    subprocess.run(['make','-j8'],cwd=source,stdout=log,stderr=subprocess.STDOUT,check=True)
print('Built static BusyBox:',source/'busybox')
