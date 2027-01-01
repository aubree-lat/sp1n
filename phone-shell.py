#!/usr/bin/env python3
"""Interactive shell on the phone (mainline Linux) over USB serial. Leave with ctrl + ]"""
import glob, os, select, sys, termios, tty
p = sorted(glob.glob('/dev/ttyACM*'))
if not p: sys.exit('no serial port: is the phone in mainline linux, with the cable plugged in?')
f = os.open(p[0], os.O_RDWR | os.O_NOCTTY); tty.setraw(f); termios.tcflush(f, termios.TCIFLUSH)
print('connected to %s, leave with ctrl + ]' % p[0]); old = termios.tcgetattr(0); tty.setraw(0)
why = 'closed'
try:
    os.write(f, b'\r')
    while True:
        r = select.select([0, f], [], [])[0]
        if f in r:
            d = os.read(f, 4096)
            if not d: why = 'the phone went away'; break
            os.write(1, d)
        if 0 in r:
            d = os.read(0, 1024)
            if not d or b'\x1d' in d: break
            os.write(f, d)
except OSError as e: why = 'the phone went away (%s)' % e.strerror
finally: termios.tcsetattr(0, termios.TCSADRAIN, old); print('\r\n' + why)
