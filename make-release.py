#!/usr/bin/env python3
"""make-release.py URL phone-files.tar.zst arch.img.zst: writes release.json, which pins what the setup accepts."""
import hashlib, json, os, subprocess, sys


def digest(stream):
    h, n = hashlib.sha256(), 0
    while b := stream.read(1 << 22): h.update(b); n += len(b)
    return n, h.hexdigest()


url, *paths = sys.argv[1:]; files = {}
for p in paths:
    with open(p, 'rb') as f: size, sha = digest(f)
    files[os.path.basename(p)] = {'size': size, 'sha256': sha}
    if p.endswith('.img.zst'):
        with open(p, 'rb') as f: z = subprocess.Popen(['zstd', '-dcq'], stdin=f, stdout=subprocess.PIPE)
        raw, sha = digest(z.stdout)
        if z.wait() or raw % (1 << 20): sys.exit('%s: damaged or not whole megabytes' % p)
        files[os.path.basename(p)].update(raw_size=raw, raw_sha256=sha)
with open(os.path.join(os.path.dirname(os.path.realpath(__file__)), 'release.json'), 'w') as f: json.dump({'url': url.rstrip('/') + '/', 'files': files}, f, indent=1); f.write('\n')
