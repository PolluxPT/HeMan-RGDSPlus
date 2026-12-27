#!/usr/bin/env python3
"""One low-overhead input monitor for volume curve and START+SELECT graceful exit.
RGDS+ stock tested Linux event codes: volume +/- 115/114; Start 315; Select 314.
No inputs are injected into the game and no new mapping is guessed.
"""
import fcntl, glob, os, pathlib, selectors, signal, struct, sys, time
EVENT = struct.Struct('@llHHi')
EV_KEY, UP, DOWN, START, SELECT = 1, 115, 114, 315, 314
GET_KEYS = 0x80604518

def volume_step(level, code, value, now, last, previous_code):
    if code not in (UP, DOWN) or value not in (1, 2):
        return level, False
    if value == 2 and now-last < .18:
        return level, False
    if code == previous_code and now-last < .055:
        return level, False
    return max(0,min(10,level+(1 if code == UP else -1))), True

def chord_pressed(bits):
    return bool(bits[START//8] & (1<<(START%8)) and bits[SELECT//8] & (1<<(SELECT%8)))

def chord_elapsed(pressed, held, now):
    if not pressed:
        return None, False
    held = now if held is None else held
    return held, now-held >= 1.5

def selftest():
    e=EVENT.pack(0,0,EV_KEY,UP,1)
    _,_,kind,code,value=EVENT.unpack(e)
    assert kind==EV_KEY and volume_step(3,code,value,1,0,None)==(4,True)
    assert volume_step(4,UP,2,1.1,1,UP)==(4,False)
    assert volume_step(4,DOWN,1,1.3,1,UP)==(3,True)
    assert volume_step(0,DOWN,1,2,1,None)==(0,True)
    assert volume_step(10,UP,1,2,1,None)==(10,True)
    bits=bytearray(96)
    bits[START//8]|=1<<(START%8); assert not chord_pressed(bits)
    bits[SELECT//8]|=1<<(SELECT%8); assert chord_pressed(bits)
    held,request=chord_elapsed(True,None,10); assert held==10 and not request
    held,request=chord_elapsed(True,held,11.4); assert not request
    held,request=chord_elapsed(True,held,11.5); assert request
    assert chord_elapsed(False,held,12)==(None,False)
    print("EVDEV SELFTEST: raw volume key decoding, repeat suppression, mute/max and 1.5s START+SELECT pass")


def main():
    parent = int(sys.argv[1]); mixer = sys.argv[2]; quitfile = sys.argv[3]
    output = os.open(mixer, os.O_RDWR)
    level = os.pread(output, 1, 0)[0]
    last = 0.; previous_code = None; held = None; requested = None
    sel = selectors.DefaultSelector()
    for path in sorted(glob.glob('/sys/class/input/event*')):
        dev = pathlib.Path(path)
        try:
            name = (dev/'device/name').read_text().strip().lower()
            if 'anbernic' not in name and 'adc-keys' not in name:
                continue
            fd = os.open('/dev/input/'+dev.name, os.O_RDONLY | os.O_NONBLOCK)
            sel.register(fd, selectors.EVENT_READ)
            print('Watching', dev.name, name, flush=True)
        except (OSError, ValueError) as ex:
            print('Input unavailable:', path, str(ex), flush=True)
    ready=pathlib.Path(sys.argv[4])
    if sel.get_map(): ready.write_text("evdev ready\n")
    print('Session volume:', level, '/10; gain=', round(0.35*(level/10)**2, 4), flush=True)
    try:
        while sel.get_map():
            for key, _ in sel.select(timeout=0.05):
                try:
                    data = os.read(key.fd, EVENT.size * 32)
                    if len(data) % EVENT.size:
                        continue
                    for _, _, kind, code, value in EVENT.iter_unpack(data):
                        if kind != EV_KEY or code not in (UP, DOWN) or value not in (1, 2):
                            continue
                        now = time.monotonic()
                        level, accepted=volume_step(level,code,value,now,last,previous_code)
                        if not accepted: continue
                        os.pwrite(output, bytes([level]), 0)
                        last = now
                        previous_code = code
                        print('Volume',level,'/10, gain',round(.35*(level/10)**2,4),flush=True)
                except (OSError, ValueError) as ex:
                    print('Event read failed:', ex, flush=True)
            pressed = False
            for fd in list(sel.get_map()):
                try:
                    keybits = bytearray(96)
                    fcntl.ioctl(fd, GET_KEYS, keybits, True)
                    if chord_pressed(keybits):
                        pressed=True
                except OSError:
                    continue
            now = time.monotonic()
            held, elapsed=chord_elapsed(pressed,held,now)
            if elapsed and requested is None:
                pathlib.Path(quitfile).write_text('START+SELECT\n')
                requested = now
                print('Requested bounded He-Man shutdown.', flush=True)
            if requested is not None and now-requested >= 4:
                print('Graceful-exit timed out; terminating launcher.',flush=True)
                os.kill(parent, signal.SIGTERM)
                break
    finally:
        try: ready.unlink()
        except OSError: pass
        for fd in list(sel.get_map()):
            try: os.close(fd)
            except OSError: pass
        sel.close()
        os.close(output)

if __name__=='__main__':
    if len(sys.argv)>1 and sys.argv[1]=='--selftest': selftest()
    else: main()
