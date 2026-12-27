#!/usr/bin/env python3
"""Refill the existing single-player profile's local earnable gem balance.
No purchase API, entitlements, product IDs, network, or game executable edits.
Recognizes the exact main profile table schema and changes one signed integer.
"""
from pathlib import Path
import os, stat, struct, sys, tempfile

BALANCE = 999_999
SCHEMA = [('COL_ID',3),('COL_POINTS',3),('COL_LEVEL_SELECT_SKIP',0),
          ('COL_SHOWN_WM',0),('COL_SHOWN_WM_HELP',0),('COL_SHOWN_STORE_INTRO',0),
          ('COL_SHOWGAMEPAD',0),('COL_GAMECONFIG',3)]

def points_offset(data):
    """Strictly validate the tested table's schema, one row and all cells."""
    def u32(pos): return struct.unpack_from('<I',data,pos)[0]
    if len(data)>65536 or len(data)<12 or u32(0)!=len(SCHEMA) or u32(4)!=0:
        raise ValueError('unsupported header')
    pos=8
    for name,kind in SCHEMA:
        n=struct.unpack_from('<H',data,pos)[0]; pos+=2
        # Helo's name string uses the first byte followed by doubled bytes.
        expected=name[0].encode('ascii')+b''.join(bytes([c,c]) for c in name.encode('ascii')[1:])+b'\0'
        if n!=len(name) or data[pos:pos+n*2]!=expected:
            raise ValueError('unsupported column')
        pos+=2*n
        if u32(pos)!=kind: raise ValueError('unsupported column type')
        pos+=4
    if u32(pos)!=1: raise ValueError('unsupported row count')
    pos+=4; offset=None
    for name,kind in SCHEMA:
        width=4 if kind==3 else 1
        if pos+5+width>len(data) or u32(pos)!=kind or data[pos+4] not in (0,1):
            raise ValueError('unsupported row field')
        if name=='COL_POINTS': offset=pos+5
        if kind==0 and data[pos+5] not in (0,1): raise ValueError('invalid Boolean field')
        pos+=5+width
    if offset is None or pos!=len(data): raise ValueError('unexpected trailing data')
    return offset

def refill(path, backup_dir):
    if not path.is_file() or path.is_symlink():
        print('Offline gems: profile not present yet; skipped (create a save and relaunch).'); return False
    original=path.read_bytes(); offset=points_offset(original)
    balance=struct.unpack_from('<i',original,offset)[0]
    if balance<0: raise ValueError('negative balance; untouched')
    if balance>=BALANCE:
        print(f'Offline gems: balance already {balance:,}; no write.'); return False
    updated=bytearray(original);struct.pack_into('<i',updated,offset,BALANCE)
    assert points_offset(updated)==offset
    assert original[:offset]==updated[:offset] and original[offset+4:]==updated[offset+4:]
    # Save the first unmodified profile once; do not overwrite that backup.
    backup_dir.mkdir(parents=True,exist_ok=True)
    backup=backup_dir/'Profile_MainSave_0.table.original'
    if not backup.exists():
        with backup.open('xb') as f: f.write(original); f.flush(); os.fsync(f.fileno())
    if path.read_bytes()!=original: raise ValueError('profile changed during read')
    fd,tmp=tempfile.mkstemp(prefix='.heman-gems-',dir=path.parent)
    try:
        with os.fdopen(fd,'wb') as f:
            f.write(updated);f.flush();os.fsync(f.fileno())
        try: os.chmod(tmp,stat.S_IMODE(path.stat().st_mode))
        except OSError: pass
        os.replace(tmp,path)
    finally:
        if os.path.exists(tmp): os.unlink(tmp)
    if path.read_bytes()!=updated: raise OSError('refill readback failed')
    print(f'Offline gems: {balance:,} -> {BALANCE:,} (local profile; original backup retained).')
    return True

if __name__=='__main__':
    try: refill(Path(sys.argv[1]),Path(sys.argv[2]))
    except (OSError,ValueError,struct.error,IndexError) as e:
        print('Offline gems: skipped:',e,file=sys.stderr);sys.exit(1)
