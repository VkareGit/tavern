# SPDX-License-Identifier: GPL-3.0-or-later
"""Measurements inside the private filesystem created by run."""
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import statistics
import subprocess as sp
import sys
import time

INPUT = Path('/inputs')
TAVERN = '/app/tavern'
# The earlier launcher this one was measured against: the name of its
# executable under dist/bin and of its XDG data and cache directories
# (EARLIER_NAME, passed in by run; there is no default).
EARLIER_NAME = os.environ.get('EARLIER_NAME', '')
OLD = f'/inputs/dist/bin/{EARLIER_NAME}'
GAME = Path('/trial/game')
STORE = Path('/trial/store')
OLD_GAME = Path('/trial/data') / EARLIER_NAME / 'game'
FILES = [Path('Bin/Hearthstone_Data/Managed') / name for name in (
    'AppsFlyer.dll', 'Assembly-CSharp-firstpass.dll', 'Blizzard.Commerce.Bindings.dll')]
TV_ARGS = ['--game-dir', GAME, '--store', STORE]
MARKERS = {'battlenet': b'[Startup] Startup stage ConnectingToBattlenet',
           'login': b'[Login] Failed to get token to respond to login challenge'}


def clone(name, dest):
    src = INPUT / name
    if dest.exists() or any(p.is_symlink() or p.name == 'token' for p in src.rglob('*')):
        raise ValueError('Expected a token-free, symlink-free fixture and a new destination')
    dest.parent.mkdir(parents=True, exist_ok=True)
    sp.run(['cp', '-a', '--reflink=always', src, dest], check=True)


def call(args, timeout=300):
    start = time.monotonic_ns()
    result = sp.run(args, stdout=sp.PIPE, stderr=sp.STDOUT, timeout=timeout)
    ms = (time.monotonic_ns() - start) / 1e6
    if result.returncode:
        raise RuntimeError(f'{args[0]} {args[1]} failed ({result.returncode}): '
                           + result.stdout[-1200:].decode(errors='replace'))
    return result.stdout.decode(), round(ms, 3)


def tavern(command, *args):
    out, ms = call([TAVERN, command, *TV_ARGS, *args, '--json'])
    return json.loads(out.splitlines()[-1]), ms


def old_install():
    out, ms = call([OLD, '--install', '--region', 'eu', '--locale', 'enUS'])
    hits = re.search(r'fast_hits=(\d+) verified_hits=(\d+) missing=(\d+)', out)
    if f'game_dir={OLD_GAME}' not in out or not hits:
        raise ValueError('Unexpected install directory or missing file-check counters')
    return dict(wall_ms=ms, fast=int(hits[1]), hashed=int(hits[2]), missing=int(hits[3]),
                latest_version_lookups=len(re.findall('found latest version', out)),
                http_requests=None)


def fixtures():
    clone('tavern', GAME)
    clone('store', STORE)
    clone('earlier', OLD_GAME)
    clone('cache', Path('/trial/cache') / EARLIER_NAME)


def verify():
    fixtures()
    results = {}
    for mode, extra in [('fast', []), ('deep', ['--deep'])]:
        report, ms = tavern('verify', '--no-repair', *extra)
        if report['problems']:
            raise ValueError('Fixture must verify cleanly')
        results[mode] = {k: report[k] for k in ('checked', 'fast', 'hashed', 'hashedBytes')}
        results[mode].update(wall_ms=ms)
    results['earlier'] = old_install()
    if results['earlier']['missing']:
        raise ValueError('Expected an intact earlier install')
    return results


def repair():
    fixtures()
    expected = {p: hashlib.md5((GAME / p).read_bytes()).hexdigest() for p in FILES}
    size = sum((GAME / p).stat().st_size for p in FILES)
    for root in [GAME, OLD_GAME]:
        for p, digest in expected.items():
            if hashlib.md5((root / p).read_bytes()).hexdigest() != digest:
                raise ValueError('Different initial file content')
            (root / p).unlink()
    report, ms = tavern('verify')
    fixed = report['repair']
    old = old_install()
    if {entry['path'] for entry in report['problems']} != {str(p) for p in FILES} or old['missing'] != len(FILES):
        raise ValueError('The install had additional differences')
    for root in [GAME, OLD_GAME]:
        for p, digest in expected.items():
            if hashlib.md5((root / p).read_bytes()).hexdigest() != digest:
                raise ValueError('Repair did not restore the original file')
    return dict(files=[str(p) for p in FILES], file_bytes=size, md5_restored_each=len(FILES),
                tavern=dict(wall_ms=ms, download=fixed['download'], sources=fixed['sources'],
                            checked=report['checked'], fast=report['fast']),
                earlier=old)


def traffic():
    # Trace a separate trial so syscall tracing does not alter the reported times.
    # Count only HTTP/1 requests seen on a TCP socket, never infer TLS contents.
    fixtures()
    trace = '/usr/bin/strace' if Path('/usr/bin/strace').exists() else '/inputs/strace'
    result = {}
    trials = [('tavern_verify', [TAVERN, 'verify', *TV_ARGS, '--no-repair', '--json']),
              ('earlier_verify', [OLD, '--install', '--region', 'eu', '--locale', 'enUS']),
              ('tavern_repair', [TAVERN, 'verify', *TV_ARGS, '--json']),
              ('earlier_repair', [OLD, '--install', '--region', 'eu', '--locale', 'enUS'])]
    for label, cmd in trials:
        if label.endswith('repair'):
            root = GAME if label.startswith('tavern') else OLD_GAME
            for f in FILES:
                (root / f).unlink()
        log = Path('/trial') / (label + '.trace')
        call([trace, '-f', '-yy', '-s', '1024', '-e',
              'trace=connect,sendto,sendmsg,write,writev,read,readv,recvfrom,recvmsg',
              '-o', log, *cmd])
        groups = {}
        tls = False
        responses = []
        for line in log.open(errors='replace'):
            if 'connect(' in line and 'htons(443)' in line:
                tls = True
            if '<TCP' not in line:
                continue
            request = re.search(r'"(?:GET|HEAD) (\S+) HTTP/1\.[01]', line)
            if request:
                path = request[1]
                kind = 'cdn_data_path' if re.search(r'/data/[0-9a-f]{2}/[0-9a-f]{2}/[0-9a-f]{32}(?:$|\?)', path) else 'other'
                groups[kind] = groups.get(kind, 0) + 1
            if re.search(r'"HTTP/1\.[01] (?:200|206) ', line):
                length = re.search(r'content-length: (\d+)', line, re.I)
                responses.append(int(length[1]) if length else None)
        result[label] = dict(observed_http1_requests=sum(groups.values()), by_path=groups,
                             tcp_443_attempted=tls, response_headers=len(responses),
                             declared_body_bytes=(sum(responses) if responses and None not in responses
                                                  and len(responses) == sum(groups.values()) else None))
    return result


def spread(values):
    return dict(median=statistics.median(values), min=min(values), max=max(values))


def earlier_start(i):
    home = Path(f'/trial/home-{i}')
    home.mkdir()
    log = home / 'Player.log'
    cmd = [OLD_GAME / 'Bin/Hearthstone.x86_64', '-batchmode', '-nographics', '-logFile', log]
    env = dict(HOME=str(home), USER='benchmark', LANG='en_US.UTF-8',
               PATH='/usr/bin:/bin', SDL_VIDEODRIVER='dummy')
    marks = dict.fromkeys(MARKERS)
    start = time.monotonic()
    p = sp.Popen(cmd, cwd=OLD_GAME, env=env, start_new_session=True,
                 stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    try:
        while time.monotonic() - start < 60:
            data = log.read_bytes() if log.exists() else b''
            ms = round((time.monotonic() - start) * 1000)
            for k, marker in MARKERS.items():
                if marks[k] is None and marker in data:
                    marks[k] = ms
            if marks['login'] is not None or p.poll() is not None:
                break
            time.sleep(.1)
    finally:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        p.wait()
    return marks


def start_game():
    fixtures()
    # Force adoption on the token-free copy, and give both trials the same locale.
    (GAME / '.tavern/install.json').unlink()
    install, _ = tavern('install', '--locale', 'enUS')
    rows = {'tavern': [], 'earlier': []}
    for i in range(5):
        for label in (rows if i % 2 == 0 else reversed(rows)):
            if label == 'earlier':
                rows[label].append(earlier_start(i))
            else:
                out = sp.run([TAVERN, 'selftest', '--json', '--game-dir', GAME, '--timeout', '60'],
                             capture_output=True, timeout=140)
                result = json.loads(out.stdout)
                attempts = result['attempts']
                stages = attempts[-1]['stages_ms'] if attempts else {}
                rows[label].append({**{k: stages.get(k) for k in MARKERS},
                                    'verdict': result['verdict'], 'tries': len(attempts)})
    summaries = {}
    for label, trials in rows.items():
        summaries[label] = {}
        for k in MARKERS:
            times = [row[k] for row in trials if row[k] is not None]
            summaries[label][k] = dict(reached=len(times), ms=spread(times) if times else None)
    return dict(build=install['version'], locale='enUS', trials=rows, summary=summaries)


def startup():
    # posix_spawn + wait4 measures only the executable, outside fixture setup.
    commands = {'version': [TAVERN, 'version'],
                'status': [TAVERN, 'status', '--offline', '--game-dir', str(INPUT / 'tavern')],
                'help': [OLD, '--help']}
    raw = {k: [] for k in commands}
    with open(os.devnull, 'w') as output:
        actions = [(os.POSIX_SPAWN_DUP2, output.fileno(), fd) for fd in (1, 2)]
        for i in range(16):
            for label in (commands if i % 2 == 0 else reversed(commands)):
                cmd = commands[label]
                t = time.monotonic_ns()
                pid = os.posix_spawn(cmd[0], cmd, os.environ, file_actions=actions)
                _, status, usage = os.wait4(pid, 0)
                wall = round((time.monotonic_ns() - t) / 1e6, 3)
                if status != 0:
                    raise RuntimeError(f'{cmd} returned {status}')
                if i:
                    raw[label].append((wall, usage.ru_maxrss))
    result = {k: dict(wall_ms=spread([t for t, _ in rows]),
                      peak_rss_kib=spread([rss for _, rss in rows])) for k, rows in raw.items()}
    for label, path in [('tavern', TAVERN), ('earlier', OLD)]:
        deps = sp.check_output(['ldd',path], text=True)
        if 'not found' in deps:
            raise RuntimeError('Unresolved shared library')
        names = re.findall(r'^\s*(\S+) => /', deps, re.M)
        direct = re.findall(r'\(NEEDED\).*?\[(.*?)\]', sp.check_output(['readelf','-d',path],text=True))
        result[label] = dict(binary_bytes=os.stat(path).st_size, ldd_count=len(names), direct=direct)
    return result


def allocated(root):
    # Sample file blocks. Staged game files become the final install on rename.
    total = 0
    for directory, _, files in os.walk(root):
        for name in files:
            try:
                total += os.stat(os.path.join(directory, name)).st_blocks * 512
            except FileNotFoundError:
                pass
    return total


def partial():
    side = GAME.parent / '.game.tavern'
    log = Path('/trial/partial.log')
    cmd = [TAVERN, 'install', *TV_ARGS, '--only', 'Bin/Hearthstone_Data/Managed/', '--only', 'Strings/', '--json']
    peak = dict(store=0, side=0, combined=0, excluding_staged_game=0)
    samples = 0
    with log.open('w') as output:
        deadline = time.monotonic() + 300
        p = sp.Popen(cmd, stdout=output, stderr=sp.STDOUT)
        try:
            while p.poll() is None:
                if time.monotonic() >= deadline:
                    raise TimeoutError('Partial installation exceeded 300 seconds')
                cache = allocated(STORE)
                stage = allocated(side / 'next')
                other = allocated(side / 'cache')
                # Include lock and transaction files outside next/ and cache/.
                if side.is_dir():
                    for f in side.glob('*'):
                        try:
                            if f.is_file():
                                other += f.stat().st_blocks * 512
                        except FileNotFoundError:
                            pass
                now = dict(store=cache, side=stage+other, combined=cache+stage+other,
                           excluding_staged_game=cache+other)
                for k in peak:
                    peak[k] = max(peak[k], now[k])
                samples += 1
                time.sleep(.05)
        finally:
            if p.poll() is None:
                p.kill()
            p.wait()
    if p.returncode:
        raise RuntimeError(log.read_text()[-1000:])
    report = json.loads(log.read_text().splitlines()[-1])
    return dict(files=report['files'], file_bytes=report['bytes'], download=report['download'],
                peak_allocated_bytes=peak, samples=samples, final_store=allocated(STORE),
                final_side=allocated(side), side_exists=side.exists(), final_game=allocated(GAME))


def offline():
    # run deliberately leaves this mode in an unshared network namespace.
    result = {}
    for mode, extra in [('fast', []), ('deep', ['--deep'])]:
        line, ms = call([TAVERN, 'verify', '--no-repair', '--game-dir', INPUT / 'tavern',
                         '--store', INPUT / 'store', '--json', *extra])
        report = json.loads(line.splitlines()[-1])
        result[mode] = dict(wall_ms=ms, problems=len(report['problems']), hashed=report['hashed'])
    return result


def evidence():
    logs = INPUT / 'logs'
    fuzz = (logs / 'fuzz.log').read_text()
    cases = {}
    for name, runs, seconds in re.findall(
            r'^== fuzz_(\w+).*?^Done (\d+) runs in (\d+) second', fuzz, re.M | re.S):
        cases[name] = dict(runs=int(runs), seconds=int(seconds))
    if len(cases) != 6:
        raise ValueError('Expected six completed engine fuzzers')
    unity = re.search(r'PASS  (\d+)s split, inputs run: xartoc (\d+), cpio (\d+); no crash',
                      (logs / 'unityfuzz.log').read_text())
    kill = (logs / 'killtest.log').read_text()
    kills = re.search(r'(\d+) rounds, \d+ runs aimed at, (\d+) kills landed', kill)
    return dict(fuzz=cases, unity=dict(budget_s=int(unity[1]), xartoc=int(unity[2]), cpio=int(unity[3])),
                referee_passes=len(re.findall(r'^PASS ', (logs / 'referee.log').read_text(), re.M)),
                short_kill_test=dict(rounds=int(kills[1]), kills=int(kills[2]),
                                     violations=int(re.search(r'violations: (\d+)', kill)[1])))


def history():
    log = (INPUT / 'logs/tavern.log').read_text()
    old = (INPUT / 'logs/earlier.log').read_text().splitlines()
    def stamps(marker):
        return [dt.datetime.fromisoformat(s.split(' ',1)[0]) for s in old if marker in s]
    starts = stamps('starting command-line install')
    ends = stamps('install/update completed')
    if len(starts) != len(ends):
        raise ValueError('Expected matching starts and completions')
    elapsed = [(b-a).total_seconds() for a,b in zip(starts, ends)]
    files, size = re.search(r'plan: .*?: (\d+) files, (\d+) bytes', log).groups()
    objects, decoded = re.search(r'fetch: downloading (\d+) objects, (\d+) bytes', log).groups()
    requests, received = re.search(r'(\d+) requests, ([\d.]+ GB) received', log).groups()
    old_state = json.loads((INPUT / 'earlier/.ngdp-installed.json').read_text())
    ngdp_end = stamps('NGDP install finished')[0]
    unity_start = stamps('downloading Unity archive')[0]
    unity_copy = stamps('copying Unity player files')[0]
    return dict(tavern=dict(files=int(files), installed_bytes=int(size), objects=int(objects),
                            decoded_unique_bytes=int(decoded), received_rounded=received, requests=int(requests),
                            unity_bytes=int(re.search(r'package .*?\((\d+) bytes', log)[1]),
                            ms=int(re.search(r'(\d+) ms\s*$',log)[1]),
                            store_blocks_bytes=allocated(INPUT/'store')),
                earlier=dict(install_s=elapsed[0], repeat_s=elapsed[1:], files=len(old_state['files']),
                             manifest_bytes=sum(v['size'] for v in old_state['files'].values()),
                             ngdp_s=(ngdp_end-starts[0]).total_seconds(),
                             unity_archive_content_length=int(re.search(
                                 r'^Content-Length: (\d+)', (INPUT / 'logs/unity-head.txt').read_text(),
                                 re.I | re.M)[1]),
                             unity_to_copy_s=(unity_copy-unity_start).total_seconds(),
                             cache_blocks_bytes=allocated(INPUT/'cache')))


if __name__ == '__main__':
    commands = dict(history=history, partial=partial, verify=verify, repair=repair,
                    start=start_game, startup=startup, traffic=traffic, evidence=evidence, offline=offline)
    if sys.argv[1] in ('verify', 'repair', 'start', 'startup', 'traffic') and not EARLIER_NAME:
        sys.exit('EARLIER_NAME must name the earlier launcher (its executable under dist/bin)')
    print(json.dumps(commands[sys.argv[1]](), separators=(',', ':')))
