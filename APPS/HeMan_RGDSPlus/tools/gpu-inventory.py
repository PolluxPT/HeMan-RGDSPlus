#!/usr/bin/env python3
"""Read-only inventory of stock EGL/Mali userspace, with ELF ABI classification."""
import glob, os, struct
print('Stock GPU inventory (read-only):',flush=True)
for path in ('/proc/device-tree/model','/proc/device-tree/compatible','/sys/module/mali_kbase/version','/sys/class/misc/mali0/device/uevent'):
    try:
        print(path+': '+open(path,'rb').read(1024).decode('utf-8','replace').replace('\x00',' ').strip(),flush=True)
    except OSError:
        pass
roots=('/lib','/lib64','/usr/lib','/usr/lib64','/usr/local/lib','/lib/aarch64-linux-gnu','/usr/lib/aarch64-linux-gnu','/lib/arm-linux-gnueabihf','/usr/lib/arm-linux-gnueabihf','/usr/lib/arm-linux-gnueabi','/vendor/lib','/vendor/lib64')
seen=set(); arm32=0
for folder in roots:
    for pat in ('libmali*.so*','libEGL*.so*','libGLESv1_CM*.so*'):
        for path in sorted(glob.glob(os.path.join(folder,pat))):
            target=os.path.realpath(path)
            if target in seen: continue
            seen.add(target)
            try:
                h=open(target,'rb').read(20)
                if h[:4]!=b'\x7fELF' or len(h)<20: continue
                machine=struct.unpack_from('<H' if h[5]==1 else '>H',h,18)[0]
                abi={40:'ARM32',183:'ARM64'}.get(machine,'ELF machine '+str(machine))
                print(f'  {path} -> {target} [{abi}]',flush=True)
                if machine==40 and 'mali' in os.path.basename(target).lower(): arm32+=1
            except OSError: pass
print('Stock ARM32 Mali candidates:',arm32,'(presence alone does not prove GLES1 compatibility)',flush=True)
