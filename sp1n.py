#!/usr/bin/env python3
"""Terminal menu that starts mainline linux with arch on a galaxy s23 ultra.

  sp1n.py                        the real thing
  sp1n.py --demo [SCENARIO]      everything simulated, no phone needed
  sp1n.py --shot 100x30 PAGE     print one page as plain text (always simulated)
"""
import argparse, curses, glob, json, locale, os, re, select, signal, sys, tempfile, termios, textwrap, threading, time, tty
from dataclasses import dataclass, field
import installer

NAME = 'sp1n'               # title, welcome line and config file all follow from this
VERSION = '0.4'
LINUX = 'linux 7.4'
RUN, HELPER, SHELL = (os.path.join(installer.HERE, n) for n in ('sp1n-run.sh', 'phone-run.py', 'phone-shell.py'))
CONFIG = os.path.expanduser('~/.config/%s.json' % NAME)
MODEL, KERNEL = 'SM-S918', '5.15.197-android13-8-34343818-abS918USQU8GZIF'     # what the loader was made for; also in phone-check.sh
BASE_ARGS = 'qkx_s23.pet_seconds=100'     # the default in sp1n-run.sh; setting QKX_ARGS replaces it
MIN_W, MIN_H, MAX_W, MAX_H = 80, 24, 120, 40
SCENARIOS = ('ok', 'nostorage', 'failearly', 'noroot', 'nophone', 'linux', 'nokernel', 'nousb', 'noarch', 'nopen', 'otherbuild', 'otherphone', 'new')
PARTS = {'wi-fi': 'wifi', 'desktop': 'desktop', 'sound': 'sound', 's pen': 'pen'}     # step: its service on the phone, qkx-NAME
PAGES = ('main', 'options', 'confirm', 'run', 'done', 'quit', 'setup', 'install', 'installed')
# how far a start is: (a line of the start script, fraction); then what each step reaches when it ends
MILESTONES = (('phone check:', .02), ('one ui gone', .06), ('FB-DONE', .12), ('framebuffer 0x', .14), ('payload base', .2), ('image_size=', .24), ('returned:', .32))
REACHED = {'android side': .36, 'kernel': .5, 'usb': .56, 'storage': .66, 'arch': .76}
BAR = 40

ART_BIG = r'''
           .:;:;::.
 `     .+%@@&&#&&#@@&*,    .
     ;$@@%+ii+iiiii+o#@&:     `.``
    '@@oiii* * * * *;i%@@*   ,%#&%.
   *@@*i+j a c k p o t++@@+  .$&$+,
`  @@&iii**++++**++++++i$@#   `:;`
   @@@@@@@@@@@@@@@@@@@@#$%%    ,:
   @oooo%oooo%o$%o%%%o$%**%    ,,
   @; @@@@@| @@@@@| @@@@@i%  ` ,: '
   @i $  %@| $  %@| $  %@;%    ,:
   @+   i@*|   i@*|   i@*i$    ,,
   @;  :@% |  :@% |  :@% i%    :,
   @;  *@; |  *@; |  *@; i$$$$%*:
   @i      |      |      ;%,,::,.
   @$$%oooo%$$%%%o%$%%%oo*$
   @@@@@@@@@@@@@@@@@@@@@%%$
   @@@@ o @@ o @@@@@ $ #%%%
   @@@@@..`.,o0o.`....@#$$%   o
   @@@@@``o$o0o%o$o0..@#%%%  ,
   @@@@@@@@@@@@@@@@@@@@#%%$      .
 .@@@@@@@@@@@@@@@@@@@@@@@@@@,   $o
 o@@@@@@@@@@@@@@@@@@@@@@@@@@o
`##@&###@##@@########@#@@##@#` o0$o
'''.strip('\n').split('\n')

ART_SMALL = r'''
     `:*o$$$$o+:`   .
`  ;$#%o*+i+i**%#$;
 `%@%* jackpot *+%@o` .%&o,
 ;@$ii+i****+*++i+&@; .o&+,
  @@@@@@@@@@@@@@@#%%    +
  o%ooo%o%%$o%%$%%**    +
  + @@@@|@@@@|@@@@ +  ' i  `
  ;   %@|  %@|  %@ ;    +
  i  :@+| :@+| :@+ i    +
  ;  %@ | %@ | %@  i%%$%+
  i     |    |     i,::::
  %%o%oooo%oooo%o%**
  @@@@@@@@@@@@@@@&%%
  @@@@`.,.o,```.@&%$
  @@@@.`o$0o$o``@&$%   o
  @@@@@@@@@@@@@@@#%%     .
:@@@@@@@@@@@@@@@@@@@@:
$@@####&&###@#@@@####% o$o
***+**+****++*+**++**+0$oo
'''.strip('\n').split('\n')

# "jackpot!" as pixels, one string per row; '/' separates the letters
WIN = '''
..#/..../..../#.../..../..../.#../#
.../..../..../#.../..../..../.#../#
.##/.##./.###/#..#/###./.##./####/#
..#/...#/#.../#.#./#..#/#..#/.#../#
..#/.###/#.../##../#..#/#..#/.#../#
..#/#..#/#.../#.#./#..#/#..#/.#../.
..#/.###/.###/#..#/###./.##./..##/#
..#/..../..../..../#.../..../..../.
##./..../..../..../#.../..../..../.
'''.split()


def big_text():
    return [''.join('██' if c == '#' else '  ' for c in row.replace('/', '.')) for row in WIN]


def plain(text):
    """Removes terminal escape codes but keeps whitespace and normal characters."""
    return re.sub(r'\x1b\][^\x07\x1b]*(\x07|\x1b\\)|\x1b\[[0-?]*[ -/]*[@-~]|\x1b.', '', text)


def clean(text):
    """Log text made safe for the screen: no escape codes, no control characters, no serial numbers."""
    text = plain(text)
    text = ''.join(c if ' ' <= c <= '~' else '' if ord(c) < 32 or ord(c) == 127 else '?' for c in text.expandtabs(4))
    text = re.sub(r"(device ')[^']+(')", r'\1hidden\2', text)
    return re.sub(r'(?i)(serial(?:no|number)?\s*[=:]\s*)\S+', r'\1hidden', text)


# ---------------------------------------------------------------- options

class Options:
    LABELS = {'storage': 'start storage', 'shell': 'open the shell when done', 'verbose': 'verbose', 'skip': 'skip the phone check (dangerous)'}
    SESSION = ('skip',)                     # never saved: has to be chosen again each time

    def __init__(self, path=None):          # no path: nothing is read or saved (demo)
        self.path, self.values = path, {'storage': True, 'shell': False, 'verbose': False, 'skip': False}
        try:
            with open(path) as f: saved = json.load(f)
            self.values.update({k: v for k, v in saved.items() if k in self.values and k not in self.SESSION and isinstance(v, bool)})
        except (OSError, ValueError, TypeError, AttributeError): pass

    def toggle(self, key):
        """Flips an option; returns an error text if it could not be saved."""
        self.values[key] = not self.values[key]
        if not self.path or key in self.SESSION: return ''
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            with open(self.path + '.new', 'w') as f: json.dump({k: v for k, v in self.values.items() if k not in self.SESSION}, f, indent=1)
            os.replace(self.path + '.new', self.path)
        except OSError as e: return 'not saved: ' + (e.strerror or 'error').lower()
        return ''

    def kernel_args(self):
        return BASE_ARGS + ('' if self.values['storage'] else ' qkx.nostorage')


# ---------------------------------------------------------------- backends

@dataclass
class Status:
    kind: str                   # phone, linux or none
    lines: list
    can_start: bool = False
    why: str = 'no phone found'  # shown when start is chosen but not possible
    root: bool = False
    risk: bool = False           # not the phone or build this was made for, and the check is skipped


NO_PHONE = Status('none', ['no phone found.', 'plug it in and unlock it.'])
ON_LINUX = Status('linux', ['galaxy s23 ultra connected,', 'running %s.' % LINUX], why='linux is already running')


def phone_status(model, android, root, kernel, skip=False):
    ultra, build = model.upper().startswith(MODEL), kernel == KERNEL
    lines = ['%s (android %s) connected.' % ('galaxy s23 ultra' if ultra else model.lower() or 'unknown phone', android or '?')]
    wrong = ([] if ultra else ['this is not a galaxy s23 ultra']) + ([] if build else ['this android build is not supported'])
    if wrong and not skip: return Status('phone', lines + [w + '.' for w in wrong], why=wrong[0])
    if wrong: lines += [w + ': check skipped.' for w in wrong]
    if not root: return Status('phone', lines + ['root: off, root the phone first.'], why='the phone is not rooted', risk=bool(wrong))
    return Status('phone', lines + ['root: on'], True, '', root, bool(wrong))


class RealBackend:
    """The only class that starts programs or looks at the phone."""
    demo = skip = False
    ready = staticmethod(installer.ready)
    def installer(self, answers): return installer.Runner(Step, answers, self.skip)

    def __init__(self):
        import subprocess               # here, so that the demo has no way to reach it
        self.sp, self.child, self.proc = subprocess, None, None

    now = staticmethod(time.monotonic)
    sleep = staticmethod(time.sleep)

    def _run(self, cmd, secs):
        """(exit code, stdout, stderr). Own session: ctrl+c in the menu must not reach it."""
        try:
            p = self.sp.Popen(cmd, stdin=self.sp.DEVNULL, stdout=self.sp.PIPE, stderr=self.sp.PIPE, start_new_session=True)
        except OSError as e: return 127, '', '%s: %s' % (os.path.basename(cmd[0]), e.strerror)
        self.child = p
        try: out, err = p.communicate(timeout=secs)
        except self.sp.TimeoutExpired:
            p.kill()
            try: out, err = p.communicate(timeout=2)
            except self.sp.TimeoutExpired: out, err = b'', b''
            return 124, out.decode(errors='replace'), 'no answer after %d seconds' % secs
        finally: self.child = None
        return p.returncode, out.decode(errors='replace'), err.decode(errors='replace')

    @staticmethod
    def _running(*scripts):
        """Name of the first of these scripts that is running, also when started from another terminal."""
        for d in glob.glob('/proc/[0-9]*/cmdline'):
            try:
                with open(d, 'rb') as f: argv = f.read().decode(errors='replace').split('\0')
            except OSError: continue
            if not re.match(r'(ba|da)?sh$|python', os.path.basename(argv[0])): argv = argv[:1]
            for a in argv[:2]:
                if os.path.basename(a) in scripts: return os.path.basename(a)
        return ''

    def linux_usb(self):
        for d in glob.glob('/sys/bus/usb/devices/*/idVendor'):
            try:
                with open(d) as v, open(d.replace('idVendor', 'idProduct')) as p:
                    if (v.read().strip(), p.read().strip()) == ('0525', 'a4a7'): return True
            except OSError: pass        # unplugged while looking
        return False

    def android(self):
        return self._run(['adb', 'get-state'], 5)[1].strip() == 'device'

    def status(self):
        if self._running(os.path.basename(RUN)):
            return Status('none', ['a start is already running.', 'leave the phone plugged in.'], why='a start is already running')
        if self.linux_usb(): return ON_LINUX
        code, out, err = self._run(['adb', 'get-state'], 5)
        if code == 127: return Status('none', ['adb is not installed.'], why='adb is not installed')
        if out.strip() != 'device':
            if 'unauthorized' in err: return Status('none', ['phone found, but not allowed in.', 'unlock it and allow usb debugging.'], why='allow usb debugging first')
            if 'more than one' in err: return Status('none', ['more than one phone found.', 'leave only the s23 ultra connected.'], why='more than one phone found')
            return NO_PHONE
        props = self._run(['adb', 'shell', 'getprop ro.product.model; getprop ro.build.version.release; uname -r'], 5)[1].split('\n') + ['', '', '']
        return phone_status(clean(props[0]).strip(), clean(props[1]).strip(), self._rooted(), clean(props[2]).strip(), self.skip)

    def _rooted(self):
        return 'uid=0' in self._run(['adb', 'shell', 'su', '-c', 'id'], 5)[1]

    def start(self, args):
        # A file and not a pipe: if this menu goes away, the script must not die of a closed pipe halfway.
        self.out, self.pos = tempfile.TemporaryFile(), 0
        self.proc = self.sp.Popen(['bash', RUN, 'go'], stdin=self.sp.DEVNULL, stdout=self.out, stderr=self.sp.STDOUT,
                                  env=dict(os.environ, QKX_ARGS=args, SP1N_SKIP_PHONE_CHECK='1' if self.skip else '0'), start_new_session=True)

    def read(self):
        data = os.pread(self.out.fileno(), 1 << 20, self.pos)   # pread leaves the script's write position alone
        self.pos += len(data)
        return data.decode(errors='replace')

    def exit_code(self): return self.proc.poll() if self.proc else 0
    def port(self): return os.path.exists('/dev/ttyACM0')

    def helper(self, cmd, secs=10):
        """One fixed command in the phone's shell. Only the runner thread calls this, one at a time."""
        other = self._running('phone-shell.py', 'qkx-sh.py', 'usb-watch.py')
        if other: return 1, 'the serial port is in use by ' + other
        code, out, err = self._run([sys.executable, HELPER, cmd, str(secs)], secs + 5)
        return code, out if code == 0 else out + err

    def shell(self, arch=False):
        other = self._running('phone-shell.py', 'qkx-sh.py', 'usb-watch.py')
        if other: print('the serial port is in use by', other); return
        if not arch: self.sp.call([sys.executable, SHELL]); return
        ports = sorted(glob.glob('/dev/ttyACM*'))
        if not ports: print('no serial port: is the phone in linux, with the cable plugged in?'); return
        try: f = os.open(ports[0], os.O_RDWR | os.O_NOCTTY)
        except OSError as e: print('no serial port: %s' % e.strerror); return
        tty.setraw(f); termios.tcflush(f, termios.TCIFLUSH)
        print('connected to %s (arch), leave with ctrl + ]' % ports[0]); old = termios.tcgetattr(0); tty.setraw(0)
        why = 'closed'
        try:
            os.write(f, b'\r')
            end = time.monotonic() + 1.5
            while time.monotonic() < end and why == 'closed':
                if select.select([f], [], [], .1)[0]:
                    d = os.read(f, 4096)
                    if not d: why = 'the phone went away'; break
                    os.write(1, d)
            if why == 'closed':
                os.write(f, b'arch\r')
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
        finally:
            termios.tcsetattr(0, termios.TCSADRAIN, old); os.close(f); print('\r\n' + why)

    def close(self):
        child = self.child              # a status check or helper, never the start script
        if child:
            try: child.kill()
            except OSError: pass


class DemoBackend:
    """Pretends to be the phone. Knows no way to start a program or open a device."""
    demo, skip = True, False
    SCRIPT = [(1, 'storage awake: on active 0 0 0'), (1, "one ui gone after 1 tries: ''"), (1, 'softdog closed after 1 tries'),
              (2, 'conn=66 crtc=174 mode=1080x2316x120xcmdHS'), (0, 'setcrtc A ok'), (0, 'autorefresh set rc=0 errno=0'), (0, 'setcrtc B ok')]
    GOOD = [(1, 'READY pid=13344 crtc=174 fb=283'), (0, 'brightness 200 of 612'), (0, 'FB-DONE'), (1, 'framebuffer 0x00000000e9e00000'),
            (6, 'payload base 0x8c0c00000'), (1, 'image_size=0xb10000 ksize=0xaa3808 rsize=0x3d08a9 rd=0xb10000 dt=0xee1000'),
            (3, '01:37:12 jumping'), (8, 'error: no devices/emulators found'), (0, 'adb: no devices/emulators found'), (0, '01:37:20 end of run script')]
    BAD = [(1, 'fbsetup2: setcrtc B failed, errno=13'), (1, 'FB-DONE'), (0, 'display setup failed; not jumping')]
    DMESG = ['[    0.000000] Linux version 7.4.0 (aubree@laptop) (clang version 23.0.0) #17 SMP PREEMPT',
             '[    0.000000] Machine model: Samsung Galaxy S23 Ultra', '[    0.412207] qkx: up 0s pet 1 ret=0',
             '[    1.870113] simple-framebuffer e9e00000.framebuffer: fb0: simplefb registered!', '[    2.604518] init: hello from the initramfs',
             '[    4.018846] dwc3 a600000.usb: gadget g_serial bound', '[    5.532190] usb: WORKS both ways']
    STORAGE = ['[    7.551204] storage: starting', '[    8.310377] ufshcd-qcom 1d84000.ufshc: link startup done']

    def __init__(self, scenario='ok', speed=2.0, virtual=False, halt_at=None):
        self.scenario, self.speed, self.virtual, self.halt_at = scenario, speed, virtual, halt_at
        self.t = 0.0; self.jump = self.t0 = None; self.lines = []
        self.rooted = scenario != 'noroot'; self.fresh = scenario == 'new'

    def ready(self): return not self.fresh
    def installer(self, answers): self.fresh = False; return installer.Demo(Step, answers, self.sleep, self.now)

    def now(self): return self.t if self.virtual else time.monotonic() * self.speed

    def sleep(self, secs):
        if not self.virtual: return time.sleep(secs / self.speed)
        self.t += secs
        if self.halt_at is not None and self.t >= self.halt_at: raise Halt

    def status(self):
        if self.scenario == 'linux' or self.linux_usb(): return ON_LINUX
        if self.scenario == 'nophone': return NO_PHONE
        return phone_status('SM-S911U' if self.scenario == 'otherphone' else 'SM-S918U', '17', self.rooted and self.jump is None,
                            'some other build' if self.scenario == 'otherbuild' else KERNEL, self.skip)

    def start(self, args):
        self.t0, self.jump, self.lines, at = self.now(), None, [], 0
        for wait, line in self.SCRIPT + (self.BAD if self.scenario == 'failearly' else self.GOOD):
            at += wait; self.lines.append((at, line))
        self.end = at

    def read(self):
        due = [l for l in self.lines if self.now() - self.t0 >= l[0]]
        self.lines = self.lines[len(due):]
        if any('jumping' in l for _, l in due): self.jump = self.now()
        return ''.join(l + '\n' for _, l in due)

    def exit_code(self):
        if self.t0 is None: return 0
        return (1 if self.scenario == 'failearly' else 0) if self.now() - self.t0 >= self.end else None

    def _since_jump(self): return self.now() - self.jump if self.jump is not None else -1
    def linux_usb(self): return self.scenario != 'nokernel' and self._since_jump() > 5
    def port(self): return self._since_jump() > 6
    def android(self): return self.scenario == 'nokernel'

    def helper(self, cmd, secs=10):
        self.sleep(.5)
        if self.scenario == 'nousb' or self._since_jump() < 8: return 1, "no answer: b''"
        done = self._since_jump() > 18
        if cmd == 'echo ok': return 0, 'ok\n'
        if cmd == 'ls /run':
            marks = 'usb-ok\n'
            if done: marks += 'storage-bad\n' if self.scenario == 'nostorage' else 'storage-ok\n' + ('' if self.scenario == 'noarch' else 'arch-ok\n')
            return 0, marks
        if 'is-active' in cmd:
            t = self._since_jump()
            return 0, '\n'.join('%s=%s' % (u, 'activating' if t < 24 + 5 * i else 'failed' if (u, self.scenario) == ('pen', 'nopen') else 'active')
                                for i, u in enumerate(PARTS.values()))
        end = ['[   16.902551] storage: script ended, status 0x0, sda41 %s' % ('not found' if self.scenario == 'nostorage' else 'FOUND')]
        arch = ['[   17.100000] arch: mounted, 3 parts, 65536 MB'] if self.scenario not in ('nostorage', 'noarch') else []
        return 0, '\n'.join(self.DMESG + (self.STORAGE + end + arch if done else []))

    def shell(self, arch=False):
        print('demo: the arch shell on the phone would open here.' if arch else 'demo: the shell on the phone would open here.')
    def close(self): pass


class Halt(BaseException):
    """Ends a simulated run early, to print the page of a run in progress."""


def demo_guard():
    """Second lock on the demo: python itself refuses to start programs or open the phone from here on."""
    banned = ('subprocess.Popen', 'os.system', 'os.exec', 'os.posix_spawn', 'os.fork', 'os.forkpty', 'pty.spawn', 'socket.connect')

    def hook(event, args):
        if event in banned or event == 'open' and str(args[0]).startswith(('/dev/tty', '/dev/bus', '/sys/bus/usb')):
            raise RuntimeError('demo mode tried to use %s' % event)
    sys.addaudithook(hook)


# ---------------------------------------------------------------- a start

@dataclass
class Step:
    name: str
    state: str = 'wait'         # wait, run, ok, fail or skip
    since: float = 0
    took: float = 0


@dataclass
class Runner:
    """Runs the start script, then checks what came up. Lives in its own thread; the screen only reads it."""
    backend: object
    args: str
    storage: bool
    steps: list = field(default_factory=lambda: [Step(n) for n in ('android side', 'kernel', 'usb', 'storage', 'arch', *PARTS)])
    log: list = field(default_factory=list)     # (text, style)
    finished: bool = False
    jackpot: bool = False
    started: bool = False                       # the script was launched
    jumped: bool = False
    rest: str = ''                              # an unfinished line of output
    kind = 'start'

    def __post_init__(self): self.bar = installer.Bar((('start', 0.0),)); self.bar.status = 'preparing the phone'
    def cancel(self): pass                      # the start script must never be stopped halfway
    def reach(self, fraction): self.bar.fraction = max(self.bar.fraction, fraction)

    def say(self, text, style='log'): self.log.append((clean(text), style))
    def step(self, name): return next(s for s in self.steps if s.name == name)
    def begin(self, name): s = self.step(name); s.state, s.since = 'run', self.backend.now(); self.bar.status = {'android side': 'preparing the phone', 'kernel': 'waiting for linux'}.get(name, name); return s

    def end(self, s, state):
        s.state, s.took = state, self.backend.now() - s.since
        if state == 'ok': self.reach(REACHED.get(s.name) or .76 + .06 * sum(self.step(n).state == 'ok' for n in PARTS))
    def usb_works(self): return self.step('usb').state == 'ok'
    def arch_works(self): return self.step('arch').state == 'ok'
    def script_running(self): return self.started and self.backend.exit_code() is None

    def pump(self, last=False):
        """Moves new script output into the log."""
        *lines, self.rest = (self.rest + self.backend.read()).split('\n')
        if last and self.rest: lines.append(self.rest); self.rest = ''
        for l in lines:
            self.say(l)
            for text, fraction in MILESTONES:
                if text in l: self.reach(fraction)
            if re.match(r'\d\d:\d\d:\d\d jumping', l): self.jumped = True

    def wait(self, secs, test, every=1):
        end = self.backend.now() + secs
        while True:
            self.pump()
            r = test()
            if r is not None: return r
            if self.backend.now() >= end: return None
            self.backend.sleep(every)

    def run(self):
        try: self.go()
        except Halt: return
        except Exception as e:          # a bug or a full disk must not leave the page waiting for ever
            for s in self.steps:
                if s.state == 'run': self.end(s, 'fail')
            self.verdict('the checks stopped: %s' % e, 'the start script goes on by itself if it was running: watch the phone.')
        self.finished = True

    def go(self):
        st = self.backend.status()      # the menu's answer may be two seconds old
        if not st.can_start:
            s = self.begin('android side'); self.end(s, 'fail')
            return self.verdict('nothing was started: %s.' % st.why, 'the phone was not touched.')
        self.say('kernel arguments: ' + self.args, 'blue')
        s = self.begin('android side')
        self.backend.start(self.args); self.started = True
        while not self.jumped:
            code = self.backend.exit_code()     # before reading, so that no last words are lost
            if code is not None: self.backend.sleep(.5)     # its tee may still be writing
            self.pump(last=code is not None)
            if code is not None and not self.jumped:
                self.end(s, 'fail'); return self.not_started(code)
            self.backend.sleep(.2)
        self.end(s, 'ok')

        s = self.begin('kernel')
        if not self.wait(100, lambda: self.backend.linux_usb() or None):
            self.end(s, 'fail')
            return self.so_close('kernel', 'linux did not show up on usb. wait two minutes; if android does not come back, hold power and volume down.')
        self.end(s, 'ok')

        s, answer = self.begin('usb'), ['the serial port did not appear']

        def shell_answers():
            if not self.backend.port(): return None
            code, out = self.backend.helper('echo ok'); answer[0] = out.strip()
            return True if code == 0 and 'ok' in out.split() else None
        if not self.wait(40, shell_answers):
            self.end(s, 'fail'); self.say(answer[0])
            return self.so_close('usb', 'linux is running but its shell does not answer. replug the cable, or hold power and volume down to restart.')
        self.end(s, 'ok'); self.kernel_log()

        s = self.step('storage')
        if self.storage:
            self.begin('storage')

            def storage_mark():
                out = plain(self.backend.helper('ls /run')[1]).split()
                return 'ok' if 'storage-ok' in out else 'fail' if 'storage-bad' in out else None
            self.end(s, self.wait(60, storage_mark, 2) or 'fail'); self.kernel_log()
        else: s.state = 'skip'

        if s.state == 'fail':
            for n in ('arch', *PARTS): self.step(n).state = 'skip'
            return self.so_close('storage', 'linux and its shell work: open the shell and read /run/storage.log.')

        a = self.step('arch')
        if not self.storage:
            for n in ('arch', *PARTS): self.step(n).state = 'skip'
        else:
            self.begin('arch')

            def arch_mark():
                out = plain(self.backend.helper('ls /run')[1]).split()
                return 'ok' if 'arch-ok' in out else None
            if self.wait(40, arch_mark, 1):    # arch now really boots, with systemd
                self.end(a, 'ok'); self.kernel_log()
            else:
                self.end(a, 'fail')
                for n in PARTS: self.step(n).state = 'skip'
                return self.so_close('arch', 'linux, usb and storage work: open the shell and read dmesg | grep arch.')

        if self.storage:
            bad = self.parts()
            if bad: return self.so_close(' or '.join(bad), 'the rest works: open the shell and read dmesg | tail -n 60.')
        self.settle(); self.jackpot = True; self.bar.finish('done')
        self.log.append(('', 'log')); self.log.extend((row, 'big') for row in big_text())

    def parts(self):
        """Follows the services that arch starts by itself; returns the names of those that did not work."""
        for n in PARTS: self.begin(n)

        def look():
            out = plain(self.backend.helper('for u in %s; do echo $u=$(/usr/bin/systemctl is-active qkx-$u); done' % ' '.join(PARTS.values()))[1]).split()
            for n, unit in PARTS.items():
                s = self.step(n)
                if s.state == 'run' and unit + '=active' in out: self.end(s, 'ok')
                elif s.state == 'run' and unit + '=failed' in out: self.end(s, 'fail')
            return True if all(self.step(n).state != 'run' for n in PARTS) else None
        self.wait(150, look, 2)
        for n in PARTS:
            if self.step(n).state == 'run': self.end(self.step(n), 'fail')
        self.kernel_log()
        return [n for n in PARTS if self.step(n).state == 'fail']

    def kernel_log(self):
        code, out = self.backend.helper('dmesg | tail -n 60')
        seen = {t for t, _ in self.log}
        new = [l for l in out.split('\n') if l.strip() and clean(l) not in seen]
        if new: self.say('the phone\'s kernel log:' if code == 0 else 'no kernel log:', 'blue')
        for l in new: self.say(l)

    def settle(self):
        """The script talks for a while after the jump; the verdict has to come after its last line."""
        self.wait(40, lambda: self.backend.exit_code() is not None or None, .5)
        self.backend.sleep(.5); self.pump(last=True)

    def not_started(self, code):
        # The script closes one ui early on, so "nothing was started" is not always "nothing changed".
        closed = any('one ui gone' in t for t, _ in self.log)
        self.verdict('nothing was started: the script stopped before the jump (code %s).' % code,
                     'one ui was already closed: restart the phone and try again.' if closed else
                     'if the phone\'s screen is frozen, restart it and try again.')

    def so_close(self, what, advice):
        self.settle()
        if self.backend.android(): advice = 'the phone went back to android: root it, try again and read the log.'
        self.verdict('so close: no ' + what, advice)

    def verdict(self, title, advice):
        self.say(''); self.say(title, 'bad'); self.say(advice, 'text')


# ---------------------------------------------------------------- drawing

class Canvas:
    """A page as characters with styles; goes to curses or, for --shot, to plain text."""

    def __init__(self, w, h):
        self.w, self.h = w, h
        self.ch = [[' '] * w for _ in range(h)]; self.st = [['text'] * w for _ in range(h)]

    def put(self, x, y, text, style='text'):
        if 0 <= y < self.h:
            for i, c in enumerate(text):
                if 0 <= x + i < self.w: self.ch[y][x + i], self.st[y][x + i] = c, style

    def rule(self, x, y, n, style='text'): self.put(x, y, '─' * n, style)
    def text(self): return '\n'.join(''.join(r).rstrip() for r in self.ch)


class App:
    def __init__(self, backend, options):
        self.backend, self.options = backend, options
        self.status = Status('none', ['looking for a phone...'], why='still looking for a phone')
        self.page, self.focus, self.hint = 'main', 1, ''
        self.runner = None
        self.answers = {'size': 64, 'ssh': False, 'keep': False, 'password': '', 'again': ''}
        self.top = None                 # first log row on screen; None follows the end
        self.shell_at = None            # when the shell opens by itself
        self.stop = self.interrupted = False
        self.poll_lock, self.wake = threading.Lock(), threading.Event()

    # -- state

    def running(self): return bool(self.runner and not self.runner.finished)

    def poll(self):
        """Status thread. Holds the lock while asking, so that a start never overlaps a question."""
        while not self.stop:
            if not self.running():
                with self.poll_lock:
                    if not self.running():
                        try: self.status = self.backend.status()
                        except Exception as e: self.status = Status('none', ['the status check failed:', clean(str(e)).lower()], why='the status check failed')
            self.wake.wait(2); self.wake.clear()

    def buttons(self):
        """(label, action, enabled) for the bottom row of this page."""
        if self.page == 'main':
            middle = (('shell', self.shell, True) if self.status.kind == 'linux' else ('start', self.ask_start, self.status.can_start) if self.backend.ready()
                      else ('setup', self.ask_setup, self.status.can_start))
            return [('options', lambda: self.goto('options'), True), middle, ('quit', self.quit, True)]
        if self.page == 'options': return [('setup', self.ask_setup, self.status.can_start), ('back', self.home, True)]
        if self.page == 'setup': return [('back', self.home, True), ('go', self.go_setup, not self.setup_wrong())]
        if self.page == 'confirm': return [('back', self.home, True), ('go', self.go, True)]
        if self.page == 'quit': return [('stay', lambda: self.goto('run'), True), ('quit', self.quit, True)]
        if self.running(): return [('quit', self.ask_quit, True)]
        return ([('shell', self.shell, self.runner.usb_works())] if self.runner.kind == 'start' else []) + [('menu', self.home, True)]

    def fields(self):
        """What can be set on this page, above the buttons."""
        if self.page == 'options': return list(Options.LABELS)
        if self.page == 'setup': return ['keep'] + ([] if self.answers['keep'] else ['size', 'password', 'again'] + (['ssh'] if self.key_text else []))
        return []

    def items(self): return self.fields() + self.buttons()

    def goto(self, page, focus=0): self.page, self.focus, self.hint = page, focus, ''
    def home(self): self.goto('main', 1); self.shell_at = None; self.wake.set()
    def quit(self):
        if self.running(): self.runner.cancel()
        self.stop = True

    def ask_quit(self): self.goto('quit')

    def ask_start(self):
        if self.status.can_start: self.goto('confirm')
        else: self.hint = self.status.why

    # -- first-time setup

    key_text = ''

    def ask_setup(self):
        if not self.status.can_start: self.hint = self.status.why; return
        lost = [] if self.backend.demo else installer.tools()
        if lost: self.hint = 'install these first: ' + ', '.join(lost); return
        self.key_text = 'ssh-ed25519 demo' if self.backend.demo else installer.ssh_key()
        self.answers.update(password='', again=''); self.goto('setup', 1)

    def setup_wrong(self):
        a = self.answers
        if a['keep']: return ''
        if len(a['password']) < 4: return 'the password needs 4 characters or more'
        return '' if a['password'] == a['again'] else 'the two passwords differ'

    def go_setup(self):
        wrong = self.setup_wrong()
        if wrong: self.hint = wrong; return
        a = dict(self.answers, timezone=installer.timezone(), sshkey=self.key_text if self.answers['ssh'] else '')
        self.answers.update(password='', again=''); self.launch(self.backend.installer(a))

    def setup_key(self, item, k):
        """Keys on a field of the setup page; False: the key means something else."""
        a = self.answers
        if item in ('password', 'again'):
            if k in (curses.KEY_BACKSPACE, 127, 8): a[item] = a[item][:-1]
            elif k == 21: a[item] = ''
            elif k in (10, 13, curses.KEY_ENTER): self.focus += 1
            elif 32 <= k < 127: a[item] += chr(k)
            elif 128 <= k < 256: self.hint = 'only plain letters, digits and signs, please'
            else: return False
        elif k in (10, 13, curses.KEY_ENTER, ord(' ')):
            if item == 'size': a['size'] = installer.SIZES[(installer.SIZES.index(a['size']) + 1) % len(installer.SIZES)]
            else: a[item] = not a[item]
        else: return False
        return True

    def make_runner(self): return Runner(self.backend, self.options.kernel_args(), self.options.values['storage'])

    def go(self): self.launch(self.make_runner())

    def launch(self, runner):
        self.runner, self.top = runner, None
        self.goto('run')

        def work():
            with self.poll_lock: pass       # let a running status check finish; no new one starts now
            self.runner.run(); self.run_ended()
        threading.Thread(target=work, daemon=True).start()

    def run_ended(self):
        ok = self.runner.usb_works()
        if ok and self.options.values['shell']: self.shell_at = time.monotonic() + 4      # time to enjoy the jackpot
        if self.page == 'quit': self.page = 'run'       # there is nothing left to ask about
        self.focus = 0 if ok else len(self.buttons()) - 1

    def shell(self):
        self.shell_at = None
        if self.page == 'run' and not self.runner.usb_works(): self.hint = 'the shell did not come up'; return
        arch = bool(self.runner and self.runner.arch_works())
        self.leave_curses(arch)

    def leave_curses(self, arch=False):
        if not getattr(self, 'scr', None): return
        curses.def_prog_mode(); curses.endwin()
        try:
            print('\033[H\033[2J', end='', flush=True); self.backend.shell(arch)
            print('\npress enter to go back to the menu ', end='', flush=True); sys.stdin.readline()
        finally:
            curses.reset_prog_mode(); curses.flushinp(); self.scr.clear(); self.interrupted = False
        self.home()

    # -- keys

    def key(self, k):
        self.hint, self.shell_at = '', None         # any key cancels the automatic shell
        items = self.items(); self.focus = min(self.focus, len(items) - 1)
        if self.page == 'setup' and isinstance(items[self.focus], str) and self.setup_key(items[self.focus], k): return
        if k in (ord('q'), 27): self.back()
        elif k in (10, 13, curses.KEY_ENTER, ord(' ')):
            item = items[self.focus]
            if isinstance(item, str):
                self.hint = self.options.toggle(item)
                if item == 'skip': self.backend.skip = self.options.values['skip']; self.status = Status('none', ['looking again...'], why='still looking for a phone'); self.wake.set()
            else: item[1]()
        elif self.page == 'run' and k in (curses.KEY_UP, curses.KEY_DOWN, curses.KEY_PPAGE, curses.KEY_NPAGE, curses.KEY_HOME, curses.KEY_END):
            self.scroll(k)
        elif k in (9, curses.KEY_RIGHT, curses.KEY_DOWN): self.focus = (self.focus + 1) % len(items)
        elif k in (curses.KEY_BTAB, curses.KEY_LEFT, curses.KEY_UP): self.focus = (self.focus - 1) % len(items)

    def back(self):
        if self.page == 'main': self.quit()
        elif self.page == 'quit': self.goto('run')
        elif self.running(): self.ask_quit()
        else: self.home()

    def scroll(self, k):
        rows, view = self.log_size
        last = max(0, rows - view); top = last if self.top is None else self.top
        top = {curses.KEY_UP: top - 1, curses.KEY_DOWN: top + 1, curses.KEY_PPAGE: top - view + 1,
               curses.KEY_NPAGE: top + view - 1, curses.KEY_HOME: 0, curses.KEY_END: last}[k]
        self.top = None if top >= last else max(0, top)

    def ctrl_c(self):
        """Quits, but a start asks first; a second ctrl+c there means it."""
        if self.running() and self.page != 'quit': self.ask_quit()
        else: self.quit()

    # -- pages

    def draw(self, w, h):
        c = Canvas(w, h)
        if w < MIN_W or h < MIN_H:
            lines = ['this window is a bit too small.', 'make it at least %d x %d (now %d x %d).' % (MIN_W, MIN_H, w, h)]
            if self.running(): lines.append('the %s goes on meanwhile.' % self.runner.kind)
            for i, l in enumerate(lines): c.put(max(0, (w - len(l)) // 2), max(0, (h - len(lines)) // 2) + i, l)
            return c
        W, H = min(w, MAX_W), min(h, MAX_H)
        self.c, self.W, self.H, self.x, self.y = c, W, H, (w - W) // 2, (h - H) // 2
        title = '[%s - version %s]' % (NAME, VERSION)
        for y in range(1, H - 1): self.put(0, y, '│'); self.put(W - 1, y, '│')
        self.put(0, 0, '┌' + '─' * (W - 2) + '┐'); self.put(0, H - 1, '└' + '─' * (W - 2) + '┘')
        self.put(W - len(title) - 2, 0, title)
        c.rule(self.x + 1, self.y + H - 3, W - 2)
        getattr(self, 'draw_' + self.page)()
        self.draw_buttons()
        return c

    def put(self, x, y, text, style='text'): self.c.put(self.x + x, self.y + y, text, style)

    def draw_buttons(self):
        bs, items = self.buttons(), self.items()
        self.focus = min(self.focus, len(items) - 1)
        x = self.W - 2 - 12 * len(bs) + 1
        for b in bs:
            on = not isinstance(items[self.focus], str) and items[self.focus][0] == b[0]
            style = ('inv' if b[2] else 'invdim') if on else 'text' if b[2] else 'dim'
            self.put(x, self.H - 2, '[ %s ]' % (' ' * ((7 - len(b[0])) // 2) + b[0]).ljust(7), style); x += 12
        hint = self.hint
        if not hint and self.shell_at: hint = 'opening the shell in %d (any key: no)' % max(1, round(self.shell_at - time.monotonic() + .5))
        if hint: self.put(2, self.H - 2, hint, 'orange')
        elif self.backend.demo: self.put(2, self.H - 2, 'demo: no phone is touched', 'dim')

    def blocks(self, width, blocks):
        """Stacks (text, style), 'rule' names and None gaps from the top; spare rows go into the gaps."""
        rows = []
        for b in blocks:
            if b is None or b[0] == '─': rows.append(b)
            else: rows += [(l, b[1]) for l in textwrap.wrap(b[0], width)]
        spare, gaps = self.H - 4 - sum(r is not None for r in rows), rows.count(None)
        y, n = 1, 0
        for r in rows:
            if r is None: y += min(2, max(0, spare // gaps + (n < spare % gaps))); n += 1; continue
            if r[0] == '─': self.c.rule(self.x + 1, self.y + y, width + 2, r[1])
            else: self.put(2, y, r[0], r[1])
            y += 1
        return y

    def draw_main(self):
        art = ART_BIG if self.W >= 98 and self.H - 4 >= len(ART_BIG) else ART_SMALL
        aw = max(map(len, art)); left = self.W - 2 - aw - 4
        new = [] if self.backend.ready() or self.status.kind == 'linux' else [('first time here? choose setup.', 'text')]
        self.blocks(left, [('welcome to %s!' % NAME, 'text'), ('─', 'text'), None] + [(l, 'orange') for l in self.status.lines] + new +
                    [None, ('made by: aubree (aubree.wtf)', 'text'), ('─', 'blue'), ('thanks to: the linux kernel, arch linux, kernelsu', 'text'),
                     ('─', 'blue'), None, ('note: closes one ui.', 'text'), ('root is lost: turn it on again by hand later.', 'text')])
        for i, row in enumerate(art): self.put(self.W - 2 - aw, 1 + (self.H - 4 - len(art)) // 2 + i, row, 'blue')

    def draw_options(self):
        y = self.blocks(self.W - 4, [('options', 'text'), ('─', 'text')]) + 1
        notes = {'storage': 'off: linux starts without the phone\'s disk (adds qkx.nostorage).',
                 'shell': 'on: opens the shell (arch if it is mounted) when done.',
                 'verbose': 'on: shows everything the setup and the start print, not just the bar.',
                 'skip': 'on: starts on other models and builds too. huge risk. not saved.'}
        for i, (key, label) in enumerate(Options.LABELS.items()):
            self.put(3, y, ' [%s] %s ' % ('x' if self.options.values[key] else ' ', label), 'inv' if self.focus == i else 'text')
            self.put(8, y + 1, notes[key], 'dim'); y += 3
        self.c.rule(self.x + 1, self.y + y, self.W - 2, 'blue')
        self.put(2, y + 1, 'kernel arguments:'); self.put(20, y + 1, self.options.kernel_args(), 'orange')
        self.put(2, y + 3, 'demo: changes are not saved' if self.backend.demo else 'saved in ~/.config/%s.json' % NAME, 'dim')

    def draw_setup(self):
        y = self.blocks(self.W - 4, [('first-time setup', 'text'), ('─', 'text'), None, ('downloads about 1.1 gb, copies the firmware this phone already has, and puts arch into one file on it. android and your data stay.', 'text')]) + 1
        a, items = self.answers, self.items(); now = items[self.focus] if self.focus < len(items) else None
        rows = {'keep': '[%s] keep the arch that is already on the phone' % ('x' if a['keep'] else ' '), 'size': 'room for arch: %d gb' % a['size'],
                'password': 'password for arch:  ' + '*' * min(len(a['password']), 30), 'again': 'and once more:      ' + '*' * min(len(a['again']), 30),
                'ssh': '[%s] let this computer in over ssh' % ('x' if a['ssh'] else ' ')}
        for n in self.fields(): self.put(3, y, ' %s ' % rows[n], 'inv' if now == n else 'text'); y += 1
        self.c.rule(self.x + 1, self.y + y + 1, self.W - 2, 'blue')
        more = [('the user is called phone. the password is for the lock screen and sudo.', 'text')] if not a['keep'] else []
        if self.status.risk: more.insert(0, ('huge risk: this was not made for this phone or build. nothing else checks that.', 'bad'))
        for i, (l, style) in enumerate(more + [('space: change   up/down: move   the phone stays in android meanwhile.', 'dim')]): self.put(2, y + 2 + i, l, style)

    def draw_confirm(self):
        o = self.options.values
        blocks = [('start %s?' % LINUX, 'text'), ('─', 'text'), None] + [(l, 'orange') for l in self.status.lines] + [None]
        blocks += [('this closes one ui and starts %s on the phone.' % LINUX, 'text'), ('─', 'blue'),
            ('storage: ' + ('will be started' if o['storage'] else 'left out'), 'text'),
            ('shell: ' + ('opens when done' if o['shell'] else 'only if you ask for it'), 'text'), None,
            ('it takes about two minutes. keep the phone plugged in and leave it alone.', 'text')]
        if self.status.risk:
            blocks[3:3] = [('huge risk: this was not made for this phone or build. it can crash, lose data or damage the phone, and nothing else will catch a mismatch.', 'bad'), None]
        self.blocks(self.W - 4, blocks)

    def draw_quit(self):
        script = self.runner.script_running()
        if self.runner.kind == 'setup':
            blocks = [('quit during the setup?', 'text'), ('─', 'text'), None, ('quitting stops it here. android stays as it is.', 'orange'), None,
                ('run the setup again later: downloads go on where they stopped, an unfinished arch is made again.', 'text')]
        elif script:
            blocks = [('quit during a start?', 'text'), ('─', 'text'), None,
                ('the start script is still working on the phone.', 'orange'), None,
                ('quitting does not stop it: it goes on by itself until it ends, because stopping it halfway could leave the phone stuck.', 'text'), ('─', 'blue'),
                ('leave the phone plugged in for another minute. its end will not show here.', 'text')]
        else:
            blocks = [('quit during a start?', 'text'), ('─', 'text'), None,
                ('the start script is done; only the checks are still running.', 'orange'), None,
                ('quitting stops the checks. the phone stays as it is.', 'text'), ('─', 'blue'),
                ('open %s again to see what is connected.' % NAME, 'text')]
        self.blocks(self.W - 4, blocks)

    def draw_run(self):
        r = self.runner
        if r.kind == 'setup': head = 'setting up...' if self.running() else 'the setup is done' if r.jackpot else 'the setup stopped'
        else: head = 'starting %s...' % LINUX if self.running() else '%s is running' % LINUX if r.jackpot else 'the start is over'
        self.put(2, 1, head); self.c.rule(self.x + 1, self.y + 2, self.W - 2)
        looks = {'wait': ('waiting', 'dim'), 'run': ('working', 'orange'), 'ok': ('done', 'good'), 'fail': ('failed', 'bad'), 'skip': ('skipped', 'dim')}
        for i, s in enumerate(r.steps):
            word, style = looks[s.state]
            secs = '' if s.state in ('wait', 'skip') else '%3d s' % (self.backend.now() - s.since if s.state == 'run' else s.took)
            if s.name == 'android side' and s.state == 'run' and self.backend.now() - s.since > 240: secs += '   longer than usual: is the phone still plugged in?'
            self.put(2, 3 + i, s.name.ljust(14) + word.ljust(10) + secs, style)
        self.draw_bar(3 + len(r.steps), r.bar)
        steps_end, log_y = 4 + len(r.steps), 5 + len(r.steps)
        self.c.rule(self.x + 1, self.y + steps_end, self.W - 2, 'blue')
        width, view, rows = self.W - 4, self.H - 3 - log_y, []
        full = self.options.values['verbose'] or not self.running() and not r.jackpot       # after a failure everything is shown
        for text, style in r.log[-3000:]:
            if not full and style in ('log', 'blue'): continue
            if style == 'big': rows.append((text.center(width), style)); continue
            if style in ('text', 'bad'): rows += [(t, style) for t in textwrap.wrap(text, width)]    # our own sentences
            else: rows += [(text[i:i + width], style) for i in range(0, max(1, len(text)), width)]
        self.log_size = len(rows), view
        last = max(0, len(rows) - view); top = last if self.top is None else min(self.top, last)
        for i, (text, style) in enumerate(rows[top:top + view]): self.put(2, log_y + i, text, 'orange' if style == 'big' else style)
        if top < last: self.put(self.W - 24, steps_end, ' %d more below ' % (last - top), 'dim')
        elif top: self.put(self.W - 24, steps_end, ' up/down: scroll ', 'dim')

    def draw_bar(self, y, bar):
        """The bar of Quadrux's installer (MIT, see NOTICES.md)."""
        f = min(max(bar.fraction, 0), 1); filled = round(f * BAR)
        for i in range(BAR): self.put(2 + i, y, '█' if i < filled else '░', 'bar%d' % i if i < filled else 'rest')
        self.put(2 + BAR, y, ' %3d%%' % (f * 100), 'dim'); self.put(9 + BAR, y, bar.status[:self.W - 11 - BAR], 'dim')

    draw_done = draw_run


# ---------------------------------------------------------------- terminal

ASCII = str.maketrans('─│┌┐└┘█░', '-|++++#.')


def bar_colour(i, top=(0x6c, 0x1d, 0xb4), bottom=(0xff, 0x4f, 0x68)):
    """Cell i of the bar in the 256 colour cube."""
    r, g, b = (min(range(6), key=lambda n: abs((0, 95, 135, 175, 215, 255)[n] - (t + (e - t) * i / BAR))) for t, e in zip(top, bottom))
    return 16 + 36 * r + 6 * g + b


def make_styles():
    styles = {**{'bar%d' % i: 0 for i in range(BAR)}, 'rest': 0, 'text': curses.A_BOLD, 'log': 0, 'dim': 0, 'blue': curses.A_BOLD, 'orange': curses.A_BOLD, 'good': curses.A_BOLD,
              'bad': curses.A_BOLD, 'inv': curses.A_REVERSE, 'invdim': curses.A_REVERSE | curses.A_DIM}
    if not curses.has_colors(): return styles, 0
    curses.start_color(); rich = curses.COLORS >= 256
    white, blue, orange, red, grey = (231, 27, 208, 196, 245) if rich else (curses.COLOR_WHITE, curses.COLOR_BLUE, curses.COLOR_YELLOW, curses.COLOR_RED, curses.COLOR_WHITE)
    colours = {'text': white, 'log': 252 if rich else white, 'dim': grey, 'blue': blue, 'orange': orange, 'good': white, 'bad': red, 'inv': white, 'invdim': grey,
               'rest': 240 if rich else white, **{'bar%d' % i: bar_colour(i) if rich else curses.COLOR_MAGENTA for i in range(BAR)}}
    for i, (name, fg) in enumerate(colours.items(), 1):
        curses.init_pair(i, fg, 16 if rich else curses.COLOR_BLACK)
        styles[name] = styles[name] & ~curses.A_DIM | curses.color_pair(i)
    if not rich: styles['orange'] &= ~curses.A_BOLD         # plain yellow is the closest to orange here
    return styles, styles['log']


def paint(scr, canvas, styles, plain):
    scr.erase()
    for y in range(canvas.h):
        chars, st, x = canvas.ch[y], canvas.st[y], 0
        while x < canvas.w:
            n = x
            while n < canvas.w and st[n] == st[x]: n += 1
            run = ''.join(chars[x:n])
            try: scr.addstr(y, x, run.translate(ASCII) if plain else run, styles[st[x]])
            except curses.error: pass       # the bottom right corner, or a resize in between
            x = n
    scr.refresh()


def loop(scr, app):
    app.scr = scr
    try: curses.curs_set(0)
    except curses.error: pass
    styles, background = make_styles(); scr.bkgd(' ', background)
    plain = 'utf' not in locale.getpreferredencoding(False).lower()
    scr.keypad(True); scr.timeout(100)
    threading.Thread(target=app.poll, daemon=True).start()
    while not app.stop:
        h, w = scr.getmaxyx(); paint(scr, app.draw(w, h), styles, plain)
        k = scr.getch()
        if app.interrupted: app.interrupted = False; app.ctrl_c()
        elif k == curses.KEY_RESIZE: curses.update_lines_cols(); app.top = None; scr.clear()
        elif k != -1 and (w >= MIN_W and h >= MIN_H): app.key(k)
        elif k in (ord('q'), 27) and not app.running(): app.quit()      # too small to show anything else
        elif app.shell_at and time.monotonic() >= app.shell_at: app.shell()


def shot(size, page, scenario):
    """One page as plain text. Always the demo backend, on a clock that needs no waiting."""
    w, h = map(int, size.lower().split('x'))
    app = App(DemoBackend(scenario, virtual=True, halt_at=19 if page in ('run', 'quit') else None), Options())
    app.status = app.backend.status()
    if page in ('install', 'installed'):
        app.backend.halt_at = 19 if page == 'install' else None
        app.runner = app.backend.installer(dict(app.answers, password='demo'))
        try: app.runner.run()
        except Halt: pass
        app.goto('run'); print(app.draw(w, h).text()); return
    if page == 'setup': app.ask_setup()
    if page in ('run', 'done', 'quit'):
        app.runner = app.make_runner(); app.runner.run()
        if page == 'done': app.page = 'run'; app.run_ended()
    if page not in ('done', 'setup'): app.goto(page, 1 if page == 'main' else 0)
    print(app.draw(w, h).text())


def main():
    p = argparse.ArgumentParser(prog=NAME, description='starts mainline linux with arch')
    p.add_argument('--demo', nargs='?', const='ok', choices=SCENARIOS, help='simulate everything; no phone is touched')
    p.add_argument('--shot', nargs=2, metavar=('WIDTHxHEIGHT', 'PAGE'), help='print a page as text: ' + ', '.join(PAGES))
    a = p.parse_args()
    if a.demo or a.shot: demo_guard()
    if a.shot:
        if not re.fullmatch(r'\d+[xX]\d+', a.shot[0]) or a.shot[1] not in PAGES: p.error('say: --shot 100x30 ' + '|'.join(PAGES))
        return shot(*a.shot, a.demo or 'ok')
    if not (sys.stdin.isatty() and sys.stdout.isatty()): p.error('this needs a terminal')
    locale.setlocale(locale.LC_ALL, '')
    backend = DemoBackend(a.demo) if a.demo else RealBackend()
    app = App(backend, Options(None if a.demo else CONFIG))

    def interrupt(*_): app.interrupted = True       # handled between two frames, so that a start can ask first
    def leave(*_): raise SystemExit(1)              # curses.wrapper puts the terminal back
    signal.signal(signal.SIGINT, interrupt)
    for s in (signal.SIGTERM, signal.SIGHUP): signal.signal(s, leave)
    curses.set_escdelay(25)
    try: curses.wrapper(loop, app)
    finally:
        app.stop = True; backend.close()
        if app.runner and app.runner.script_running():
            print('the start script goes on by itself: leave the phone plugged in.' + ('' if a.demo else '\nits log is the newest run-*.log in ' + os.path.join(installer.DATA, 'run')))


if __name__ == '__main__': main()
