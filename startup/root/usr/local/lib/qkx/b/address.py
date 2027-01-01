# The chip has no address of its own. Gives it one made from the Wi-Fi address (marked "locally chosen"), only if it asks for one.
import socket, struct, sys, time
w = bytes(int(x, 16) for x in open('/sys/class/net/wlan0/address').read().split(':'))
a = bytes([w[0] | 2]) + w[1:5] + bytes([w[5] ^ 1])
s = socket.socket(31, socket.SOCK_RAW, 1); s.bind((0xffff, 3)); s.settimeout(5)
def ask(op, idx, data=b''):
    s.send(struct.pack('<HHH', op, idx, len(data)) + data)
    while True:
        r = s.recv(1024); ev, i, n = struct.unpack_from('<HHH', r)
        if ev in (1, 2) and struct.unpack_from('<H', r, 6)[0] == op: return r[8], r[9:]
for _ in range(60):
    st, d = ask(0x0003, 0xffff)
    if st == 0 and struct.unpack_from('<H', d)[0]: print('has an address'); sys.exit(0)
    st, d = ask(0x0036, 0xffff)
    if st == 0 and struct.unpack_from('<H', d)[0]:
        st, d = ask(0x0039, struct.unpack_from('<H', d, 2)[0], a[::-1]); print('set', st); sys.exit(st)
    time.sleep(0.25)
print('no answer'); sys.exit(9)
