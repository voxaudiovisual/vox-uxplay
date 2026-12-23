#!/usr/bin/env python3
"""mDNS check for a running uxplay (internal lib/mdnsd build), stdlib only.

Asks the way iOS and other clients do and checks every answer:
  1. A multicast browse (QM, from port 5353) for _airplay._tcp and _raop._tcp gets a MULTICAST answer:
     the PTR, with SRV, TXT and this host's A record in the additional section, and the SRV target is
     this machine's own host name (not the shared fallback "UxPlay.local"). The SRV and TXT owner names
     equal the PTR target byte for byte (an instance name may hold spaces and '@', RFC 6763 4.1), for
     _airplay and for _raop ("<hw>@<name>"), and no PTR carries the cache-flush bit.
  2. A legacy query (RFC 6762 6.7: from a port other than 5353) gets a unicast answer with the same
     ID, the question echoed, every TTL at most 10 and no cache-flush bit.
  3. A browse that lists the receiver's PTR as a known answer gets no PTR back (RFC 6762 7.1).
  4. An AAAA question for the host gets an AAAA record or an NSEC that says there is none.
  5. (2026-12-17) Every answer about the receiver carries both address families and the NSECs, the
     way a MAXHUB does: the IPv4 browse answer in 1 holds the host's NSEC (RFC 6762 6.1) listing A,
     an AAAA record if that NSEC lists AAAA, and the AirPlay instance's NSEC listing exactly SRV and
     TXT; the AAAA answer in 4 also holds the A record and the host's NSEC.

Usage: mdns-check.py <instance name>      exit 0 on success, 1 with the reasons otherwise.
"""
import os
import random
import select
import socket
import struct
import sys
import time

GROUP = '224.0.0.251'
PORT = 5353
T_A, T_PTR, T_TXT, T_AAAA, T_SRV, T_NSEC = 1, 12, 16, 28, 33, 47


def encode_name(labels):
    out = b''
    for label in labels:
        raw = label.encode('utf-8')
        out += bytes([len(raw)]) + raw
    return out + b'\x00'


def split(name):
    return [p for p in name.split('.') if p]


def query(questions, qid=0, known=()):
    """questions: [(labels, type, qu)]; known: [(owner labels, type, ttl, rdata bytes)]."""
    pkt = struct.pack('!HHHHHH', qid, 0, len(questions), len(known), 0, 0)
    for labels, qtype, qu in questions:
        pkt += encode_name(labels) + struct.pack('!HH', qtype, 0x8001 if qu else 1)
    for labels, rtype, ttl, rdata in known:
        pkt += encode_name(labels) + struct.pack('!HHIH', rtype, 1, ttl, len(rdata)) + rdata
    return pkt


def read_name(data, off):
    labels, jumped, end, hops = [], False, off, 0
    while True:
        n = data[off]
        if n & 0xc0 == 0xc0:
            if not jumped:
                end = off + 2
            off = ((n & 0x3f) << 8) | data[off + 1]
            jumped = True
            hops += 1
            if hops > 32:
                raise ValueError('pointer loop')
            continue
        if n == 0:
            return labels, (end if jumped else off + 1)
        labels.append(data[off + 1:off + 1 + n].decode('utf-8', 'replace'))
        off += 1 + n


def parse(data):
    qid, flags, qd, an, ns, ar = struct.unpack('!HHHHHH', data[:12])
    off, questions, sections = 12, [], {'an': [], 'ns': [], 'ar': []}
    for _ in range(qd):
        labels, off = read_name(data, off)
        qtype, qclass = struct.unpack('!HH', data[off:off + 4])
        off += 4
        questions.append(('.'.join(labels).lower(), qtype))
    for sec, count in (('an', an), ('ns', ns), ('ar', ar)):
        for _ in range(count):
            labels, off = read_name(data, off)
            rtype, rclass, ttl, rdlen = struct.unpack('!HHIH', data[off:off + 10])
            off += 10
            rdata_off = off
            off += rdlen
            rec = {'name': '.'.join(labels).lower(), 'raw': labels, 'type': rtype, 'flush': bool(rclass & 0x8000),
                   'ttl': ttl}
            if rtype == T_PTR:
                rec['raw_target'] = read_name(data, rdata_off)[0]
                rec['target'] = '.'.join(rec['raw_target']).lower()
            elif rtype == T_SRV:
                rec['port'] = struct.unpack('!H', data[rdata_off + 4:rdata_off + 6])[0]
                rec['target'] = '.'.join(read_name(data, rdata_off + 6)[0]).lower()
            elif rtype == T_A:
                rec['addr'] = socket.inet_ntoa(data[rdata_off:rdata_off + 4])
            elif rtype == T_AAAA:
                rec['addr'] = socket.inet_ntop(socket.AF_INET6, data[rdata_off:rdata_off + 16])
            elif rtype == T_TXT:
                rec['data'] = data[rdata_off:off]
            elif rtype == T_NSEC:
                nxt, p = read_name(data, rdata_off)
                rec['next'] = '.'.join(nxt).lower()
                rec['types'] = set()
                while p < rdata_off + rdlen:
                    window, blen = data[p], data[p + 1]
                    for i, byte in enumerate(data[p + 2:p + 2 + blen]):
                        for bit in range(8):
                            if byte & (0x80 >> bit):
                                rec['types'].add(window * 256 + i * 8 + bit)
                    p += 2 + blen
            sections[sec].append(rec)
    return {'id': qid, 'flags': flags, 'questions': questions, **sections}


def local_ipv4():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))
        return s.getsockname()[0]
    finally:
        s.close()


def mdns_socket(ip):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if hasattr(socket, 'SO_REUSEPORT'):
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    s.bind(('', PORT))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, socket.inet_aton(GROUP) + socket.inet_aton(ip))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    return s


def ephemeral_socket(ip):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.bind((ip, 0))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    return s


def collect(sock, seconds, keep):
    """Responses for which keep(msg) is true, as (source, msg)."""
    out, end = [], time.time() + seconds
    while time.time() < end:
        if not select.select([sock], [], [], 0.1)[0]:
            continue
        data, src = sock.recvfrom(9000)
        try:
            msg = parse(data)
        except Exception:
            continue
        if msg['flags'] & 0x8000 and keep(msg):
            out.append((src, msg))
    return out


def main():
    instance = sys.argv[1] if len(sys.argv) > 1 else 'VoxCI'
    ip = local_ipv4()
    host = socket.gethostname().split('.')[0]
    host_ok = ''.join(c if c.isalnum() or c == '-' else '-' for c in host).lower() + '.local'
    ap_type, raop_type = '_airplay._tcp.local', '_raop._tcp.local'
    ap_inst = f'{instance}._airplay._tcp.local'.lower()
    problems = []
    print(f'mdns-check: this host {ip}, expected SRV target {host_ok}, instance "{instance}"')

    mc = mdns_socket(ip)
    time.sleep(1.5)  # clear any announcement or rate-limit window

    # 1. QM browse from port 5353, answered by multicast.
    mc.sendto(query([(split(ap_type), T_PTR, False), (split(raop_type), T_PTR, False)]), (GROUP, PORT))
    got = collect(mc, 2.0, lambda m: any(r['name'] in (ap_type, raop_type) and r['type'] == T_PTR for r in m['an']))
    ptrs = {r['name']: r for _, m in got for r in m['an'] if r['type'] == T_PTR}
    extra = [r for _, m in got for r in m['ar'] + m['an']]
    print(f'  1. QM browse: {len(got)} multicast answer(s) from {sorted({s[0] for s, _ in got})}')
    if ap_type not in ptrs or ptrs[ap_type]['target'] != ap_inst:
        problems.append(f'1: no multicast PTR {ap_type} -> {ap_inst} (got {sorted(ptrs)})')
    if raop_type not in ptrs:
        problems.append(f'1: no multicast PTR for {raop_type}')
    srv = [r for r in extra if r['type'] == T_SRV and r['name'] == ap_inst]
    txt = [r for r in extra if r['type'] == T_TXT and r['name'] == ap_inst]
    if not srv:
        problems.append('1: no SRV for the AirPlay instance with the PTR')
    elif srv[0]['target'] == 'uxplay.local' or srv[0]['target'] != host_ok:
        problems.append(f'1: SRV target is {srv[0]["target"]}, want {host_ok}')
    if not txt:
        problems.append('1: no TXT for the AirPlay instance with the PTR')
    target = srv[0]['target'] if srv else host_ok
    a = [r for r in extra if r['type'] == T_A and r['name'] == target]
    if not any(r['addr'] == ip for r in a):
        problems.append(f'1: no A {target} -> {ip} with the PTR (got {[r["addr"] for r in a]})')
    # 5. Both families and the NSECs in the same IPv4 answer.
    host_nsec = [r for r in extra if r['type'] == T_NSEC and r['name'] == target]
    inst_nsec = [r for r in extra if r['type'] == T_NSEC and r['name'] == ap_inst]
    aaaa = [r for r in extra if r['type'] == T_AAAA and r['name'] == target]
    print(f'     host NSEC types {sorted(host_nsec[0]["types"]) if host_nsec else None}, AAAA {[r["addr"] for r in aaaa]}, '
          f'instance NSEC types {sorted(inst_nsec[0]["types"]) if inst_nsec else None}')
    if not host_nsec or T_A not in host_nsec[0]['types'] or host_nsec[0]['next'] != target:
        problems.append(f'5: no host NSEC for {target} listing A with the PTR')
    elif T_AAAA in host_nsec[0]['types'] and not aaaa:
        problems.append('5: the host NSEC lists AAAA but the IPv4 answer has no AAAA record')
    elif T_AAAA not in host_nsec[0]['types'] and aaaa:
        problems.append('5: an AAAA record came with a host NSEC that does not list AAAA')
    if not inst_nsec or inst_nsec[0]['types'] != {T_SRV, T_TXT} or inst_nsec[0]['next'] != ap_inst:
        problems.append(f'5: no instance NSEC for {ap_inst} listing exactly SRV and TXT with the PTR')
    if any(r['type'] == T_PTR and r['flush'] for r in extra):
        problems.append('1: a shared PTR record carries the cache-flush bit')
    for ptype in (ap_type, raop_type):
        ptr = ptrs.get(ptype)
        if not ptr:
            continue
        want = ptr['raw_target']
        print(f'     PTR {ptype} -> {want!r}')
        if ptype == raop_type and not want[0].endswith('@' + instance):
            problems.append(f'1: RAOP instance is {want[0]!r}, want "<hw>@{instance}"')
        for rtype, label in ((T_SRV, 'SRV'), (T_TXT, 'TXT')):
            owners = [r['raw'] for r in extra if r['type'] == rtype and r['name'] == '.'.join(want).lower()]
            if not owners:
                problems.append(f'1: no {label} whose owner is the PTR target {want!r}')
            elif any(o != want for o in owners):
                problems.append(f'1: {label} owner {owners[0]!r} is not the PTR target {want!r}')

    # 2. Legacy unicast query from an ephemeral port.
    time.sleep(1.2)
    eph = ephemeral_socket(ip)
    qid = random.randint(1, 65535)
    eph.sendto(query([(split(ap_type), T_PTR, False)], qid=qid), (GROUP, PORT))
    got = collect(eph, 2.0, lambda m: True)
    print(f'  2. legacy query id {qid}: {len(got)} unicast answer(s)')
    mine = [m for _, m in got if any(r['type'] == T_PTR and r['target'] == ap_inst for r in m['an'])]
    if not mine:
        problems.append('2: no unicast answer to a legacy query')
    for m in mine:
        if m['id'] != qid:
            problems.append(f'2: legacy answer has id {m["id"]}, want {qid}')
        if m['questions'] != [(ap_type, T_PTR)]:
            problems.append(f'2: legacy answer does not echo the question ({m["questions"]})')
        recs = m['an'] + m['ar']
        if any(r['ttl'] > 10 for r in recs):
            problems.append('2: legacy answer has a TTL above 10')
        if any(r['flush'] for r in recs):
            problems.append('2: legacy answer has the cache-flush bit')

    # 3. Known-answer suppression.
    time.sleep(1.2)
    rdata = encode_name([instance, '_airplay', '_tcp', 'local'])
    mc.sendto(query([(split(ap_type), T_PTR, False)], known=[(split(ap_type), T_PTR, 4500, rdata)]), (GROUP, PORT))
    got = collect(mc, 1.5, lambda m: any(r['name'] == ap_type and r['type'] == T_PTR and r['target'] == ap_inst for r in m['an']))
    print(f'  3. browse with a known answer: {len(got)} PTR answer(s) (want 0)')
    if got:
        problems.append('3: answered a browse that already listed it as a known answer')

    # 4. AAAA for the host (legacy, so the answer comes back to this socket only).
    qid = random.randint(1, 65535)
    eph.sendto(query([(split(target), T_AAAA, False)], qid=qid), (GROUP, PORT))
    got = collect(eph, 2.0, lambda m: m['id'] == qid)
    kinds = sorted({r['type'] for _, m in got for r in m['an']})
    print(f'  4. AAAA {target}: answer record types {kinds}')
    if not any(t in (T_AAAA, T_NSEC) for t in kinds):
        problems.append(f'4: no AAAA (or NSEC) answer for {target}')
    extra4 = [(r['type'], r['name']) for _, m in got for r in m['an'] + m['ar']]
    print(f'     all record types {sorted({t for t, _ in extra4})}')
    if (T_A, target) not in extra4 or (T_NSEC, target) not in extra4:
        problems.append(f'5: the AAAA answer for {target} does not also carry the A record and the host NSEC')

    if problems:
        print('mdns-check FAILED:\n  ' + '\n  '.join(problems))
        return 1
    print('mdns-check passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
