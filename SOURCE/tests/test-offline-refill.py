#!/usr/bin/env python3
"""Exercise the actual launcher opt-in block and helper using synthetic saves."""
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

root=Path(__file__).resolve().parents[2]
app=root/'APPS/HeMan_RGDSPlus'
helper=app/'tools/offline-points.py'
spec=importlib.util.spec_from_file_location('offline_points',helper)
mod=importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
src=(app/'launch.sh').read_text()
start=src.index('# Optional local single-player gem balance.')
end=src.index('echo "Selected rendering path:',start)
block=src[start:end]

def fixture(balance):
    buf=bytearray(struct.pack('<II',len(mod.SCHEMA),0))
    for name,kind in mod.SCHEMA:
        buf.extend(struct.pack('<H',len(name)))
        buf.extend(name[0].encode()+b''.join(bytes([c,c]) for c in name.encode()[1:])+b'\0')
        buf.extend(struct.pack('<I',kind))
    buf.extend(struct.pack('<I',1))
    for name,kind in mod.SCHEMA:
        buf.extend(struct.pack('<IB',kind,1))
        buf.extend(struct.pack('<i',balance if name=='COL_POINTS' else 1) if kind==3 else b'\x00')
    return bytes(buf)

def with_balance(data,value):
    updated=bytearray(data)
    struct.pack_into('<i',updated,mod.points_offset(data),value)
    return bytes(updated)

def trial(initial,setting,expected,backup_expected):
    with tempfile.TemporaryDirectory() as d:
        base=Path(d)
        game=base/'gamedata'
        profile=game/'SaveData/database/Profile_MainSave_0.table'
        profile.parent.mkdir(parents=True)
        if initial is not None: profile.write_bytes(initial)
        (base/'tools').mkdir()
        shutil.copy2(helper,base/'tools/offline-points.py')
        (base/'config').mkdir()
        if setting is not None: (base/'config/offline-points.txt').write_text(setting+'\n')
        proc=subprocess.run(['sh','-c','set -u\n'+block+'\necho GAME_LAUNCH_CONTINUES'],env={**os.environ,'BASE':str(base),'GAME':str(game)},capture_output=True,text=True,check=True)
        assert 'GAME_LAUNCH_CONTINUES' in proc.stdout
        assert (profile.read_bytes() if profile.exists() else None)==expected
        backup=base/'backups/offline-points/Profile_MainSave_0.table.original'
        assert (backup.read_bytes() if backup.exists() else None)==backup_expected
        if setting=='on' and backup_expected is not None:
            # Idempotence, spending then refill, backup remains unchanged, disable.
            again=lambda:subprocess.run(['sh','-c',block],env={**os.environ,'BASE':str(base),'GAME':str(game)},capture_output=True,text=True,check=True)
            again()
            assert profile.read_bytes()==expected
            spent=with_balance(profile.read_bytes(),47)
            profile.write_bytes(spent)
            again()
            assert profile.read_bytes()==expected and backup.read_bytes()==backup_expected
            profile.write_bytes(spent)
            (base/'config/offline-points.txt').write_text('off\n')
            again()
            assert profile.read_bytes()==spent and backup.read_bytes()==backup_expected

data=fixture(1234)
refilled=with_balance(data,999999)
for setting in ('off','invalid','',None):
    trial(data,setting,data,None)
for setting in ('on','999999'):
    trial(data,setting,refilled,data)
high=fixture(1000001)
trial(high,'on',high,None)
trial(None,'on',None,None)
trial(b'invalid table','on',b'invalid table',None)
trial(fixture(-1),'on',fixture(-1),None)
print('PASS: disabled/missing/invalid settings; enabled and legacy settings; exact single-field change; original backup; repeat refill; idempotence; disable; high, missing, malformed and negative saves.')
