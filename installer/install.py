#!/usr/bin/env python3
# install.py: makes a playable gbwii folder from the player's own disc: extract, lift, compile, lay out
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import concurrent.futures
import hashlib
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import threading
import time
import tarfile
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
KIT = os.path.dirname(HERE)
RT = os.path.join(KIT, 'runtime')
LIFTER = os.path.join(KIT, 'lifter')
HOST_WIN = os.name == 'nt'

GAME_ID = 'RGQE70'
GAME_REV = 1
# The lifter inventory is made for this main.dol only.
MAIN_DOL_SHA256 = '7a59b905c8c261bd2ca54e3d086564a50bd00193cbcd3ed5b13a4a91238f0469'
# Peak memory of one gcc on the largest lifted chunk at -O2 was 0.73 GB (gcc 13), with a margin.
GCC_PEAK = 3 << 29

LOCK = threading.Lock()
LOG = None


def say(msg):
    with LOCK:
        print(msg, flush=True)
        if LOG:
            LOG.write(msg + '\n')
            LOG.flush()


def step(name):
    say('@step ' + name)


def fail(msg):
    say('@error ' + msg)
    sys.exit(1)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def run(cmd, cwd=None, env=None, stdin=None, quiet=False):
    p = subprocess.run(cmd, cwd=cwd, env=env, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = p.stdout.decode('utf-8', 'replace')
    if p.returncode or not quiet:
        for line in out.splitlines():
            say('  ' + line)
    if p.returncode:
        fail('command failed (exit %d): %s' % (p.returncode, ' '.join(cmd[:6])))
    return out


# ---------- disc image probe (ISO or WBFS) ----------

def disc_header(path):
    with open(path, 'rb') as f:
        h = f.read(0x20)
        if h[:4] == b'WBFS':
            hss, wss = h[8], h[9]
            if not (9 <= hss <= 16 and 15 <= wss <= 31):
                fail('the WBFS header is not valid')
            hd = 1 << hss
            n_wbfs = ((143432 * 2) << 15) >> wss
            info = (0x100 + n_wbfs * 2 + hd - 1) & ~(hd - 1)
            f.seek(12)
            table = f.read(hd - 12)
            slot = next((i for i, b in enumerate(table) if b), None)
            if slot is None:
                fail('the WBFS file holds no disc')
            f.seek(hd + slot * info)
            h = f.read(0x20)
    if len(h) < 0x20 or struct.unpack('>I', h[0x18:0x1c])[0] != 0x5D1C9EA3:
        fail('this file is not a Wii disc image (ISO or WBFS)')
    return h[:6].decode('ascii', 'replace'), h[7]


# ---------- pinned downloads ----------

def read_lock():
    tools = {}
    for line in open(os.path.join(HERE, 'tools.lock')):
        f = line.split()
        if f and not f[0].startswith('#'):
            tools[f[0]] = dict(version=f[1], url=f[2], sha256=f[3], size=int(f[4]))
    return tools


def fetch(name, cache):
    t = read_lock()[name]
    os.makedirs(cache, exist_ok=True)
    base = t['url'].rsplit('/', 1)[1]
    # The release zip carries the pinned files in packages/, so an install needs no internet.
    dst = os.path.join(KIT, 'packages', base)
    if not (os.path.exists(dst) and sha256(dst) == t['sha256']):
        dst = os.path.join(cache, base)
    if not (os.path.exists(dst) and sha256(dst) == t['sha256']):
        say('downloading %s %s (%d MB)' % (name, t['version'], t['size'] >> 20))
        tmp = dst + '.part'
        with urllib.request.urlopen(t['url'], timeout=60) as r, open(tmp, 'wb') as f:
            got = 0
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                f.write(b)
                got += len(b)
                say('@progress %d %d' % (got, t['size']))
        if sha256(tmp) != t['sha256']:
            fail('%s: the download does not match the pinned SHA-256' % name)
        os.replace(tmp, dst)
    out = os.path.join(cache, '%s-%s' % (name, t['version']))
    if not os.path.isdir(out):
        say('unpacking ' + os.path.basename(dst))
        if dst.endswith('.zip'):
            zipfile.ZipFile(dst).extractall(out + '.part')
        elif dst.endswith('.tar.gz'):
            with tarfile.open(dst) as z:
                z.extractall(out + '.part', filter='data')
        else:
            # 7-Zip self-extractor (w64devkit): -o names the folder, -y answers yes
            run([dst, '-o' + out + '.part', '-y'])
        os.replace(out + '.part', out)
    return out


# ---------- toolchain ----------

class Tools:
    def __init__(self, a):
        self.windows = a.target == 'windows'
        wrap = shlex.split(a.wrap) if a.wrap else []
        if a.toolchain:
            b = os.path.join(a.toolchain, 'bin')
            ext = '.exe' if HOST_WIN else ''
            cc, cxx, nm, rc = [os.path.join(b, x + ext) for x in ('gcc', 'g++', 'nm', 'windres')]
            self.env = dict(os.environ, PATH=b + os.pathsep + os.environ.get('PATH', ''))
        elif self.windows and not HOST_WIN:
            cc, cxx, nm, rc = 'x86_64-w64-mingw32-gcc', 'x86_64-w64-mingw32-g++', 'x86_64-w64-mingw32-nm', 'x86_64-w64-mingw32-windres'
            self.env = None
        else:
            cc, cxx, nm, rc = 'gcc', 'g++', 'nm', 'windres'
            self.env = None
        self.cc = wrap + [a.cc or cc]
        self.cxx = wrap + [a.cxx or cxx]
        self.nm = [a.nm or nm]
        self.windres = [rc]
        self.host_cc = wrap + [a.host_cc or ('gcc' if not HOST_WIN else cc)]
        self.exe = '.exe' if self.windows else ''


def mem_available():
    try:
        if HOST_WIN:
            import ctypes

            class MS(ctypes.Structure):
                _fields_ = [('len', ctypes.c_ulong), ('load', ctypes.c_ulong)] + \
                           [(n, ctypes.c_ulonglong) for n in ('tp', 'ap', 'tf', 'af', 'tv', 'av', 'ae')]
            m = MS()
            m.len = ctypes.sizeof(MS)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
            return m.ap
        for line in open('/proc/meminfo'):
            if line.startswith('MemAvailable:'):
                return int(line.split()[1]) * 1024
    except Exception:
        pass
    return 4 << 30


def default_jobs():
    cpus = os.cpu_count() or 1
    by_mem = max(1, (mem_available() - (1 << 30)) // GCC_PEAK)
    return int(max(1, min(cpus, by_mem, 8)))


# ---------- steps ----------

def step_disc(a, t, game, work):
    ex = os.path.join(game, 'extracted')
    dol = os.path.join(ex, 'sys', 'main.dol')
    if os.path.exists(dol) and sha256(dol) == MAIN_DOL_SHA256:
        say('disc: already extracted, main.dol checked')
        return ex
    step('disc')
    gid, rev = disc_header(a.disc)
    say('disc: %s revision %d' % (gid, rev))
    if gid != GAME_ID:
        fail('this disc is %s. The installer needs Ghostbusters: The Video Game for Wii, USA (%s)' % (gid, GAME_ID))
    if rev != GAME_REV:
        fail('this disc is %s revision %d. The installer needs revision %d' % (gid, rev, GAME_REV))
    part = ex + '.part'
    os.makedirs(part, exist_ok=True)
    if a.key_file or a.title_key:
        gbdisc = os.path.join(work, 'tools', 'gbdisc' + ('.exe' if HOST_WIN else ''))
        if not os.path.exists(gbdisc):
            os.makedirs(os.path.dirname(gbdisc), exist_ok=True)
            extra = ['-municode'] if HOST_WIN else []
            run(t.host_cc + ['-O2', '-o', gbdisc] + extra +
                [os.path.join(HERE, 'gbdisc.c'), os.path.join(HERE, 'wiicrypt.c')], env=t.env)
        key = ['--key-file', a.key_file] if a.key_file else ['--title-key', a.title_key]
        stream([gbdisc, 'extract', a.disc, part] + key)
    else:
        wit = a.wit or os.path.join(fetch('wit', a.cache), 'wit-v3.05a-r8638-cygwin64', 'bin', 'wit.exe')
        env = dict(os.environ, CYGWIN='nodosfilewarning')
        stream([wit, 'extract', '--psel', 'data', '-o', '-P', a.disc, part], env=env)
    got = sha256(os.path.join(part, 'sys', 'main.dol'))
    if got != MAIN_DOL_SHA256:
        fail('main.dol on this disc is not the one the installer knows (SHA-256 %s)' % got)
    os.replace(part, ex)
    say('disc: extracted, main.dol checked')
    return ex


def stream(cmd, env=None):
    # wit ends progress lines with CR, gbdisc writes "progress DONE TOTAL"
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    buf = b''
    while True:
        c = p.stdout.read(1)
        if c in (b'\r', b'\n', b''):
            line = buf.decode('utf-8', 'replace').strip()
            buf = b''
            if line.startswith('progress '):
                say('@progress ' + line[9:])
            elif line:
                say('  ' + line)
            if not c:
                break
        else:
            buf += c
    if p.wait():
        fail('disc extraction failed (exit %d)' % p.returncode)


def step_lift(a, ex, work):
    gen = os.path.join(work, 'gen')
    stamp = os.path.join(gen, 'stats.json')
    if os.path.exists(stamp):
        say('lift: already done')
        return gen
    step('lift')
    tmp = gen + '.part'
    run([sys.executable, '-B', os.path.join(LIFTER, 'ppc2c_v3.py'), '--dol', os.path.join(ex, 'sys', 'main.dol'),
         '--out', tmp])
    os.replace(tmp, gen)
    return gen


def step_orig(gen, work):
    # Runtime sources go to a private copy, so the ORIG blocks can take the player's lifted code.
    src = os.path.join(work, 'rt')
    if not os.path.exists(os.path.join(src, '.done')):
        step('runtime sources')
        for d in ('src', 'include', 'third_party'):
            shutil.copytree(os.path.join(RT, d), os.path.join(src, 'runtime', d), dirs_exist_ok=True)
        shutil.copytree(os.path.join(KIT, 'gx'), os.path.join(src, 'gx'), dirs_exist_ok=True)
        tool = os.path.join(RT, 'tools', 'extract_orig.py')
        sd = os.path.join(src, 'runtime', 'src')
        for f in sorted(os.listdir(sd)):
            p = os.path.join(sd, f)
            if f.endswith('.c') and '// BEGIN ORIG' in open(p, encoding='utf-8', errors='replace').read():
                run([sys.executable, '-B', tool, p, '--gen', gen], quiet=True)
        open(os.path.join(src, '.done'), 'w').close()
    return os.path.join(src, 'runtime')


def strip_orig(d):
    n = 0
    for f in sorted(os.listdir(d)):
        p = os.path.join(d, f)
        if not f.endswith('.c'):
            continue
        s = open(p, encoding='utf-8', newline='').read()
        t = re.sub(r'(^// BEGIN ORIG [0-9a-f ]+\n).*?(^// END ORIG\n)', r'\1\2', s, flags=re.S | re.M)
        if t != s:
            open(p, 'w', encoding='utf-8', newline='').write(t)
            n += 1
    print('strip-orig: %d files' % n)


class Builder:
    def __init__(self, a, t, gen, rt, work):
        self.a, self.t, self.gen, self.rt = a, t, gen, rt
        self.b = os.path.join(work, 'obj-' + ('win' if t.windows else 'native'))
        os.makedirs(self.b, exist_ok=True)
        L = os.path.join(LIFTER, 'runtime')
        inc = ['-I' + os.path.join(rt, 'include'), '-I' + L, '-I' + gen]
        base = ['-std=gnu11', '-ffp-contract=off', '-fno-strict-aliasing']
        if t.windows:
            self.cflags = base + ['-DPPC_MMIO_HOOK', '-D__USE_MINGW_ANSI_STDIO=1'] + inc
            self.imflags = ['-O2', '-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS', '-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS',
                            '-DIMGUI_DISABLE_WIN32_DEFAULT_IME_FUNCTIONS']
        else:
            # -fPIC -fno-ipa-icf keep each weak fn_ interposable, so the HLE definition wins
            self.cflags = base + ['-fPIC', '-DPPC_MMIO_HOOK'] + inc
            self.imflags = ['-O2', '-fPIC', '-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS', '-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS']
        self.im = os.path.join(rt, 'third_party', 'imgui')
        self.imflags.append('-I' + self.im)
        self.lcflags = [a.opt, '-fno-ipa-icf', '-DPPC_POLL', '-w'] + self.cflags
        self.done = 0
        self.total = 0

    def cc(self, cmd, out, stdin=None, cwd=None):
        tmp = out + '.tmp'
        t0 = time.time()
        p = subprocess.run(cmd + ['-o', tmp], stdin=stdin, cwd=cwd, env=self.t.env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        msg = p.stdout.decode('utf-8', 'replace').strip()
        if p.returncode:
            say(msg)
            raise RuntimeError('compile failed: ' + os.path.basename(out))
        os.replace(tmp, out)
        with LOCK:
            self.done += 1
            n = self.done
        say('cc %s %.0f s' % (os.path.basename(out), time.time() - t0))
        say('@progress %d %d' % (n, self.total))

    def jobs(self, tasks):
        with concurrent.futures.ThreadPoolExecutor(self.a.jobs) as ex:
            fs = [ex.submit(f) for f in tasks]
            for f in concurrent.futures.as_completed(fs):
                try:
                    f.result()
                except RuntimeError as e:
                    for g in fs:
                        g.cancel()
                    fail(str(e))

    def build(self):
        step('compile')
        t, b = self.t, self.b
        src = os.path.join(self.rt, 'src')
        rtc = sorted(f for f in os.listdir(src) if f.endswith('.c'))
        rtx = sorted(f for f in os.listdir(src) if f.endswith('.cpp'))
        imc = sorted(f for f in os.listdir(self.im) if f.startswith('imgui') and f.endswith('.cpp'))
        imc = [os.path.join(self.im, f) for f in imc] + [os.path.join(self.im, 'backends', 'imgui_impl_opengl3.cpp')]
        chunks = sorted(f for f in os.listdir(self.gen) if re.match(r'lifted_\d+\.c$', f))
        # The largest chunks start first, so the last one does not run alone at the end.
        chunks_big = sorted(chunks, key=lambda f: -os.path.getsize(os.path.join(self.gen, f)))
        self.total = len(rtc) + len(rtx) + len(imc) + len(chunks) + 1

        sdl = os.path.join(self.rt, 'third_party', 'SDL3')
        rtobj, tasks = [], []
        for f in rtc:
            n = f[:-2]
            extra = []
            if t.windows and n == 'gfx_soft':
                extra = ['-include', os.path.join(src, 'win_compat.h')]
            if t.windows and n == 'input_sdl':
                extra = ['-DGBWII_SDL3', '-I' + os.path.join(sdl, 'include')]
            o = os.path.join(b, 'rt_%s.o' % n)
            rtobj.append(o)
            cmd = t.cc + ['-O2', '-g', '-Wall', '-Wno-unused-function'] + self.cflags + extra + ['-c', os.path.join(src, f)]
            tasks.append(self.once(cmd, o))
        imobj = []
        for c in imc:
            o = os.path.join(b, 'im_%s.o' % os.path.basename(c)[:-4])
            imobj.append(o)
            tasks.append(self.once(t.cxx + ['-std=c++11', '-w'] + self.imflags + ['-c', c], o))
        for f in rtx:
            o = os.path.join(b, 'rt_%s.o' % f[:-4])
            rtobj.append(o)
            cmd = t.cxx + ['-std=c++11', '-g', '-Wall'] + self.imflags + \
                ['-I' + os.path.join(self.rt, 'include'), '-I' + os.path.join(LIFTER, 'runtime'), '-c', os.path.join(src, f)]
            tasks.append(self.once(cmd, o))
        self.jobs(tasks)

        hle = set()
        if t.windows:
            # PE has no interposition: the lifted copy of each runtime fn_ becomes static and unused.
            out = subprocess.run(t.nm + ['--defined-only', '-g'] + rtobj, stdout=subprocess.PIPE, env=t.env).stdout.decode()
            for line in out.splitlines():
                f = line.split()
                if len(f) == 3 and f[1] == 'T' and re.match(r'fn_[0-9a-f]+$', f[2]):
                    hle.add(f[2])
            say('%d HLE functions in the runtime' % len(hle))
        tasks = [self.chunk_task(f, hle) for f in chunks_big]
        lookup = os.path.join(b, 'lookup.o')
        tasks.append(self.once(t.cc + ['-O1', '-w'] + self.cflags + ['-c', os.path.join(self.gen, 'lookup.c')], lookup))
        self.jobs(tasks)

        step('link')
        lo = [os.path.join(b, f[:-2] + '.o') for f in chunks]
        exe = os.path.join(b, 'gbwii' + t.exe)
        if t.windows:
            cmd = t.cxx + ['-static', '-static-libstdc++', '-static-libgcc', '-o', exe] + lo + [lookup] + rtobj + imobj + \
                [os.path.join(self.a.sdl, 'lib', 'libSDL3.dll.a'), '-lm', '-lopengl32', '-lgdi32', '-luser32', '-lwinmm',
                 '-lole32', '-pthread', '-Wl,--stack,536870912', '-Wl,-Map,' + os.path.join(b, 'gbwii.map')]
        else:
            cmd = t.cc + ['-o', exe] + lo + [lookup] + rtobj + imobj + ['-lstdc++', '-lm', '-lpthread', '-ldl']
        run(cmd, env=t.env)
        say('linked ' + exe)
        return exe

    def once(self, cmd, o, stdin_path=None, cwd=None):
        def go():
            if os.path.exists(o):
                with LOCK:
                    self.done += 1
                return
            if stdin_path:
                with open(stdin_path, 'rb') as fh:
                    self.cc(cmd, o, stdin=fh, cwd=cwd)
            else:
                self.cc(cmd, o)
        return go

    def chunk_task(self, f, hle):
        o = os.path.join(self.b, f[:-2] + '.o')
        c = os.path.join(self.gen, f)
        if not self.t.windows:
            return self.once(self.t.cc + self.lcflags + ['-c', c], o)
        # Renamed copy, compiled from stdin as build_win.sh does: "ppc_ctx.h" is not found next to it.
        ren = os.path.join(self.b, 'src', f)

        def prep_and_go():
            if not os.path.exists(o):
                os.makedirs(os.path.dirname(ren), exist_ok=True)
                s = open(c, encoding='utf-8', newline='').read()
                s = re.sub(r'^PPC_WEAK void (fn_[0-9a-f]+)\(',
                           lambda m: ('static void lifted_%s(' if m.group(1) in hle else 'void %s(') % m.group(1), s, flags=re.M)
                s = re.sub(r'^PPC_WEAK ', '', s, flags=re.M)
                open(ren, 'w', encoding='utf-8', newline='').write(s)
            self.once(self.t.cc + self.lcflags + ['-x', 'c', '-c', '-'], o, stdin_path=ren, cwd=self.b)()
        return prep_and_go


def step_launcher(t, work):
    exe = os.path.join(work, 'gblaunch.exe')
    if not os.path.exists(exe):
        L = os.path.join(KIT, 'launcher')
        res = os.path.join(work, 'gblaunch_res.o')
        # windres on Windows splits its preprocessor paths at spaces, so it runs in L with a relative name.
        run(t.windres + ['-O', 'coff', '-o', res, 'gblaunch.rc'], cwd=L, env=t.env)
        run(t.cc + ['-O2', '-municode', '-mwindows', '-static', '-s', '-o', exe] +
            [os.path.join(L, f) for f in ('gblaunch.c', 'lskin.c', 'discid.c', 'lcore.c')] +
            [res, '-lcomdlg32', '-lshell32', '-lcomctl32', '-luxtheme', '-ldwmapi', '-lgdiplus'], env=t.env)
    return exe


def step_layout(a, t, game, exe, launcher):
    step('layout')
    # gblaunch expects the game in game\ under its own folder, with extracted\ next to it.
    g = os.path.join(game, 'game') if launcher else game
    os.makedirs(g, exist_ok=True)
    shutil.copy2(exe, os.path.join(g, 'gbwii' + t.exe))
    # The player's own key bindings stay on a reinstall.
    if not os.path.exists(os.path.join(g, 'input_bindings.txt')):
        shutil.copy2(os.path.join(RT, 'input_bindings.txt'), g)
    for s in ('km', 'xbox', 'ps', 'common'):
        shutil.copytree(os.path.join(RT, 'assets', 'prompts', s, '160'), os.path.join(g, 'assets', 'prompts', s, '160'),
                        dirs_exist_ok=True)
    lic = os.path.join(game, 'licenses')
    os.makedirs(lic, exist_ok=True)
    tp = os.path.join(RT, 'third_party')
    for d in ('imgui', 'SDL3', 'smaa', 'stb'):
        p = os.path.join(tp, d, 'LICENSE.txt')
        if os.path.exists(p):
            shutil.copy2(p, os.path.join(lic, d + '.txt'))
    if t.windows:
        shutil.copy2(os.path.join(a.sdl, 'bin', 'SDL3.dll'), g)
        if launcher:
            shutil.copy2(launcher, game)
        if a.toolchain:
            p = os.path.join(a.toolchain, 'COPYING.MinGW-w64-runtime.txt')
            if os.path.exists(p):
                shutil.copy2(p, lic)
    say('installed: ' + game)


def install(a):
    global LOG
    dest = os.path.abspath(a.dest)
    game = os.path.join(dest, 'gbwii')
    work = os.path.join(dest, 'build')
    os.makedirs(work, exist_ok=True)
    os.makedirs(game, exist_ok=True)
    LOG = open(os.path.join(work, 'install.log'), 'a', encoding='utf-8')
    a.cache = a.cache or os.path.join(dest, 'downloads')
    if HOST_WIN and not a.toolchain and a.target == 'windows':
        a.toolchain = os.path.join(fetch('w64devkit', a.cache), 'w64devkit')
    # SDL3.dll and its import library come from the official package. The headers are in the kit.
    a.sdl = None
    if a.target == 'windows':
        v = read_lock()['sdl3']['version']
        a.sdl = os.path.join(fetch('sdl3', a.cache), 'SDL3-' + v, 'x86_64-w64-mingw32')
    a.jobs = a.jobs or default_jobs()
    t = Tools(a)
    say('installer: kit %s, target %s, %d compile jobs' % (KIT, a.target, a.jobs))
    t0 = time.time()
    ex = step_disc(a, t, game, work)
    gen = step_lift(a, ex, work)
    rt = step_orig(gen, work)
    exe = Builder(a, t, gen, rt, work).build()
    launcher = step_launcher(t, work) if t.windows else None
    step_layout(a, t, game, exe, launcher)
    say('@done %.0f s' % (time.time() - t0))


def main():
    ap = argparse.ArgumentParser(description='gbwii installer pipeline')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('install')
    p.add_argument('--disc', required=True, help='ISO or WBFS image of RGQE70')
    p.add_argument('--dest', required=True, help='install folder (gets gbwii/, build/, downloads/)')
    k = p.add_mutually_exclusive_group()
    k.add_argument('--key-file', help='Wii common key: BootMii keys.bin, 16 bytes, or 32 hex digits')
    k.add_argument('--title-key', help='the partition key as 32 hex digits')
    k.add_argument('--wit', help='wit executable to extract with (else the pinned wit is downloaded)')
    p.add_argument('--target', choices=('native', 'windows'), default='windows' if HOST_WIN else 'native')
    p.add_argument('--toolchain', help='w64devkit folder (Windows); else gcc from PATH')
    p.add_argument('--cc')
    p.add_argument('--cxx')
    p.add_argument('--nm')
    p.add_argument('--host-cc', help='compiler for gbdisc, which runs on this machine')
    p.add_argument('--wrap', help='prefix for each compiler command, for example "nice -n 19"')
    p.add_argument('--jobs', type=int, default=0)
    p.add_argument('--opt', default='-O2', help='optimisation of the lifted code')
    p.add_argument('--cache', help='download cache (default DEST/downloads)')
    f = sub.add_parser('fetch')
    f.add_argument('name')
    f.add_argument('--cache', required=True)
    s = sub.add_parser('strip-orig')
    s.add_argument('dir')
    a = ap.parse_args()
    if a.cmd == 'install':
        install(a)
    elif a.cmd == 'fetch':
        print(fetch(a.name, a.cache))
    else:
        strip_orig(a.dir)


if __name__ == '__main__':
    main()
