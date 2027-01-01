#!/usr/bin/env python3
"""phone-run.py 'command' [seconds]: runs a command in the phone's shell over USB serial and prints its output."""
import os, select, sys, termios, time, tty
f = os.open('/dev/ttyACM0', os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK); tty.setraw(f); termios.tcflush(f, termios.TCIOFLUSH)
mark = 'qkx%d' % time.time_ns(); cmd = "\x03\n set +H\n echo '%s'BEGIN; { %s\n } 2>&1; echo '%s'END$?\n" % (mark, sys.argv[1], mark)
data = cmd.encode()
end = time.time() + float(sys.argv[2] if len(sys.argv) > 2 else 15); out = b''
b, e = (mark + 'BEGIN\r\n').encode(), (mark + 'END').encode()
while time.time() < end:
    r, w, _ = select.select([f], [f] if data else [], [], .2)
    if w: data = data[os.write(f, data[:64]):]
    if r: out += os.read(f, 65536)
    if b in out and b'\n' in out.split(b, 1)[1].partition(e)[2]: break
if b not in out: sys.exit('no answer: %r' % out[-300:])
body = out.split(b, 1)[1]; print(body.split(e)[0].decode(errors='replace').replace('\r', ''), end='')
if e not in body: sys.exit('timed out')
sys.exit(int(body.split(e)[1].split(b'\r')[0] or 0))
