#!/usr/bin/env python3
"""Integration test for the front door modes of uxplay (-vox-announce, -vox-worker), stdlib only.

It plays the door and two phones against a real uxplay: one announcer on port 7000 and two
workers (-p 7200 and -p 7300, so control ports 7201 and 7301). It needs the internal lib/mdnsd
build and a network adapter with multicast, as vox/mdns-check.py does, whose DNS helpers it uses.

Usage: door-test.py <path to uxplay>      exit 0 on success, 1 with the reasons otherwise.

No real phone is involved: the "phones" send VOX1 address lines with documentation addresses and
ask GET /info. Pairing, SETUP and streaming are not tested.
"""
import importlib.util
import os
import plistlib
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True      # leave no __pycache__ beside the build scripts
spec = importlib.util.spec_from_file_location(
    'mdns_check', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mdns-check.py'))
mdns = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mdns)

NAME = 'Vox CI Door'
DOOR_PORT = 7000
WORKER_BASES = (7200, 7300)
VIDEO = ['-vrtp', 'config-interval=1 ! udpsink host=127.0.0.1 port=5000']
TYPES = ('_airplay._tcp.local', '_raop._tcp.local')
WINDOWS = os.name == 'nt'

problems = []
processes = []


def check(condition, what):
    print(f'  {"ok  " if condition else "FAIL"} {what}')
    if not condition:
        problems.append(what)
    return condition


class Uxplay:
    def __init__(self, exe, label, args):
        self.label, self.args, self.lines = label, args, []
        self.p = subprocess.Popen([exe] + args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        processes.append(self)

    def _read(self):
        for raw in self.p.stdout:
            self.lines.append(raw.decode('utf-8', 'replace').rstrip('\r\n'))

    def text(self):
        return '\n'.join(self.lines)

    def wait_for(self, what, seconds=20):
        end = time.time() + seconds
        while time.time() < end:
            if what in self.text():
                return True
            if self.p.poll() is not None:
                self.reader.join(2)
                return what in self.text()
            time.sleep(0.05)
        return False

    def stop(self):
        if self.p.poll() is None:
            self.p.kill()
        self.p.wait(10)
        self.reader.join(2)


def announcer(exe, extra=()):
    a = Uxplay(exe, 'announcer', ['-n', NAME, '-nh', '-vox-announce', str(DOOR_PORT)] + list(extra))
    check(a.wait_for('VOX announcer: advertising'), 'the announcer starts')
    return a


def worker(exe, base, extra=()):
    w = Uxplay(exe, f'worker {base}', ['-n', NAME, '-nh', '-vox-worker', '-p', str(base)] + list(extra) + VIDEO)
    w.control = base + 1
    check(w.wait_for(f'VOX worker: control listener on 127.0.0.1:{base + 1}'),
          f'worker -p {base} listens on 127.0.0.1:{base + 1}')
    return w


# --- the door's side of a connection ---

def address_line(remote='192.0.2.10', remote_port=51000, local='192.0.2.1', family=4, scope=0):
    return f'VOX1 {family} {remote} {remote_port} {local} {DOOR_PORT} {scope}\r\n'.encode('ascii')


def info_request(cseq, qualifier=None):
    head = f'GET /info RTSP/1.0\r\nCSeq: {cseq}\r\n'
    body = b''
    if qualifier:
        body = plistlib.dumps({'qualifier': [qualifier]}, fmt=plistlib.FMT_BINARY)
        head += f'Content-Type: application/x-apple-binary-plist\r\nContent-Length: {len(body)}\r\n'
    return head.encode('ascii') + b'\r\n' + body


def connect(w):
    return socket.create_connection(('127.0.0.1', w.control), timeout=5)


def response(sock, seconds=5):
    """(status line, headers, body), or None when the connection closes or nothing comes."""
    sock.settimeout(seconds)
    data = b''
    try:
        while True:
            head, sep, body = data.partition(b'\r\n\r\n')
            if sep:
                lines = head.decode('utf-8', 'replace').split('\r\n')
                headers = dict(line.split(': ', 1) for line in lines[1:] if ': ' in line)
                if len(body) >= int(headers.get('Content-Length', 0)):
                    return lines[0], headers, body
            chunk = sock.recv(65536)
            if not chunk:
                return None
            data += chunk
    except OSError:
        return None


def closed_after(sock, seconds):
    """Seconds until the worker closes the connection without sending a byte, else None."""
    start = time.time()
    sock.settimeout(seconds)
    try:
        return None if sock.recv(1) else time.time() - start
    except socket.timeout:
        return None
    except OSError:          # reset: closed with unread bytes
        return time.time() - start


def ok_info(sock, cseq):
    r = response(sock)
    return bool(r) and r[0].startswith('RTSP/1.0 200') and r[1].get('CSeq') == str(cseq)


def ask(w, line, cseq=1, qualifier=None):
    """One whole connection: the line with the request glued behind it."""
    with connect(w) as s:
        s.sendall(line + info_request(cseq, qualifier))
        r = response(s)
    time.sleep(0.3)          # the worker frees the connection before the next one
    return r


# --- mDNS ---

def mdns_socket():
    s = mdns.mdns_socket(mdns.local_ipv4())
    return s


def browse(sock, rounds=3):
    """{service type: {instance: port}} and {instance: TXT bytes} for instances holding NAME."""
    found = {t: {} for t in TYPES}
    txt = {}
    for _ in range(rounds):
        time.sleep(1.2)      # one multicast per record per second
        sock.sendto(mdns.query([(mdns.split(t), mdns.T_PTR, False) for t in TYPES]), (mdns.GROUP, mdns.PORT))
        got = mdns.collect(sock, 1.5, lambda m: True)
        records = [r for _, m in got for r in m['an'] + m['ar']]
        for r in records:
            if r['type'] == mdns.T_PTR and r['name'] in found and r['ttl'] and NAME.lower() in r['target']:
                found[r['name']].setdefault(r['target'], None)
        for r in records:
            for instances in found.values():
                if r['name'] in instances:
                    if r['type'] == mdns.T_SRV:
                        if instances[r['name']] not in (None, r['port']):
                            instances[r['name']] = -1      # two different ports
                        else:
                            instances[r['name']] = r['port']
                    elif r['type'] == mdns.T_TXT:
                        txt[r['name']] = r['data']
    return found, txt


def check_advertised(sock, when):
    found, txt = browse(sock)
    records = {}
    for t in TYPES:
        short = t.split('.')[0]
        check(len(found[t]) == 1, f'{when}: exactly one {short} instance (got {found[t]})')
        check(list(found[t].values()) == [DOOR_PORT], f'{when}: {short} SRV has the door\'s port {DOOR_PORT}')
        for instance in found[t]:
            records[short] = txt.get(instance)
    return records


def check_goodbye(sock, what, stop):
    mdns.collect(sock, 0.3, lambda m: False)      # drop what is queued
    stop()
    got = mdns.collect(sock, 3.0, lambda m: True)
    gone = {r['name'] for _, m in got for r in m['an']
            if r['type'] == mdns.T_PTR and r['ttl'] == 0 and NAME.lower() in r.get('target', '')}
    check(gone == set(TYPES), f'{what}: goodbye (TTL 0) for both services (got {sorted(gone)})')


def check_exit(a, what):
    try:
        code = a.p.wait(10)
    except subprocess.TimeoutExpired:
        code = None
    check(code == 0, f'{what}: the announcer exits with 0 (got {code})')


# --- sockets each process holds (Windows) ---

def sockets_of(pid):
    out = subprocess.run(['netstat', '-ano'], capture_output=True, text=True, check=True).stdout
    listening, udp = [], []
    for line in out.splitlines():
        f = line.split()
        if len(f) >= 4 and f[-1] == str(pid):
            if f[0] == 'TCP' and f[2] in ('0.0.0.0:0', '[::]:0'):      # listening, in any language
                listening.append(f[1])
            elif f[0] == 'UDP':
                udp.append(f[1])
    return listening, udp


def check_sockets(a, workers):
    if not WINDOWS:
        print('  (socket table check: Windows only)')
        return
    listening, udp = sockets_of(a.p.pid)
    check(listening == [], f'the announcer listens on no TCP port (got {listening})')
    check(any(u.endswith(':5353') for u in udp), 'the announcer has the mDNS socket')
    for w in workers:
        listening, udp = sockets_of(w.p.pid)
        check(listening == [f'127.0.0.1:{w.control}'],
              f'{w.label} listens on 127.0.0.1:{w.control} only (got {listening})')
        check(not any(u.endswith(':5353') for u in udp), f'{w.label} holds no mDNS socket (UDP {udp})')


# --- what idle processes cost (information only) ---

def usage(processes_):
    """{pid: (private bytes, working set bytes, processor seconds)} from Get-Process."""
    ids = ','.join(str(p.p.pid) for p in processes_)
    command = (f'Get-Process -Id {ids} | ForEach-Object {{ "{{0}} {{1}} {{2}} {{3}}" -f $_.Id, '
               '$_.PrivateMemorySize64, $_.WorkingSet64, [long]$_.TotalProcessorTime.TotalMilliseconds }')
    out = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-Command', command],
                         capture_output=True, text=True, timeout=60, check=True).stdout
    values = {}
    for line in out.split('\n'):
        f = line.split()
        if len(f) == 4:
            values[int(f[0])] = (int(f[1]), int(f[2]), int(f[3]) / 1000)
    return values


def report_idle_cost(processes_, seconds=30):
    """No limit and no pass or fail: the numbers are only printed."""
    if not WINDOWS:
        print('  (idle cost: Windows only)')
        return
    print(f'== idle cost over {seconds} s, no phone connected. Information only, from a runner '
          'without a real graphics card')
    try:
        before = usage(processes_)
        started = time.time()
        time.sleep(seconds)
        after = usage(processes_)
        took = time.time() - started
        for p in processes_:
            private, working, processor = after[p.p.pid]
            print(f'  IDLE {p.label}: private {private / 1048576:.1f} MiB, working set '
                  f'{working / 1048576:.1f} MiB, processor {processor - before[p.p.pid][2]:.3f} s '
                  f'in {took:.0f} s')
    except Exception as error:
        print(f'  idle cost not measured: {error!r}')


def txt_from_info(w, records, what):
    for short, qualifier in (('_airplay', 'txtAirPlay'), ('_raop', 'txtRAOP')):
        r = ask(w, address_line(), 7, qualifier)
        got = plistlib.loads(r[2]).get(qualifier) if r and r[2] else None
        check(got is not None and got == records.get(short),
              f'{what}: {short} TXT from GET /info equals the announced TXT\n'
              f'         info {got!r}\n         mDNS {records.get(short)!r}')


# --- the tests ---

def test_worker_protocol(w1, w2):
    print('== worker: the address line')
    r = ask(w1, address_line(), 41)
    check(bool(r) and r[0].startswith('RTSP/1.0 200') and r[1].get('CSeq') == '41',
          f'GET /info behind the line is answered with its CSeq (got {r and r[0]})')
    check(w1.wait_for('Remote: 192.0.2.10', 5) and w1.wait_for('Local : 192.0.2.1', 5),
          'the log shows the addresses of the line')
    check('Remote: 127.0.0.1' not in w1.text(), 'the log never shows 127.0.0.1 as the remote')

    with connect(w1) as s:
        s.sendall(info_request(2))
        check(closed_after(s, 5) is not None, 'a request with no line: closed, nothing sent')
    check(w1.wait_for('missing, malformed or oversized address line', 5), 'and one warning is logged')

    with connect(w1) as s:
        s.sendall(b'VOX1 ' + b'1' * 300)
        t = closed_after(s, 5)
        check(t is not None and t < 1.5, 'an oversized line: closed at once')

    line, request = address_line(), info_request(3)
    with connect(w1) as s:
        for piece in (line[:3], line[3:20], line[20:-1], line[-1:], request[:10], request[10:]):
            s.sendall(piece)
            time.sleep(0.15)
        check(ok_info(s, 3), 'a line and a request split over six reads')
    time.sleep(0.3)

    r = ask(w1, address_line('2001:db8::10', local='2001:db8::1', family=6), 4)
    check(bool(r) and r[0].startswith('RTSP/1.0 200'), 'an IPv6 line')
    check(w1.wait_for('Remote: 2001:0db8:', 5), 'the log shows the IPv6 address')
    r = ask(w1, address_line('fe80::1c2a:3b4c:5d6e:7f80', local='fe80::1', family=6, scope=5), 5)
    check(bool(r) and r[0].startswith('RTSP/1.0 200'), 'a link-local line with a scope id')
    check(w1.wait_for('Remote: fe80::1c2a:3b4c:5d6e:7f80%5', 5), 'the log shows the address and scope')

    print('== worker: two phones at once')
    with connect(w1) as one, connect(w2) as two:
        one.sendall(address_line('192.0.2.11') + info_request(1))
        two.sendall(address_line('192.0.2.12') + info_request(1))
        check(ok_info(one, 1) and ok_info(two, 1), 'two workers serve two phones')
        with connect(w1) as other:
            other.sendall(address_line('192.0.2.13') + info_request(9))
            r = response(other)
            check(bool(r) and r[0].startswith('RTSP/1.0 409') and r[1].get('CSeq') == '9',
                  f'a second phone on a busy worker gets 409 (got {r and r[0]})')
        one.sendall(info_request(2))
        two.sendall(info_request(2))
        check(ok_info(one, 2) and ok_info(two, 2), 'both phones are still served')
    time.sleep(0.3)

    print('== worker: stalled connections')
    with connect(w2) as stalled:
        opened = time.time()
        stalled.sendall(b'VOX1 4 ')
        start = time.time()
        with connect(w2) as s:
            s.sendall(address_line() + info_request(6))
            answered = ok_info(s, 6)
        took = time.time() - start
        check(answered and took < 1.0, f'a stalled connection does not delay another ({took:.2f} s)')
        t = closed_after(stalled, 6)
        total = None if t is None else time.time() - opened
        check(total is not None and 1.5 <= total <= 4.0, f'the stalled one closes at about 2 s ({total})')
    check(w2.wait_for('no address line within 2 seconds', 5), 'and a warning is logged')

    silent = [connect(w2) for _ in range(20)]
    start = time.time()
    r = ask(w2, address_line(), 8)
    check(bool(r) and r[0].startswith('RTSP/1.0 200') and time.time() - start < 1.5,
          '20 silent connections do not keep a good one out')
    for s in silent:
        s.close()
    time.sleep(0.5)

    if mdns.local_ipv4() != '127.0.0.1':
        try:
            socket.create_connection((mdns.local_ipv4(), w1.control), timeout=2).close()
            reached = True
        except OSError:
            reached = False
        check(not reached, 'the control port does not answer on the network address')


def test_refused_options(exe):
    print('== options that do not go together')
    for args in (['-vox-worker', '-vox-announce', '7000'], ['-vox-worker', '-ble'],
                 ['-vox-announce', '7000', '-ble'], ['-vox-worker', '-hls'], ['-vox-announce', '7000', '-hls'],
                 ['-vox-announce'], ['-vox-announce', '80']):
        try:
            p = subprocess.run([exe] + args, stdin=subprocess.DEVNULL, capture_output=True, timeout=20)
            code = p.returncode
        except subprocess.TimeoutExpired:
            code = None
        check(code not in (None, 0), f'uxplay {" ".join(args)} is refused (exit {code})')


def run(exe):
    test_refused_options(exe)
    sock = mdns_socket()
    time.sleep(1.5)

    print('== announcer and two workers')
    a = announcer(exe)
    w1, w2 = worker(exe, WORKER_BASES[0]), worker(exe, WORKER_BASES[1])
    records = check_advertised(sock, 'three processes running')
    check_sockets(a, (w1, w2))
    report_idle_cost((a, w1, w2))
    txt_from_info(w1, records, 'worker 1')
    txt_from_info(w2, records, 'worker 2')
    test_worker_protocol(w1, w2)

    print('== name off and on')
    with connect(w1) as held:
        held.sendall(address_line('192.0.2.21') + info_request(1))
        check(ok_info(held, 1), 'a phone is connected to worker 1')
        check_goodbye(sock, 'stdin closed', a.p.stdin.close)
        check_exit(a, 'stdin closed')
        held.sendall(info_request(2))
        check(ok_info(held, 2), 'its connection outlives the announcer')
    time.sleep(0.3)
    a = announcer(exe)
    check_advertised(sock, 'name on again')

    def say_quit():
        a.p.stdin.write(b'quit\r\n')
        a.p.stdin.flush()
    check_goodbye(sock, '"quit" on stdin', say_quit)
    check_exit(a, '"quit" on stdin')
    for p in (w1, w2):
        check(p.p.poll() is None, f'{p.label} is still running')
        p.stop()

    print('== with -pin and -key')
    with tempfile.TemporaryDirectory() as folder:
        access = ['-pin', '1234', '-key', os.path.join(folder, 'door.pem')]
        a = announcer(exe, access)          # first, so that it creates the key
        w = worker(exe, WORKER_BASES[0], access)
        pinned = check_advertised(sock, '-pin -key')
        txt_from_info(w, pinned, '-pin -key')
        check(b'pw=true' in (pinned.get('_airplay') or b'') and b'sf=0x8c' in (pinned.get('_raop') or b''),
              '-pin: the announced records ask for a pin')
        check(pinned != records, '-pin -key: the records differ from the open ones')
        check_goodbye(sock, 'stdin closed, -pin', a.p.stdin.close)
        check_exit(a, 'stdin closed, -pin')
        w.stop()
    sock.close()


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    try:
        run(os.path.abspath(sys.argv[1]))
    except Exception as error:      # report it with the process output
        problems.append(f'the test itself failed: {error!r}')
    finally:
        for p in processes:
            p.stop()
    for p in processes:
        print(f'---- {p.label}: uxplay {" ".join(p.args)}')
        print(p.text())
    if problems:
        print('door-test FAILED:\n  ' + '\n  '.join(problems))
        return 1
    print('door-test passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
