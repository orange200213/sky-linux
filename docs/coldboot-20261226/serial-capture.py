import os, sys, time, select, tty

raw_path = sys.argv[1]
ev_path = sys.argv[2]
dur = float(sys.argv[3]) if len(sys.argv) > 3 else 300.0

ev = open(ev_path, 'a', buffering=1)
raw = open(raw_path, 'ab', buffering=0)


def ts():
    return time.strftime('%H:%M:%S')


def logev(msg):
    ev.write('[%s] %s\n' % (ts(), msg))


end = time.time() + dur
fd = None
logev('capture start')
while time.time() < end:
    if fd is None:
        try:
            fd = os.open('/dev/ttyACM0', os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            try:
                tty.setraw(fd)
            except Exception:
                pass
            logev('ACM opened')
        except OSError:
            time.sleep(0.05)
            continue
    try:
        r, _, _ = select.select([fd], [], [], 0.2)
    except Exception:
        r = []
    if r:
        try:
            d = os.read(fd, 4096)
        except OSError:
            d = b''
        if d:
            raw.write(d)
        else:
            try:
                os.close(fd)
            except Exception:
                pass
            fd = None
            logev('ACM closed')
            time.sleep(0.1)
logev('capture end')
if fd is not None:
    try:
        os.close(fd)
    except Exception:
        pass
