"""The first-time setup: download, this phone's own firmware, a place on its storage, Arch into it.

Runner has the same outside as the runner of a start in sp1n.py, so the menu shows both the same way."""
import hashlib, json, os, random, re, shutil, subprocess, tempfile, threading, time, urllib.error, urllib.request

HERE = os.path.dirname(os.path.realpath(__file__))
DATA = os.environ.get('SP1N_DATA') or os.path.expanduser('~/.local/share/sp1n')
FILES = os.path.join(DATA, 'files')
NEEDED = ('Image', 'startup.cpio.xz', 'qkx23.ko', 'fbprobe.ko', 'fbsetup', 'spot', 'ld-linux-aarch64.so.1', 'libc.so.6', 'libdrm.so.2', 'firmware.cpio')
SIZES = (16, 32, 64, 128)
T = '/data/local/tmp'
# step: where its part of the bar starts (idea and bar from Quadrux's installer)
PARTS = (('phone', 0.0), ('download', .02), ('firmware', .45), ('storage', .48), ('arch', .50), ('settings', .97))
LIB = 'usr/local/lib/qkx/'
WHERE = {'board.bin': 'fw/ath12k/WCN7850/hw2.0/', 'regdb.bin': 'fw/ath12k/WCN7850/hw2.0/', 'a740_sqe.fw': 'fw/qcom/', 'gmu_gen70200.bin': 'fw/qcom/',
         **{'a740_zap.' + e: 'fw/qcom/s23/' for e in ('mdt', 'b00', 'b01', 'b02')},
         **{'cs35l43-%s-dsp1-spk-prot.%s' % (a, e): 's/fw/' for a in ('bot', 'rcv') for e in ('wmfw', 'bin')}}


class Stop(Exception):
    """Ends the setup with (what went wrong, what to do)."""


DONE = os.path.join(DATA, 'setup-done')


def ready(): return os.path.exists(DONE) and all(os.path.exists(os.path.join(FILES, n)) for n in NEEDED)


def release():
    with open(os.path.join(HERE, 'release.json')) as f: return json.load(f)


def cpio(files):
    """A plain archive as the kernel reads it at the start: {path: bytes}, with the folders on the way."""
    out, names = bytearray(), {}
    for path, data in files.items():
        parts = path.split('/')
        for i in range(1, len(parts)): names['/'.join(parts[:i])] = None
        names[path] = data

    def add(name, mode, data, ino):
        n = name.encode() + b'\0'
        head = '070701' + ''.join('%08X' % v for v in (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(n), 0))
        out.extend(head.encode() + n); out.extend(b'\0' * (-len(out) % 4)); out.extend(data); out.extend(b'\0' * (-len(out) % 4))
    for i, (name, data) in enumerate(sorted(names.items()), 1): add(name, 0o40755 if data is None else 0o100644, data or b'', i)
    add('TRAILER!!!', 0, b'', 0); out.extend(b'\0' * (-len(out) % 512))
    return bytes(out)


def speakers(text):
    """The factory calibration of both amplifiers, or None if anything about it looks wrong: then there is no sound, never a guess."""
    rows = {l.split()[0]: l.split()[1:] for l in text.splitlines() if l.strip()}
    try: v = {n: [int(x) for x in rows[n]] for n in ('rdc', 'vsc', 'isc')}
    except (KeyError, ValueError): return None
    if any(len(x) != 2 or not all(0 <= y < 1 << 24 for y in x) for x in v.values()) or not all(4000 < r < 16000 for r in v['rdc']): return None
    return {'RCV_R': v['rdc'][0], 'BOT_R': v['rdc'][1], 'RCV_VSC': v['vsc'][0], 'BOT_VSC': v['vsc'][1], 'RCV_ISC': v['isc'][0], 'BOT_ISC': v['isc'][1]}


class Bar:
    """Only moves forward; each step fills its own part."""

    def __init__(self, parts): self.parts, self.fraction, self.status, self.at = parts, 0.0, 'starting', parts[0][0]

    def step(self, name): self.at = name; self.status = name; self.move(0)

    def move(self, done, status=None):
        starts = [s for _, s in self.parts] + [1.0]; i = [n for n, _ in self.parts].index(self.at)
        self.fraction = max(self.fraction, starts[i] + (starts[i + 1] - starts[i]) * min(max(done, 0), .99))
        if status: self.status = status

    def finish(self, status): self.fraction, self.status = 1.0, status


class Runner:
    kind = 'setup'

    def __init__(self, step, answers, skip=False, now=time.monotonic):
        self.answers, self.skip, self.now = answers, skip, now
        self.steps = [step(n) for n, _ in PARTS]; self.bar = Bar(PARTS); self.log = []
        self.finished = self.jackpot = self.cancelled = False
        self.children, self.lock = set(), threading.Lock()

    def usb_works(self): return False
    arch_works = script_running = usb_works

    def say(self, text, style='log'):
        for l in str(text).split('\n'): self.log.append((re.sub(r'[^ -~]', '', re.sub(r"device '[^']+'", 'device', l)), style))

    def begin(self, name): s = next(s for s in self.steps if s.name == name); s.state, s.since = 'run', self.now(); self.bar.step(name); return s
    def end(self, s, state): s.state, s.took = state, self.now() - s.since

    def mark(self, done):
        """Remembers a complete setup, so that nothing starts from half of one."""
        if done:
            with open(DONE, 'w') as f: f.write('ok\n')
        elif os.path.exists(DONE): os.remove(DONE)

    def run(self):
        try:
            self.mark(False)
            for name, _ in PARTS:
                s = self.begin(name); skipped = getattr(self, 'do_' + name)(); self.end(s, 'skip' if skipped else 'ok')
            self.mark(True); self.bar.finish('done'); self.jackpot = True
            self.say(''); self.say('the setup is done. go to the menu and choose start.', 'text')
        except Stop as e: self.failed(*e.args)
        except Exception as e: self.failed('the setup stopped: %s' % (str(e) or type(e).__name__), 'nothing was started. run the setup again, it goes on where it can.')
        self.answers = {}; self.finished = True      # forgets the password

    def failed(self, what, advice):
        for s in self.steps:
            if s.state == 'run': self.end(s, 'fail')
        self.say(''); self.say(what, 'bad'); self.say(advice, 'text')

    def cancel(self):
        self.cancelled = True
        with self.lock:
            for p in self.children:
                try: p.kill()
                except OSError: pass

    # -- programs

    def popen(self, cmd, **kw):
        if self.cancelled: raise Stop('stopped.', '')
        p = subprocess.Popen(cmd, start_new_session=True, **kw)
        with self.lock: self.children.add(p)
        return p

    def sh(self, cmd, data=None, env=None, secs=900):
        p = self.popen(cmd, stdin=subprocess.PIPE if data is not None else subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        try: out = p.communicate(data, timeout=secs)[0].decode(errors='replace').replace('\r', '')
        except subprocess.TimeoutExpired: p.kill(); p.wait(); raise Stop('no answer from %s.' % os.path.basename(cmd[0]), 'is the phone still plugged in and unlocked?')
        finally:
            with self.lock: self.children.discard(p)
        if self.cancelled: raise Stop('stopped.', '')
        if out.strip(): self.say(out.rstrip())
        return p.returncode, out

    def root(self, cmd, secs=900): return self.sh(['adb', 'shell', 'su -c "%s"' % cmd], secs=secs)

    def spot(self, cmd, ok, secs=900):
        out = self.root('sh %s/arch-spot.sh %s' % (T, cmd), secs)[1]
        if ok not in out:
            m = re.findall(r'FAILED: (.*)|spot: (.*)', out)
            raise Stop('storage: %s' % ((m[-1][0] or m[-1][1]) if m else 'no answer'), 'nothing in android was changed. run the setup again.')
        return out

    # -- steps

    def do_phone(self):
        env = dict(os.environ, SP1N_SKIP_PHONE_CHECK='1' if self.skip else '0')
        code, out = self.sh([os.path.join(HERE, 'phone-check.sh')], env=env, secs=30)
        if code: raise Stop(out.strip().split('\n')[0] or 'the phone does not answer', 'the phone was not touched.')
        if 'uid=0' not in self.root('id', 30)[1]: raise Stop('no root.', 'turn root on and allow it for the shell, then run the setup again.')

    def do_download(self):
        r = release(); os.makedirs(FILES, exist_ok=True); os.chmod(DATA, 0o700)
        names = ['phone-files.tar.zst'] + ([] if self.answers.get('keep') else ['arch.img.zst'])
        total, before, fetched = sum(r['files'][n]['size'] for n in names), 0, False
        for n in names:
            want, path = r['files'][n], os.path.join(DATA, n)
            if not self.good(path, want, 'checking ' + n):
                fetched = True; self.fetch(r['url'] + n, path + '.part', want['size'], before, total)
                if not self.good(path + '.part', want, 'checking ' + n):
                    os.remove(path + '.part'); raise Stop('%s arrived damaged.' % n, 'it was deleted. run the setup again.')
                os.replace(path + '.part', path)
            before += want['size']; self.bar.move(before / total)
        code, out = self.sh(['tar', '--zstd', '-xf', os.path.join(DATA, names[0]), '-C', FILES])
        if code: raise Stop('could not unpack %s.' % names[0], out.strip()[-200:])
        return not fetched

    def good(self, path, want, status):
        try:
            if os.path.getsize(path) != want['size']: return False
        except OSError: return False
        h = hashlib.sha256(); self.bar.status = status
        with open(path, 'rb') as f:
            while b := f.read(1 << 22):
                if self.cancelled: raise Stop('stopped.', '')
                h.update(b)
        return h.hexdigest() == want['sha256']

    def fetch(self, url, part, size, before, total):
        local = os.environ.get('SP1N_FILES')       # a folder with the files already in it, for people who built them themselves
        if local: url = 'file://' + os.path.join(os.path.abspath(local), os.path.basename(url))
        self.say('getting ' + url, 'blue'); have = os.path.getsize(part) if os.path.exists(part) else 0
        if have >= size or local: have = 0
        try:
            q = urllib.request.Request(url, headers={'User-Agent': 'sp1n', **({'Range': 'bytes=%d-' % have} if have else {})})
            with urllib.request.urlopen(q, timeout=60) as a:
                if have and a.status != 206: have = 0
                with open(part, 'ab' if have else 'wb') as f:
                    while b := a.read(1 << 18):
                        if self.cancelled: raise Stop('stopped.', '')
                        f.write(b); have += len(b); mb = 1 << 20
                        self.bar.move((before + have) / total, 'downloading %d of %d mb' % ((before + have) / mb, total / mb))
        except urllib.error.HTTPError as e: raise Stop('the download answered %d.' % e.code, 'is there a release at %s?' % url)
        except OSError as e: raise Stop('the download stopped: %s' % (getattr(e, 'reason', None) or e), 'run the setup again, it goes on where it stopped.')

    def do_firmware(self):
        self.root('cd %s && rm -f firmware.sh arch-spot.sh arch-settings.sh spot' % T)      # leftovers of root's cannot be replaced by adb
        self.push('firmware.sh', 'arch-spot.sh', 'arch-settings.sh'); self.sh(['adb', 'push', '-q', os.path.join(FILES, 'spot'), T + '/spot'])
        out = self.root('chmod 755 %s/spot; sh %s/firmware.sh %s/sp1n-fw' % (T, T, T))[1]
        if 'gathered' not in out: raise Stop('could not read the firmware.', 'is root still on?')
        self.bar.move(.5, 'copying this phone\'s firmware')
        with tempfile.TemporaryDirectory() as d:
            self.sh(['adb', 'pull', '-q', T + '/sp1n-fw', d]); self.root('rm -rf %s/sp1n-fw' % T); d += '/sp1n-fw'; files = {}
            for n, to in WHERE.items():
                try:
                    with open(os.path.join(d, n), 'rb') as f: files[LIB + to + n] = f.read()
                except OSError: pass
            lost = [n for n in WHERE if not files.get(LIB + WHERE[n] + n)]
            if any(not n.startswith('cs35l43') for n in lost): raise Stop('firmware missing on the phone: ' + ', '.join(lost), 'without it there is no wi-fi or no graphics. is this a galaxy s23 ultra?')
            try:
                with open(os.path.join(d, 'speakers')) as f: cal = speakers(f.read())
            except OSError: cal = None
            if cal and not lost:
                with open(os.path.join(HERE, 'startup/overlays/amps.dtso.in')) as f: text = f.read()
                for k, v in cal.items(): text = text.replace('@%s@' % k, str(v))
                p = subprocess.run(['dtc', '-q', '-@', '-I', 'dts', '-O', 'dtb'], input=text.encode(), capture_output=True)
                if p.returncode: raise Stop('dtc failed.', p.stderr.decode()[-200:])
                files[LIB + 's/amps.dtbo'] = p.stdout
            else: self.say('speaker calibration or firmware missing: there will be no sound.', 'orange')
        mac, old = os.path.join(DATA, 'wifi-mac'), None
        if os.path.exists(mac):
            with open(mac) as f: old = f.read().strip()
        if not re.fullmatch(r'02(:[0-9a-f]{2}){5}', old or ''):
            old = '02:' + ':'.join('%02x' % random.SystemRandom().randrange(256) for _ in range(5))
            with open(mac, 'w') as f: f.write(old + '\n')
        files[LIB + 'wifi-mac'] = (old + '\n').encode(); path = os.path.join(FILES, 'firmware.cpio')
        with open(path + '.new', 'wb') as f: f.write(cpio(files))
        os.replace(path + '.new', path)

    def push(self, *names):
        code, out = self.sh(['adb', 'push', '-q', *[os.path.join(HERE, 'phone', n) for n in names], T + '/'])
        if code: raise Stop('could not copy to the phone.', out.strip()[-200:])

    def do_storage(self):
        out = self.spot('state', 'place='); state = re.search(r'place=(\w+)', out)[1]
        if self.answers.get('keep'):
            if state != 'finished': raise Stop('there is no finished arch on this phone to keep.', 'run the setup again without that option.')
            return True
        if state == 'finished': raise Stop('there is an arch on this phone already.', 'choose "keep the arch on the phone" to use it, or see the readme for removing it.')
        if state == 'unfinished': self.spot('clear', 'cleared'); out = self.spot('state', 'place=')
        free = re.findall(r'(\d+)\s+\d+%\s', out); size = self.answers['size']
        if free and int(free[-1]) >> 20 < size + 10: raise Stop('not enough room: %d gb free, %d gb wanted plus 10 for android.' % (int(free[-1]) >> 20, size), 'make room or choose a smaller size.')
        self.bar.status = 'reserving %d gb' % size; self.spot('make %d' % size, 'parts:')

    def do_arch(self):
        if self.answers.get('keep'): return True
        want = release()['files']['arch.img.zst']; raw, mb = want['raw_size'], 1 << 20
        self.spot('close', 'closed'); dev = re.search(r'device (/dev/block/[\w/-]+)', self.spot('open', 'device '))
        if not dev: raise Stop('storage: no device.', 'run the setup again.')
        with open(os.path.join(DATA, 'arch.img.zst'), 'rb') as f: z = self.popen(['zstd', '-dcq'], stdin=f, stdout=subprocess.PIPE)
        a = self.popen(['adb', 'shell', '-T', 'su -c "cat > %s && sync && echo written"' % dev[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        h, sent = hashlib.sha256(), 0
        try:
            while b := z.stdout.read(1 << 20):
                a.stdin.write(b); h.update(b); sent += len(b)
                self.bar.move(.75 * sent / raw, 'copying arch, %d of %d mb' % (sent / mb, raw / mb))
            self.bar.status = 'finishing the copy'; out = a.communicate(timeout=600)[0].decode(errors='replace')
        except (OSError, subprocess.TimeoutExpired): out = 'the connection broke'
        finally:
            for p in (z, a):
                if p.poll() is None: p.kill()
                p.wait()
                with self.lock: self.children.discard(p)
        if self.cancelled: raise Stop('stopped.', '')
        if 'written' not in out or sent != raw or h.hexdigest() != want['raw_sha256']:
            raise Stop('copying arch did not work: %s' % (out.strip()[-120:] or 'incomplete'), 'run the setup again. android is not affected.')
        self.bar.move(.76, 'comparing the copy'); self.spot('check %d %s' % (raw // mb, h.hexdigest()), 'identical')

    def do_settings(self):
        if self.answers.get('keep'): return True
        p = subprocess.run(['openssl', 'passwd', '-6', '-stdin'], input=self.answers['password'].encode() + b'\n', capture_output=True)
        if p.returncode or not p.stdout.startswith(b'$6$'): raise Stop('openssl could not prepare the password.', 'is openssl installed?')
        text = 'password=%s\ntimezone=%s\nsshkey=%s\n' % (p.stdout.decode().strip(), self.answers.get('timezone', ''), self.answers.get('sshkey', ''))
        s = T + '/sp1n-settings'; self.bar.status = 'finishing arch'
        self.sh(['adb', 'shell', '-T', 'rm -f %s; umask 077; cat > %s' % (s, s)], data=text.encode())
        try: self.spot('finish %s' % s, 'arch is in place')
        finally: self.root('rm -f ' + s)


class Demo(Runner):
    """The same steps with made-up numbers; starts no program."""

    def __init__(self, step, answers, sleep, now): super().__init__(step, answers, now=now); self.sleep = sleep

    def mark(self, done): pass

    def pretend(self, n, status, lines=()):
        for l in lines: self.say(l)
        for i in range(n):
            if self.cancelled: raise Stop('stopped.', '')
            self.sleep(.4); self.bar.move((i + 1) / n, status(i + 1) if callable(status) else status)

    def do_phone(self): self.pretend(3, 'looking at the phone', ['phone check: ok', 'uid=0(root)'])
    def do_download(self): self.pretend(40, lambda i: 'downloading %d of 1110 mb' % (i * 1110 / 40), ['getting phone-files.tar.zst', 'getting arch.img.zst'])
    def do_firmware(self): self.pretend(4, 'copying this phone\'s firmware', ['gathered'])
    def do_storage(self): return True if self.answers.get('keep') else self.pretend(4, 'reserving %d gb' % self.answers['size'], ['parts: 3'])
    def do_arch(self): return True if self.answers.get('keep') else self.pretend(50, lambda i: 'copying arch, %d of 5096 mb' % (i * 5096 / 50), ['device /dev/block/dm-60'])
    def do_settings(self): return True if self.answers.get('keep') else self.pretend(4, 'writing your settings', ['settings: written', 'arch is in place'])


def tools():
    """Programs that are missing on this computer."""
    return [t for t in ('adb', 'dtc', 'zstd', 'openssl', 'tar', 'md5sum') if not shutil.which(t)]


def ssh_key():
    for n in ('id_ed25519', 'id_ecdsa', 'id_rsa'):
        try:
            with open(os.path.expanduser('~/.ssh/%s.pub' % n)) as f: return ' '.join(f.read().split()[:2])
        except OSError: pass
    return ''


def timezone(): return os.path.realpath('/etc/localtime').partition('/zoneinfo/')[2]
