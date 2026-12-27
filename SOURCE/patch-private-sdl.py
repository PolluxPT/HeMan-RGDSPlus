#!/usr/bin/env python3
"""Private SDL 2.32.4 (Debian ARMHF): add 4:3 modes for the 1024x768 panel.
SDL's zlib-licensed Wayland mode table includes resolutions larger than this
panel. Substitute three unused entries, leaving all <=1024x768 modes and
code unchanged. This is a modified SDL build; not an original distribution.
Exact input digest and a unique table signature prevent accidental patching.
Source equivalent: SDL/src/video/wayland/SDL_waylandvideo.c, mode_list[].
"""
import hashlib, struct, pathlib, sys
src, dst = map(pathlib.Path, sys.argv[1:3])
b = src.read_bytes()
assert hashlib.sha256(b).hexdigest() == 'c6d74d64017e281a2748f72ef81b31859d8fe81ae703bb2fb2f99f54aec04962', 'Unexpected SDL build'
old = [(1400,1050),(1280,1024),(1280,960),(1152,864),(1024,768),(800,600),(640,480)]
new = [(512,384),(1280,1024),(448,336),(384,288),(1024,768),(800,600),(640,480)]
pack = lambda l: b''.join(struct.pack('<II',*v) for v in l)
a,c=pack(old),pack(new)
assert b.count(a)==1
out=b.replace(a,c,1)
assert len(out)==len(b) and out.count(c)==1
dst.write_bytes(out)
print('Modified private SDL SHA256:', hashlib.sha256(out).hexdigest())
