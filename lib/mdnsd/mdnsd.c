/**
 *  Copyright (C) 2026  kgbook
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  Modified by Vox Audio Visual, 2026-12-15 (vox-uxplay). iPhones did not
 *  find a Windows receiver: its multicast answers never reached the LAN, so
 *  only clients that asked for a unicast reply (QU) saw it. The responder now:
 *  - joins 224.0.0.251 and ff02::fb on every usable interface (IPv4 and
 *    IPv6, Windows included) and sends multicast out of each one explicitly;
 *  - learns which interface a query came in on (IP_PKTINFO) and answers with
 *    that interface's own A or AAAA record;
 *  - answers QU questions by unicast to the querier (and by multicast when it
 *    has not multicast the records for a quarter of their TTL), answers
 *    queries sent to it by unicast by unicast, and answers legacy queries
 *    (source port not 5353) per RFC 6762 section 6.7: same ID, the question
 *    echoed, TTL 10 at most, no cache-flush bit;
 *  - puts SRV, TXT and the address records in the additional section of a
 *    PTR answer (RFC 6763 section 12), adds NSEC for records it does not
 *    have, honours known answers and rate-limits multicast to once a second;
 *  - compresses names, and splits an answer that does not fit one packet;
 *  - announces at start (three times, 1 s and 2 s apart), when the
 *    interfaces change (checked every 30 s), and every 20 minutes;
 *  - logs its interfaces and any failed send on stdout ("mdnsd: ...").
 *  Unicast replies go only to on-link senders (RFC 6762 section 11). It leaves
 *  out loopback, tunnels, host-side virtual switches, VPN adapters and, unless
 *  UXPLAY_MDNS_IF (comma-separated interface names or IPv4 addresses) names
 *  them, interfaces with no default gateway; when set, UXPLAY_MDNS_IF limits
 *  the interfaces to the ones it names.
 *
 *  Modified by Vox Audio Visual, 2026-12-16 (vox-uxplay). On SAT-0003 none of
 *  the responder's IPv4 multicast reached the LAN (0 of about 140 queries), while
 *  the same box's Windows mDNS service multicast over IPv4 fine, and no send
 *  error was ever reported. Apple's mDNSResponder ignores a unicast answer unless
 *  it asked with QU in the last 2 s (mDNS.c, ExpectingUnicastResponseForRecord),
 *  so the unicast copy below does not stand in for it. Now:
 *  - IPv4 multicast goes out of a socket per interface, bound to that
 *    interface's own address and port 5353, with IP_MULTICAST_IF set once.
 *    If that bind fails it says so and uses the shared socket as before;
 *    UXPLAY_MDNS_V4_SEND=shared forces the shared socket (for an A/B test).
 *  - The one-second multicast limit and the QU "quarter TTL" check are kept
 *    per record, as RFC 6762 section 6 says, not per service.
 *  - Send counters per family (multicast and unicast: sent, ok, failed), the
 *    socket and source the last multicast used, and the last send error, in a
 *    "mdnsd: stats ..." line 15 s after start and then each minute they change.
 *  - A link flap shorter than the 30 s rescan (cable replug, switch reboot) with
 *    DHCP handing back the same address leaves the interface list unchanged, so
 *    a bound socket the flap broke was never reopened. Now a multicast send on a
 *    bound socket that fails with "address not available", "network down" or
 *    "network/host unreachable" marks the interface and pulls the next rescan
 *    forward; the mdnsd thread then forces a full rescan, so every socket is
 *    reopened and the groups joined again (a flap may drop the membership too).
 *    Per interface the forced rescans back off 5, 10, 20, 40, then every 60 s
 *    while sends keep failing, and start again at 5 s after a send succeeds; a
 *    "mdnsd: reopen ..." line is logged for the first and every 10th, and the
 *    records are announced again only if the last forced rescan was 30 s ago.
 *    A rebuild that leaves an interface's IPv4 group not joined, or without its
 *    bound socket, marks it again, so it is retried on the same back-off (at
 *    start too); a quiet rebuild still logs an interface whose state changed,
 *    and announces only if a marked interface came back. On Windows an IPv4
 *    address counts only once duplicate address detection has finished, so the
 *    list changes (and is rebuilt) when an address settles.
 *
 *  Modified by Vox Audio Visual, 2026-12-17 (vox-uxplay). With IPv4 multicast on
 *  the wire, an iPhone or Mac on Wi-Fi still took about 6 s from tap to connect
 *  on SAT-0003, against about 2 s for the MAXHUB beside it. The MAXHUB answers
 *  every query, on IPv4 and on IPv6, with A, AAAA and NSEC records; this responder
 *  sent only A over IPv4, only AAAA over IPv6, and NSEC only to a question for a
 *  type it lacks. Now every answer about a service instance or the host carries,
 *  in the additional section, both the A and the AAAA record of the interface
 *  (whichever family the reply goes out on), the host's NSEC listing the address
 *  types it has, and, for an instance, that instance's NSEC listing SRV and TXT
 *  (RFC 6762 section 6.1). Announcements carry both address records and the NSECs.
 *  Additional records are written SRV, TXT, A, AAAA, then NSEC, so that if a
 *  packet is full the NSECs are what is left out.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(__APPLE_USE_RFC_3542)
#define __APPLE_USE_RFC_3542
#endif

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

#include "../compat.h"

#ifndef WIN32
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/uio.h>
#endif

#include "mdnsd.h"

#define MDNS_ADDR4 "224.0.0.251"
#define MDNS_ADDR6 "ff02::fb"
#define MDNS_PORT 5353
#define MDNS_RECV_MAX 9000
#define MDNS_SEND_MAX 1440
#define MDNS_TTL_HOST 120
#define MDNS_TTL_LEGACY 10
#define MDNS_MAX_IFACES 16
#define MDNS_MAX_LABELS 32
#define MDNS_MAX_COMPRESS 128
#define MDNS_RESCAN_MS 30000
#define MDNS_REANNOUNCE_MS (20 * 60 * 1000)
#define MDNS_RATE_LIMIT_MS 1000
#define MDNS_ANNOUNCE_COUNT 3
#define MDNS_STATS_FIRST_MS 15000
#define MDNS_STATS_MS 60000
#define MDNS_REOPEN_BACKOFF_MS 5000  /* first wait between forced rescans for one interface; doubles */
#define MDNS_REOPEN_MAX_MS 60000     /* ... up to this */
#define MDNS_REOPEN_LOG_EVERY 10     /* log the first forced rescan in a row, then every 10th */
#define MDNS_REOPEN_ANNOUNCE_MS 30000 /* announce after a forced rescan only if the last was this long ago */

/* How mdns_rescan_locked rebuilds. */
#define MDNS_RESCAN_FORCE 1    /* rebuild every socket even when the interface list is unchanged */
#define MDNS_RESCAN_ANNOUNCE 2 /* announce after a forced rebuild (a changed list always announces) */
#define MDNS_RESCAN_QUIET 4    /* forced rebuild: log only failures and changes, not each interface */

/* What an interface's log lines last said (mdns_iface_t.logged_state). */
#define MDNS_LOGGED_JOINED4 1
#define MDNS_LOGGED_JOINED6 2
#define MDNS_LOGGED_BOUND4 4

#define DNS_TYPE_A 1
#define DNS_TYPE_PTR 12
#define DNS_TYPE_TXT 16
#define DNS_TYPE_AAAA 28
#define DNS_TYPE_SRV 33
#define DNS_TYPE_NSEC 47
#define DNS_TYPE_ANY 255
#define DNS_CLASS_IN 1
#define DNS_CLASS_ANY 255
#define DNS_FLAG_RESPONSE 0x8000
#define DNS_FLAG_AUTHORITATIVE 0x0400
#define DNS_OPCODE_MASK 0x7800
#define DNS_CACHE_FLUSH 0x8000
#define DNS_UNICAST_RESPONSE 0x8000

/* Records the responder owns. Bit n of a record set is record n. */
enum {
    REC_ENUM_AP,     /* _services._dns-sd._udp.local PTR _airplay._tcp.local */
    REC_ENUM_RAOP,
    REC_PTR_AP,      /* _airplay._tcp.local PTR <instance>._airplay._tcp.local */
    REC_PTR_RAOP,
    REC_SRV_AP,
    REC_SRV_RAOP,
    REC_TXT_AP,
    REC_TXT_RAOP,
    REC_NSEC_AP,     /* the instance has only SRV and TXT */
    REC_NSEC_RAOP,
    REC_A,
    REC_AAAA,
    REC_NSEC_HOST,   /* the host has only the address families listed */
    REC_COUNT
};
#define REC_BIT(r) (1u << (r))

enum { FAM4, FAM6 };

typedef enum {
    SEND_MULTICAST,
    SEND_UNICAST,    /* a normal mDNS response sent to one address */
    SEND_LEGACY      /* RFC 6762 6.7: ID and question echoed, TTL <= 10 */
} mdns_send_mode_t;

typedef struct {
    int count;
    unsigned char len[MDNS_MAX_LABELS];
    char label[MDNS_MAX_LABELS][MDNSD_MAX_LABEL + 1];
} mdns_name_t;

typedef struct {
    char name[128];
    unsigned int index4;          /* IPv4 interface index (IP_PKTINFO) */
    unsigned int index6;          /* IPv6 interface index (scope id) */
    uint32_t ipv4;                /* network order; 0 when the interface has none */
    uint32_t mask4;               /* network order */
    unsigned char ipv6[16];       /* link-local address */
    int has_ipv6;
    int joined[2];
    uint64_t last_multicast[2][REC_COUNT]; /* per record (RFC 6762 section 6) */
    int send_error[2];            /* last send error logged, so it logs once */
    int send4_open;               /* send4_fd is this interface's own IPv4 multicast socket */
    int send4_fd;                 /* bound to ipv4:5353; only meaningful when send4_open */
    int send4_reopen;             /* the send error that asks for a forced rescan; 0: none */
    int send4_streak;             /* forced rescans for this interface since a send last worked */
    uint64_t send4_reopen_at;     /* when the last of them ran */
    unsigned long send4_reopens;  /* forced rescans for this interface since start */
    int open_error4;              /* why the last open left IPv4 not joined or unbound; 0: it did not */
    int logged_state;             /* MDNS_LOGGED_* as the last open logged them */
} mdns_iface_t;

/* Send counters for one kind of send (multicast or unicast) on one family. */
typedef struct {
    unsigned long sent;
    unsigned long ok;
    unsigned long failed;
} mdns_counter_t;

typedef struct {
    mdns_counter_t mcast;
    mdns_counter_t ucast;         /* unicast and legacy replies */
    char mcast_via[192];          /* the last multicast: interface, source and socket */
    char last_error[224];         /* the last failed send, "" when none */
    unsigned long logged;         /* mcast.sent + ucast.sent when last logged */
} mdns_send_stats_t;

typedef struct {
    unsigned char bytes[MDNS_SEND_MAX];
    size_t length;
    size_t compress[MDNS_MAX_COMPRESS];
    int compress_count;
} mdns_packet_t;

typedef struct {
    size_t length;
    int compress_count;
} mdns_mark_t;

struct mdnsd_s {
    char host_label[MDNSD_MAX_LABEL + 1];
    mdns_name_t host;
    mdns_name_t services_enum;

    mdnsd_service_t airplay;
    mdnsd_service_t raop;
    mdns_name_t type_name[2];
    mdns_name_t instance_name[2];

    mdns_iface_t ifaces[MDNS_MAX_IFACES];
    int iface_count;

    int sock_fd[2];
    int running;
    uint64_t next_rescan;
    uint64_t next_announce;
    uint64_t next_reannounce;
    int announce_left;
    int announce_interval;
    mdns_send_stats_t stats[2];
    uint64_t next_stats;
    uint64_t send4_forced_at;     /* when the last forced rescan ran; 0: never */

    thread_handle_t thread;
    mutex_handle_t mutex;
#ifdef WIN32
    LPFN_WSARECVMSG wsa_recvmsg[2];
#endif
};

/* ---------------------------------------------------------------- helpers */

/* One write per line: the main thread prints too, and Vox Cast parses stdout by line. */
static void mdns_log(const char *format, ...)
{
    char line[1024];
    va_list args;
    int length = snprintf(line, sizeof(line), "mdnsd: ");

    va_start(args, format);
    vsnprintf(line + length, sizeof(line) - (size_t) length - 1, format, args);
    va_end(args);
    length = (int) strlen(line);
    /* One line, whatever the text holds: Windows error strings end in CR LF. */
    while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r' || line[length - 1] == ' ')) {
        line[--length] = '\0';
    }
    for (int i = 0; i < length; i++) {
        if (line[i] == '\n' || line[i] == '\r') {
            line[i] = ' ';
        }
    }
    line[length] = '\n';
    line[length + 1] = '\0';
    fputs(line, stdout);
    fflush(stdout);
}

static uint64_t mdns_now_ms(void)
{
#ifdef WIN32
    return (uint64_t) GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000u + (uint64_t) (ts.tv_nsec / 1000000);
#endif
}

static int mdns_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int mdns_label_equal(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return 0;
    }
    for (size_t i = 0; i < alen; i++) {
        if (mdns_lower((unsigned char) a[i]) != mdns_lower((unsigned char) b[i])) {
            return 0;
        }
    }
    return 1;
}

static int mdns_name_add_label(mdns_name_t *name, const char *label, size_t length)
{
    if (!length) {
        return 0;
    }
    if (length > MDNSD_MAX_LABEL || name->count >= MDNS_MAX_LABELS) {
        return -1;
    }
    memcpy(name->label[name->count], label, length);
    name->label[name->count][length] = '\0';
    name->len[name->count] = (unsigned char) length;
    name->count++;
    return 0;
}

/* first_label (one label, may hold dots) followed by a dotted name. */
static int mdns_name_make(mdns_name_t *name, const char *first_label, const char *dotted)
{
    memset(name, 0, sizeof(*name));
    if (first_label && mdns_name_add_label(name, first_label, strlen(first_label))) {
        return -1;
    }
    while (dotted && *dotted) {
        const char *dot = strchr(dotted, '.');
        size_t length = dot ? (size_t) (dot - dotted) : strlen(dotted);
        if (mdns_name_add_label(name, dotted, length)) {
            return -1;
        }
        if (!dot) {
            break;
        }
        dotted = dot + 1;
    }
    return 0;
}

static int mdns_name_equal(const mdns_name_t *a, const mdns_name_t *b)
{
    if (a->count != b->count || !a->count) {
        return 0;
    }
    for (int i = 0; i < a->count; i++) {
        if (!mdns_label_equal(a->label[i], a->len[i], b->label[i], b->len[i])) {
            return 0;
        }
    }
    return 1;
}

static uint16_t mdns_read_u16(const unsigned char *bytes)
{
    return (uint16_t) (((uint16_t) bytes[0] << 8) | bytes[1]);
}

static uint32_t mdns_read_u32(const unsigned char *bytes)
{
    return ((uint32_t) bytes[0] << 24) | ((uint32_t) bytes[1] << 16) |
           ((uint32_t) bytes[2] << 8) | (uint32_t) bytes[3];
}

/* Read a (possibly compressed) name at *offset; *offset moves past it. */
static int mdns_read_name(const unsigned char *packet, size_t packet_len,
                          size_t *offset, mdns_name_t *name)
{
    size_t pos = *offset;
    int jumped = 0;
    int jumps = 0;
    size_t total = 0;

    memset(name, 0, sizeof(*name));
    while (pos < packet_len) {
        unsigned int length = packet[pos++];

        if (length == 0) {
            if (!jumped) {
                *offset = pos;
            }
            return 0;
        }
        if ((length & 0xc0) == 0xc0) {
            if (pos >= packet_len || ++jumps > 32) {
                return -1;
            }
            unsigned int ptr = ((length & 0x3f) << 8) | packet[pos++];
            if (!jumped) {
                *offset = pos;
            }
            if (ptr >= packet_len) {
                return -1;
            }
            pos = ptr;
            jumped = 1;
            continue;
        }
        if ((length & 0xc0) || pos + length > packet_len) {
            return -1;
        }
        total += length + 1;
        if (total > 255 || mdns_name_add_label(name, (const char *) packet + pos, length)) {
            return -1;
        }
        pos += length;
    }
    return -1;
}

/* ---------------------------------------------------------------- packets */

static int mdns_put_u8(mdns_packet_t *packet, unsigned int value)
{
    if (packet->length + 1 > sizeof(packet->bytes)) {
        return -1;
    }
    packet->bytes[packet->length++] = (unsigned char) value;
    return 0;
}

static int mdns_put_u16(mdns_packet_t *packet, unsigned int value)
{
    if (packet->length + 2 > sizeof(packet->bytes)) {
        return -1;
    }
    packet->bytes[packet->length++] = (unsigned char) ((value >> 8) & 0xff);
    packet->bytes[packet->length++] = (unsigned char) (value & 0xff);
    return 0;
}

static int mdns_put_u32(mdns_packet_t *packet, uint32_t value)
{
    if (mdns_put_u16(packet, (value >> 16) & 0xffff)) {
        return -1;
    }
    return mdns_put_u16(packet, value & 0xffff);
}

static int mdns_put_bytes(mdns_packet_t *packet, const void *bytes, size_t length)
{
    if (packet->length + length > sizeof(packet->bytes)) {
        return -1;
    }
    memcpy(packet->bytes + packet->length, bytes, length);
    packet->length += length;
    return 0;
}

static void mdns_set_u16(mdns_packet_t *packet, size_t pos, unsigned int value)
{
    packet->bytes[pos] = (unsigned char) ((value >> 8) & 0xff);
    packet->bytes[pos + 1] = (unsigned char) (value & 0xff);
}

static mdns_mark_t mdns_mark(const mdns_packet_t *packet)
{
    mdns_mark_t mark;
    mark.length = packet->length;
    mark.compress_count = packet->compress_count;
    return mark;
}

static void mdns_rollback(mdns_packet_t *packet, mdns_mark_t mark)
{
    packet->length = mark.length;
    packet->compress_count = mark.compress_count;
}

/* Does the name written at offset equal labels start..count-1 of name? */
static int mdns_packet_name_matches(const mdns_packet_t *packet, size_t offset,
                                    const mdns_name_t *name, int start)
{
    int i = start;
    int jumps = 0;

    while (offset < packet->length) {
        unsigned int length = packet->bytes[offset];
        if ((length & 0xc0) == 0xc0) {
            if (offset + 1 >= packet->length || ++jumps > 32) {
                return 0;
            }
            offset = ((length & 0x3f) << 8) | packet->bytes[offset + 1];
            continue;
        }
        if (length == 0) {
            return i == name->count;
        }
        if (i >= name->count || offset + 1 + length > packet->length ||
            !mdns_label_equal((const char *) packet->bytes + offset + 1, length,
                              name->label[i], name->len[i])) {
            return 0;
        }
        offset += 1 + length;
        i++;
    }
    return 0;
}

static int mdns_put_name(mdns_packet_t *packet, const mdns_name_t *name, int compress)
{
    for (int i = 0; i < name->count; i++) {
        if (compress) {
            for (int k = 0; k < packet->compress_count; k++) {
                if (mdns_packet_name_matches(packet, packet->compress[k], name, i)) {
                    return mdns_put_u16(packet, 0xc000 | (unsigned int) packet->compress[k]);
                }
            }
        }
        size_t here = packet->length;
        if (mdns_put_u8(packet, name->len[i]) ||
            mdns_put_bytes(packet, name->label[i], name->len[i])) {
            return -1;
        }
        if (compress && here < 0x3fff && packet->compress_count < MDNS_MAX_COMPRESS) {
            packet->compress[packet->compress_count++] = here;
        }
    }
    return mdns_put_u8(packet, 0);
}

static int mdns_begin_packet(mdns_packet_t *packet, uint16_t id,
                             const unsigned char *questions, size_t questions_len,
                             uint16_t qdcount)
{
    packet->length = 0;
    packet->compress_count = 0;
    if (mdns_put_u16(packet, id) ||
        mdns_put_u16(packet, DNS_FLAG_RESPONSE | DNS_FLAG_AUTHORITATIVE) ||
        mdns_put_u16(packet, questions ? qdcount : 0) ||
        mdns_put_u16(packet, 0) ||
        mdns_put_u16(packet, 0) ||
        mdns_put_u16(packet, 0)) {
        return -1;
    }
    /* The question section starts at offset 12 in both packets, so any
     * compression pointers inside the copied questions stay valid. */
    if (questions && mdns_put_bytes(packet, questions, questions_len)) {
        return -1;
    }
    return 0;
}

/* --------------------------------------------------------------- records */

typedef struct {
    const mdns_iface_t *iface;
    mdns_send_mode_t mode;
    int goodbye;
} mdns_record_ctx_t;

static int mdns_service_slot(int rec)
{
    switch (rec) {
    case REC_ENUM_AP: case REC_PTR_AP: case REC_SRV_AP: case REC_TXT_AP: case REC_NSEC_AP:
        return 0;
    case REC_ENUM_RAOP: case REC_PTR_RAOP: case REC_SRV_RAOP: case REC_TXT_RAOP: case REC_NSEC_RAOP:
        return 1;
    default:
        return -1;
    }
}

/* The TTL a record goes out with (legacy and goodbye aside): SRV and the host's
 * records 120 s, the rest 4500 s, as in mdns_put_record. */
static uint32_t mdns_record_ttl(int rec)
{
    switch (rec) {
    case REC_SRV_AP: case REC_SRV_RAOP: case REC_A: case REC_AAAA: case REC_NSEC_HOST:
        return MDNS_TTL_HOST;
    default:
        return MDNSD_TTL_SERVICE;
    }
}

static const mdnsd_service_t *mdns_slot_service(const mdnsd_t *mdnsd, int slot)
{
    return slot == 0 ? &mdnsd->airplay : &mdnsd->raop;
}

static int mdns_record_available(const mdnsd_t *mdnsd, int rec, const mdns_iface_t *iface)
{
    int slot = mdns_service_slot(rec);
    if (slot >= 0) {
        return mdns_slot_service(mdnsd, slot)->registered;
    }
    switch (rec) {
    case REC_A:
        return iface && iface->ipv4;
    case REC_AAAA:
        return iface && iface->has_ipv6;
    case REC_NSEC_HOST:
        return iface != NULL;
    default:
        return 0;
    }
}

static void mdns_bitmap_set(unsigned char *bitmap, unsigned int type)
{
    bitmap[type / 8] |= (unsigned char) (0x80 >> (type % 8));
}

static int mdns_put_record(const mdnsd_t *mdnsd, mdns_packet_t *packet, int rec,
                           const mdns_record_ctx_t *ctx)
{
    int slot = mdns_service_slot(rec);
    const mdnsd_service_t *service = slot >= 0 ? mdns_slot_service(mdnsd, slot) : NULL;
    const mdns_name_t *owner;
    unsigned int type;
    uint32_t ttl;
    int unique = 1;
    size_t rdlength_pos;

    switch (rec) {
    case REC_ENUM_AP: case REC_ENUM_RAOP:
        owner = &mdnsd->services_enum; type = DNS_TYPE_PTR; ttl = MDNSD_TTL_SERVICE; unique = 0;
        break;
    case REC_PTR_AP: case REC_PTR_RAOP:
        owner = &mdnsd->type_name[slot]; type = DNS_TYPE_PTR; ttl = MDNSD_TTL_SERVICE; unique = 0;
        break;
    case REC_SRV_AP: case REC_SRV_RAOP:
        owner = &mdnsd->instance_name[slot]; type = DNS_TYPE_SRV; ttl = MDNS_TTL_HOST;
        break;
    case REC_TXT_AP: case REC_TXT_RAOP:
        owner = &mdnsd->instance_name[slot]; type = DNS_TYPE_TXT; ttl = MDNSD_TTL_SERVICE;
        break;
    case REC_NSEC_AP: case REC_NSEC_RAOP:
        owner = &mdnsd->instance_name[slot]; type = DNS_TYPE_NSEC; ttl = MDNSD_TTL_SERVICE;
        break;
    case REC_A:
        owner = &mdnsd->host; type = DNS_TYPE_A; ttl = MDNS_TTL_HOST;
        break;
    case REC_AAAA:
        owner = &mdnsd->host; type = DNS_TYPE_AAAA; ttl = MDNS_TTL_HOST;
        break;
    case REC_NSEC_HOST:
        owner = &mdnsd->host; type = DNS_TYPE_NSEC; ttl = MDNS_TTL_HOST;
        break;
    default:
        return -1;
    }

    if (ctx->goodbye) {
        ttl = 0;
    } else if (ctx->mode == SEND_LEGACY && ttl > MDNS_TTL_LEGACY) {
        ttl = MDNS_TTL_LEGACY;
    }

    if (mdns_put_name(packet, owner, 1) ||
        mdns_put_u16(packet, type) ||
        mdns_put_u16(packet, DNS_CLASS_IN |
                     ((unique && ctx->mode != SEND_LEGACY) ? DNS_CACHE_FLUSH : 0)) ||
        mdns_put_u32(packet, ttl)) {
        return -1;
    }
    rdlength_pos = packet->length;
    if (mdns_put_u16(packet, 0)) {
        return -1;
    }

    switch (rec) {
    case REC_ENUM_AP: case REC_ENUM_RAOP:
        if (mdns_put_name(packet, &mdnsd->type_name[slot], 1)) return -1;
        break;
    case REC_PTR_AP: case REC_PTR_RAOP:
        if (mdns_put_name(packet, &mdnsd->instance_name[slot], 1)) return -1;
        break;
    case REC_SRV_AP: case REC_SRV_RAOP:
        if (mdns_put_u16(packet, 0) || mdns_put_u16(packet, 0) ||
            mdns_put_u16(packet, service->port) ||
            mdns_put_name(packet, &mdnsd->host, 1)) return -1;
        break;
    case REC_TXT_AP: case REC_TXT_RAOP:
        if (service->txt.length > 0) {
            if (mdns_put_bytes(packet, service->txt.bytes, (size_t) service->txt.length)) return -1;
        } else if (mdns_put_u8(packet, 0)) {
            return -1;
        }
        break;
    case REC_NSEC_AP: case REC_NSEC_RAOP: {
        unsigned char bitmap[5] = {0};
        mdns_bitmap_set(bitmap, DNS_TYPE_TXT);
        mdns_bitmap_set(bitmap, DNS_TYPE_SRV);
        if (mdns_put_name(packet, owner, 0) || mdns_put_u8(packet, 0) ||
            mdns_put_u8(packet, sizeof(bitmap)) ||
            mdns_put_bytes(packet, bitmap, sizeof(bitmap))) return -1;
        break;
    }
    case REC_A:
        if (mdns_put_bytes(packet, &ctx->iface->ipv4, 4)) return -1;
        break;
    case REC_AAAA:
        if (mdns_put_bytes(packet, ctx->iface->ipv6, 16)) return -1;
        break;
    case REC_NSEC_HOST: {
        unsigned char bitmap[4] = {0};
        size_t bitmap_len = 0;
        if (ctx->iface->ipv4) {
            mdns_bitmap_set(bitmap, DNS_TYPE_A);
            bitmap_len = 1;
        }
        if (ctx->iface->has_ipv6) {
            mdns_bitmap_set(bitmap, DNS_TYPE_AAAA);
            bitmap_len = 4;
        }
        if (mdns_put_name(packet, owner, 0) || mdns_put_u8(packet, 0) ||
            mdns_put_u8(packet, (unsigned int) bitmap_len) ||
            mdns_put_bytes(packet, bitmap, bitmap_len)) return -1;
        break;
    }
    default:
        return -1;
    }

    mdns_set_u16(packet, rdlength_pos, (unsigned int) (packet->length - rdlength_pos - 2));
    return 0;
}

/* The host's records that go with any answer about this service or host, on either family:
 * its A and its AAAA (both, whichever family the reply goes out on, so that one packet is
 * enough to reach the receiver) and the NSEC that says those are all the types the host has
 * (RFC 6762 section 6.1). An Apple resolver asks for A and AAAA together; with both and the
 * NSEC in one packet it has its answer, from either family, without asking again. */
static unsigned int mdns_host_records(const mdns_iface_t *iface)
{
    unsigned int set = 0;
    if (!iface) {
        return 0;
    }
    if (iface->ipv4) set |= REC_BIT(REC_A);
    if (iface->has_ipv6) set |= REC_BIT(REC_AAAA);
    set |= REC_BIT(REC_NSEC_HOST);
    return set;
}

/* The NSEC for a service instance: it has SRV and TXT only (RFC 6762 section 6.1). */
static unsigned int mdns_instance_nsec(int slot)
{
    return REC_BIT(slot == 0 ? REC_NSEC_AP : REC_NSEC_RAOP);
}

/* ----------------------------------------------------------------- sending */

static const char *mdns_family_name(int family)
{
    return family == FAM4 ? "IPv4" : "IPv6";
}

/* Count one send and keep what the stats line reports. */
static void mdns_count_send(mdnsd_t *mdnsd, mdns_iface_t *iface, int family, mdns_send_mode_t mode,
                            int bound, int error)
{
    mdns_send_stats_t *st = &mdnsd->stats[family];
    mdns_counter_t *c = mode == SEND_MULTICAST ? &st->mcast : &st->ucast;

    c->sent++;
    if (error) {
        char text[128];
        size_t n;
        snprintf(text, sizeof(text), "%s", SOCKET_ERROR_STRING(error));
        n = strlen(text);
        while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == ' ' || text[n - 1] == '.')) {
            text[--n] = '\0';
        }
        for (size_t i = 0; i < n; i++) {
            if (text[i] == '\r' || text[i] == '\n') {
                text[i] = ' ';
            }
        }
        c->failed++;
        snprintf(st->last_error, sizeof(st->last_error), "%d (%s) on %s via \"%s\"", error, text,
                 mode == SEND_MULTICAST ? "multicast" : "unicast", iface ? iface->name : "?");
    } else {
        c->ok++;
    }
    if (mode == SEND_MULTICAST && iface) {
        if (family == FAM4) {
            char addr[INET_ADDRSTRLEN] = "?";
            struct in_addr in;
            in.s_addr = iface->ipv4;
            inet_ntop(AF_INET, &in, addr, sizeof(addr));
            snprintf(st->mcast_via, sizeof(st->mcast_via), "\"%s\" from %s (%s socket)", iface->name, addr,
                     bound ? "bound" : "shared");
        } else {
            snprintf(st->mcast_via, sizeof(st->mcast_via), "\"%s\" index %u (shared socket)", iface->name,
                     iface->index6);
        }
    }
}

/* Does a failed send say the socket's address or link went away (so reopening may help)? */
static int mdns_send4_error_reopens(int error)
{
#ifdef WIN32
    return error == WSAEADDRNOTAVAIL || error == WSAENETUNREACH || error == WSAEHOSTUNREACH ||
           error == WSAENETDOWN;
#else
    return error == EADDRNOTAVAIL || error == ENETUNREACH || error == EHOSTUNREACH || error == ENETDOWN;
#endif
}

/* When this interface may next force a rescan: at once the first time, then 5, 10, 20, 40 and
 * 60 s after the last one, for as long as its sends keep failing. */
static uint64_t mdns_send4_due(const mdns_iface_t *iface)
{
    uint64_t wait;

    if (!iface->send4_streak) {
        return 0;
    }
    wait = (uint64_t) MDNS_REOPEN_BACKOFF_MS << (iface->send4_streak > 5 ? 4 : iface->send4_streak - 1);
    if (wait > MDNS_REOPEN_MAX_MS) {
        wait = MDNS_REOPEN_MAX_MS;
    }
    return iface->send4_reopen_at + wait;
}

/* A multicast send on this interface's bound socket failed. With an error that reopening may
 * fix, mark the interface and bring the next rescan forward to the end of its back-off: the
 * mdnsd thread forces the rescan there (mdns_send4_rescan_flags_locked), never the sending
 * thread, so that select never sees a closed socket. Called with the mutex held. */
static void mdns_send4_failed_locked(mdnsd_t *mdnsd, mdns_iface_t *iface, int error)
{
    uint64_t due;

    if (!mdns_send4_error_reopens(error)) {
        return;
    }
    iface->send4_reopen = error;
    due = mdns_send4_due(iface);
    if (due < mdnsd->next_rescan) {
        mdnsd->next_rescan = due;
    }
}

static void mdns_send_packet(mdnsd_t *mdnsd, mdns_iface_t *iface, int family,
                             mdns_send_mode_t mode, const struct sockaddr *to,
                             socklen_t to_len, const mdns_packet_t *packet)
{
    int fd = mdnsd->sock_fd[family];
    int bound = 0;
    struct sockaddr_in addr4;
    struct sockaddr_in6 addr6;
    int ret;
    int error = 0;

    if (!packet->length) {
        return;
    }

    if (mode == SEND_MULTICAST) {
        if (!iface) {
            return;
        }
        if (family == FAM4 && iface->send4_open) {
            /* This interface's own socket, bound to its address: IP_MULTICAST_IF was set on it
             * once, and the source address cannot be anything else. */
            fd = iface->send4_fd;
            bound = 1;
        }
        if (fd == -1) {
            return;
        }
        if (family == FAM4) {
            if (!bound) {
                struct in_addr ifaddr;
                ifaddr.s_addr = iface->ipv4;
                if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (const char *) &ifaddr, sizeof(ifaddr)) != 0) {
                    int sock_error = SOCKET_GET_ERROR();
                    int set = 0;
#ifdef WIN32
                    /* Windows also takes the interface index, as 0.0.0.<index>. */
                    ifaddr.s_addr = htonl(iface->index4);
                    set = iface->index4 &&
                          setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (const char *) &ifaddr, sizeof(ifaddr)) == 0;
#endif
                    if (!set && iface->send_error[family] != sock_error) {
                        mdns_log("IPv4 multicast interface \"%s\" not set: error %d (%s)", iface->name,
                                 sock_error, SOCKET_ERROR_STRING(sock_error));
                        iface->send_error[family] = sock_error;
                    }
                }
            }
            memset(&addr4, 0, sizeof(addr4));
            addr4.sin_family = AF_INET;
            addr4.sin_port = htons(MDNS_PORT);
            inet_pton(AF_INET, MDNS_ADDR4, &addr4.sin_addr);
            to = (const struct sockaddr *) &addr4;
            to_len = sizeof(addr4);
        } else {
#ifdef WIN32
            DWORD index = iface->index6;
#else
            unsigned int index = iface->index6;
#endif
            setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, (const char *) &index, sizeof(index));
            memset(&addr6, 0, sizeof(addr6));
            addr6.sin6_family = AF_INET6;
            addr6.sin6_port = htons(MDNS_PORT);
            addr6.sin6_scope_id = iface->index6;
            inet_pton(AF_INET6, MDNS_ADDR6, &addr6.sin6_addr);
            to = (const struct sockaddr *) &addr6;
            to_len = sizeof(addr6);
        }
    }
    if (fd == -1 || !to) {
        return;
    }

    ret = (int) sendto(fd, (const char *) packet->bytes, (int) packet->length, 0, to, to_len);
    if (ret < 0) {
        error = SOCKET_GET_ERROR();
        if (!iface || iface->send_error[family] != error) {
            mdns_log("%s send on \"%s\" failed: error %d (%s)", mdns_family_name(family),
                     iface ? iface->name : "?", error, SOCKET_ERROR_STRING(error));
            if (iface) {
                iface->send_error[family] = error;
            }
        }
        if (bound) {
            mdns_send4_failed_locked(mdnsd, iface, error);
        }
    } else {
        if (iface && iface->send_error[family]) {
            mdns_log("%s send on \"%s\" works again", mdns_family_name(family), iface->name);
            iface->send_error[family] = 0;
        }
        if (bound) {
            iface->send4_streak = 0; /* the back-off starts again at 5 s */
        }
    }
    mdns_count_send(mdnsd, iface, family, mode, bound, error);
}

/* The "mdnsd: stats ..." text for one family (without the prefix). */
static void mdns_format_stats(const mdnsd_t *mdnsd, int family, char *out, size_t out_len)
{
    const mdns_send_stats_t *st = &mdnsd->stats[family];
    snprintf(out, out_len,
             "stats %s: multicast sent %lu, ok %lu, failed %lu; unicast sent %lu, ok %lu, failed %lu; "
             "multicast via %s; last error %s",
             mdns_family_name(family), st->mcast.sent, st->mcast.ok, st->mcast.failed,
             st->ucast.sent, st->ucast.ok, st->ucast.failed,
             st->mcast_via[0] ? st->mcast_via : "none", st->last_error[0] ? st->last_error : "none");
}

/* Log each family's stats line if anything was sent since it was last logged. */
static void mdns_log_stats_locked(mdnsd_t *mdnsd)
{
    for (int family = FAM4; family <= FAM6; family++) {
        mdns_send_stats_t *st = &mdnsd->stats[family];
        unsigned long total = st->mcast.sent + st->ucast.sent;
        char line[900];
        if (total == st->logged) {
            continue;
        }
        st->logged = total;
        mdns_format_stats(mdnsd, family, line, sizeof(line));
        mdns_log("%s", line);
    }
}

/* Write the answers (and, in the last packet, the additional records) and
 * send them, in as many packets as they need. */
static void mdns_emit(mdnsd_t *mdnsd, mdns_iface_t *iface, int family,
                      mdns_send_mode_t mode, const struct sockaddr *to, socklen_t to_len,
                      unsigned int answers, unsigned int additional, int goodbye,
                      uint16_t id, const unsigned char *questions, size_t questions_len,
                      uint16_t qdcount)
{
    mdns_packet_t packet;
    mdns_record_ctx_t ctx;
    unsigned int ancount = 0;
    unsigned int arcount = 0;
    uint64_t now = mdns_now_ms();

    ctx.iface = iface;
    ctx.mode = mode;
    ctx.goodbye = goodbye;

    if (mode != SEND_LEGACY) {
        questions = NULL;
        questions_len = 0;
        qdcount = 0;
        id = 0;
    }
    additional &= ~answers;

    if (mdns_begin_packet(&packet, id, questions, questions_len, qdcount)) {
        return;
    }

    for (int rec = 0; rec < REC_COUNT; rec++) {
        if (!(answers & REC_BIT(rec)) || !mdns_record_available(mdnsd, rec, iface)) {
            continue;
        }
        mdns_mark_t mark = mdns_mark(&packet);
        if (mdns_put_record(mdnsd, &packet, rec, &ctx)) {
            mdns_rollback(&packet, mark);
            if (!ancount) {
                continue; /* too big for any packet on its own */
            }
            mdns_set_u16(&packet, 6, ancount);
            mdns_send_packet(mdnsd, iface, family, mode, to, to_len, &packet);
            ancount = 0;
            if (mdns_begin_packet(&packet, id, questions, questions_len, qdcount)) {
                return;
            }
            mark = mdns_mark(&packet);
            if (mdns_put_record(mdnsd, &packet, rec, &ctx)) {
                mdns_rollback(&packet, mark);
                continue;
            }
        }
        ancount++;
        if (mode == SEND_MULTICAST && iface) {
            iface->last_multicast[family][rec] = now;
        }
    }
    if (!ancount) {
        return;
    }

    /* Additional records by how much the querier needs them: if they do not all fit, the
     * NSEC records are the ones left out. */
    static const int additional_order[REC_COUNT] = {
        REC_SRV_AP, REC_SRV_RAOP, REC_TXT_AP, REC_TXT_RAOP, REC_A, REC_AAAA,
        REC_NSEC_HOST, REC_NSEC_AP, REC_NSEC_RAOP,
        REC_ENUM_AP, REC_ENUM_RAOP, REC_PTR_AP, REC_PTR_RAOP
    };
    for (int k = 0; k < REC_COUNT; k++) {
        int rec = additional_order[k];
        if (!(additional & REC_BIT(rec)) || !mdns_record_available(mdnsd, rec, iface)) {
            continue;
        }
        mdns_mark_t mark = mdns_mark(&packet);
        if (mdns_put_record(mdnsd, &packet, rec, &ctx)) {
            mdns_rollback(&packet, mark);
            continue;
        }
        arcount++;
    }

    mdns_set_u16(&packet, 6, ancount);
    mdns_set_u16(&packet, 10, arcount);
    mdns_send_packet(mdnsd, iface, family, mode, to, to_len, &packet);
}

static unsigned int mdns_all_service_records(const mdnsd_t *mdnsd)
{
    unsigned int set = 0;
    if (mdnsd->airplay.registered) {
        set |= REC_BIT(REC_ENUM_AP) | REC_BIT(REC_PTR_AP) | REC_BIT(REC_SRV_AP) | REC_BIT(REC_TXT_AP);
    }
    if (mdnsd->raop.registered) {
        set |= REC_BIT(REC_ENUM_RAOP) | REC_BIT(REC_PTR_RAOP) | REC_BIT(REC_SRV_RAOP) | REC_BIT(REC_TXT_RAOP);
    }
    return set;
}

/* The NSEC records an announcement carries: the host's, and each registered instance's. */
static unsigned int mdns_announce_nsec(const mdnsd_t *mdnsd, const mdns_iface_t *iface)
{
    unsigned int set = mdns_host_records(iface) & REC_BIT(REC_NSEC_HOST);
    if (mdnsd->airplay.registered) set |= mdns_instance_nsec(0);
    if (mdnsd->raop.registered) set |= mdns_instance_nsec(1);
    return set;
}

static void mdns_announce_all_locked(mdnsd_t *mdnsd)
{
    unsigned int services = mdns_all_service_records(mdnsd);
    if (!services) {
        return;
    }
    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        for (int family = FAM4; family <= FAM6; family++) {
            if (!iface->joined[family]) {
                continue;
            }
            /* Both address records on each family; the NSECs go in the additional section. */
            mdns_emit(mdnsd, iface, family, SEND_MULTICAST, NULL, 0,
                      services | (mdns_host_records(iface) & ~REC_BIT(REC_NSEC_HOST)),
                      mdns_announce_nsec(mdnsd, iface), 0, 0, NULL, 0, 0);
        }
    }
}

static void mdns_schedule_announce_locked(mdnsd_t *mdnsd)
{
    uint64_t now = mdns_now_ms();
    mdnsd->announce_left = MDNS_ANNOUNCE_COUNT;
    mdnsd->announce_interval = 1000;
    mdnsd->next_announce = now;
    mdnsd->next_reannounce = now + MDNS_REANNOUNCE_MS;
}

/* -------------------------------------------------------------- interfaces */

static int mdns_filter_set(void)
{
    const char *filter = getenv("UXPLAY_MDNS_IF");
    return filter && *filter;
}

/* Does UXPLAY_MDNS_IF name this interface (by name or IPv4 address)? */
static int mdns_iface_named(const char *name, uint32_t ipv4)
{
    const char *filter = getenv("UXPLAY_MDNS_IF");
    char addr[INET_ADDRSTRLEN] = "";
    char token[128];

    if (!filter || !*filter) {
        return 0;
    }
    if (ipv4) {
        struct in_addr in;
        in.s_addr = ipv4;
        inet_ntop(AF_INET, &in, addr, sizeof(addr));
    }
    while (*filter) {
        size_t length = strcspn(filter, ",;");
        size_t start = 0;
        while (start < length && isspace((unsigned char) filter[start])) start++;
        while (length > start && isspace((unsigned char) filter[length - 1])) length--;
        if (length - start > 0 && length - start < sizeof(token)) {
            memcpy(token, filter + start, length - start);
            token[length - start] = '\0';
            if (mdns_label_equal(token, strlen(token), name, strlen(name)) ||
                (*addr && !strcmp(token, addr))) {
                return 1;
            }
        }
        filter += strcspn(filter, ",;");
        if (*filter) {
            filter++;
        }
    }
    return 0;
}

static int mdns_is_apipa(uint32_t addr)
{
    return (ntohl(addr) & 0xffff0000u) == 0xa9fe0000u;
}

/* Both rule sets build on every platform so the unit tests cover them. */
#if defined(__GNUC__) || defined(__clang__)
#define MDNS_MAYBE_UNUSED __attribute__((unused))
#else
#define MDNS_MAYBE_UNUSED
#endif

MDNS_MAYBE_UNUSED static int mdns_wide_contains_nocase(const wchar_t *text, const wchar_t *part)
{
    size_t n;
    if (!text || !part) {
        return 0;
    }
    n = wcslen(part);
    for (; *text; text++) {
        size_t i = 0;
        while (i < n && text[i] && towlower((wint_t) text[i]) == towlower((wint_t) part[i])) {
            i++;
        }
        if (i == n) {
            return 1;
        }
    }
    return 0;
}

/* Windows: should this adapter be left out? Host-side virtual switches and VPN
 * adapters always are. With UXPLAY_MDNS_IF set, an adapter it does not name is.
 * An adapter with no default gateway (an AV or other isolated NIC) is, unless
 * UXPLAY_MDNS_IF names it. A VM's own "Microsoft Hyper-V Network Adapter" is a
 * real NIC and stays. */
MDNS_MAYBE_UNUSED static int mdns_adapter_rejected(const wchar_t *description, const wchar_t *friendly,
                                 int has_gateway, int filter_set, int named)
{
    static const wchar_t *const host_virtual[] = {
        L"Hyper-V Virtual Ethernet", L"VirtualBox Host-Only", L"VMware Virtual Ethernet", L"WSL", NULL
    };
    static const wchar_t *const vpn[] = {
        L"TAP-Windows", L"ZeroTier", L"Wintun", L"WireGuard", L"Tailscale", L"AnyConnect", NULL
    };

    if (filter_set && !named) {
        return 1;
    }
    for (int i = 0; host_virtual[i]; i++) {
        if (mdns_wide_contains_nocase(description, host_virtual[i])) {
            return 1;
        }
    }
    if (friendly) {
        const wchar_t *prefix = L"vEthernet";
        size_t i = 0;
        while (prefix[i] && friendly[i] && towlower((wint_t) friendly[i]) == towlower((wint_t) prefix[i])) {
            i++;
        }
        if (!prefix[i]) {
            return 1;
        }
    }
    for (int i = 0; vpn[i]; i++) {
        if (mdns_wide_contains_nocase(description, vpn[i]) || mdns_wide_contains_nocase(friendly, vpn[i])) {
            return 1;
        }
    }
    return !has_gateway && !named;
}

/* POSIX: the same rules by interface name (tunnels mostly fail IFF_MULTICAST or
 * carry IFF_POINTOPOINT already). */
MDNS_MAYBE_UNUSED static int mdns_ifname_rejected(const char *name, int has_gateway, int filter_set, int named)
{
    static const char *const vpn[] = { "tun", "tap", "wg", "zt", "utun", "tailscale", NULL };

    if (filter_set && !named) {
        return 1;
    }
    for (int i = 0; vpn[i]; i++) {
        size_t n = strlen(vpn[i]);
        if (strlen(name) >= n && mdns_label_equal(name, n, vpn[i], n)) {
            return 1;
        }
    }
    return !has_gateway && !named;
}

/* RFC 6762 section 11: a unicast reply goes only to a sender on the link the
 * query came in on (else the responder is a reflector for spoofed queries).
 * IPv4: same subnet as the interface. IPv6: link-local with that interface's
 * scope. Checked even when IP_PKTINFO named the interface. */
static int mdns_source_on_link(int family, const mdns_iface_t *iface, const struct sockaddr *from)
{
    if (!iface || !from) {
        return 0;
    }
    if (family == FAM4) {
        uint32_t src;
        if (from->sa_family != AF_INET || !iface->ipv4 || !iface->mask4) {
            return 0;
        }
        src = ((const struct sockaddr_in *) from)->sin_addr.s_addr;
        return (src & iface->mask4) == (iface->ipv4 & iface->mask4);
    } else {
        const struct sockaddr_in6 *src = (const struct sockaddr_in6 *) from;
        if (from->sa_family != AF_INET6 || !iface->index6) {
            return 0;
        }
        return IN6_IS_ADDR_LINKLOCAL(&src->sin6_addr) && src->sin6_scope_id == iface->index6;
    }
}

#ifdef WIN32
/* An address still in duplicate address detection (tentative), a duplicate or a deprecated one
 * is left out, IPv4 and IPv6 alike: binding to it fails or the stack does not send from it. */
static int mdns_dad_usable(IP_DAD_STATE state)
{
    return state == IpDadStatePreferred;
}

static int mdns_scan_ifaces(mdns_iface_t *out, int max)
{
    ULONG buflen = 16384;
    PIP_ADAPTER_ADDRESSES addresses = NULL;
    ULONG ret = ERROR_BUFFER_OVERFLOW;
    int count = 0;
    int filter_set = mdns_filter_set();

    for (int attempt = 0; attempt < 3 && ret == ERROR_BUFFER_OVERFLOW; attempt++) {
        free(addresses);
        addresses = (PIP_ADAPTER_ADDRESSES) malloc(buflen);
        if (!addresses) {
            return 0;
        }
        ret = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                   GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
                                   NULL, addresses, &buflen);
    }
    if (ret != NO_ERROR) {
        free(addresses);
        return 0;
    }

    for (PIP_ADAPTER_ADDRESSES a = addresses; a && count < max; a = a->Next) {
        mdns_iface_t iface;

        if (a->OperStatus != IfOperStatusUp ||
            a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL ||
            a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_PROP_VIRTUAL ||
            (a->Flags & IP_ADAPTER_NO_MULTICAST)) {
            continue;
        }

        memset(&iface, 0, sizeof(iface));
        if (!a->FriendlyName ||
            !WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, iface.name,
                                 (int) sizeof(iface.name), NULL, NULL)) {
            snprintf(iface.name, sizeof(iface.name), "if%lu", (unsigned long) a->IfIndex);
        }
        iface.index4 = a->IfIndex;
        iface.index6 = a->Ipv6IfIndex;

        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u; u = u->Next) {
            struct sockaddr *sa = u->Address.lpSockaddr;
            if (!sa || !mdns_dad_usable(u->DadState)) {
                continue;
            }
            if (sa->sa_family == AF_INET) {
                uint32_t addr = ((struct sockaddr_in *) sa)->sin_addr.s_addr;
                if (!iface.ipv4 || (mdns_is_apipa(iface.ipv4) && !mdns_is_apipa(addr))) {
                    unsigned int prefix = u->OnLinkPrefixLength;
                    iface.ipv4 = addr;
                    iface.mask4 = prefix ? htonl(prefix >= 32 ? 0xffffffffu : ~(0xffffffffu >> prefix)) : 0;
                }
            } else if (sa->sa_family == AF_INET6 && a->Ipv6IfIndex) {
                struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *) sa;
                if (!iface.has_ipv6 && IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr)) {
                    memcpy(iface.ipv6, &sin6->sin6_addr, 16);
                    iface.has_ipv6 = 1;
                }
            }
        }
        if (!iface.ipv4 && !iface.has_ipv6) {
            continue;
        }
        if (mdns_adapter_rejected(a->Description, a->FriendlyName, a->FirstGatewayAddress != NULL,
                                  filter_set, mdns_iface_named(iface.name, iface.ipv4))) {
            continue;
        }
        out[count++] = iface;
    }
    free(addresses);
    return count;
}
#else
#ifdef __linux__
/* A default route (IPv4 or IPv6) out of this interface, from /proc/net. */
static int mdns_has_gateway(const char *ifname)
{
    char line[512];
    int found = 0;
    FILE *f = fopen("/proc/net/route", "r");

    if (f) {
        while (!found && fgets(line, sizeof(line), f)) {
            char name[64];
            unsigned long dest, gateway, flags;
            if (sscanf(line, "%63s %lx %lx %lx", name, &dest, &gateway, &flags) == 4 &&
                dest == 0 && (flags & 0x2) && !strcmp(name, ifname)) {
                found = 1;
            }
        }
        fclose(f);
    }
    if (!found && (f = fopen("/proc/net/ipv6_route", "r"))) {
        while (!found && fgets(line, sizeof(line), f)) {
            char dest[33], plen[3], src[33], splen[3], next_hop[33], name[64];
            unsigned long metric, refcnt, use, flags;
            if (sscanf(line, "%32s %2s %32s %2s %32s %lx %lx %lx %lx %63s", dest, plen, src, splen,
                       next_hop, &metric, &refcnt, &use, &flags, name) == 10 &&
                !strcmp(plen, "00") && strspn(next_hop, "0") != 32 && !strcmp(name, ifname)) {
                found = 1;
            }
        }
        fclose(f);
    }
    return found;
}
#else
/* No portable source for per-interface default routes on macOS and the BSDs:
 * keep the interface. */
static int mdns_has_gateway(const char *ifname)
{
    (void) ifname;
    return 1;
}
#endif

static int mdns_scan_ifaces(mdns_iface_t *out, int max)
{
    struct ifaddrs *ifaddr = NULL;
    int count = 0;
    int filter_set = mdns_filter_set();

    if (getifaddrs(&ifaddr) == -1) {
        return 0;
    }
    for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        mdns_iface_t *iface = NULL;

        if (!ifa->ifa_addr || !ifa->ifa_name ||
            (ifa->ifa_addr->sa_family != AF_INET && ifa->ifa_addr->sa_family != AF_INET6) ||
            !(ifa->ifa_flags & IFF_UP) || !(ifa->ifa_flags & IFF_MULTICAST) ||
            (ifa->ifa_flags & IFF_LOOPBACK) || (ifa->ifa_flags & IFF_POINTOPOINT)) {
            continue;
        }
        for (int i = 0; i < count; i++) {
            if (!strcmp(out[i].name, ifa->ifa_name)) {
                iface = &out[i];
                break;
            }
        }
        if (!iface) {
            if (count >= max) {
                continue;
            }
            iface = &out[count++];
            memset(iface, 0, sizeof(*iface));
            snprintf(iface->name, sizeof(iface->name), "%s", ifa->ifa_name);
            iface->index4 = iface->index6 = if_nametoindex(ifa->ifa_name);
        }
        if (ifa->ifa_addr->sa_family == AF_INET) {
            uint32_t addr = ((struct sockaddr_in *) ifa->ifa_addr)->sin_addr.s_addr;
            if (!iface->ipv4 || (mdns_is_apipa(iface->ipv4) && !mdns_is_apipa(addr))) {
                iface->ipv4 = addr;
                iface->mask4 = ifa->ifa_netmask ?
                    ((struct sockaddr_in *) ifa->ifa_netmask)->sin_addr.s_addr : 0;
            }
        } else {
            struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *) ifa->ifa_addr;
            if (!iface->has_ipv6 && IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr)) {
                memcpy(iface->ipv6, &sin6->sin6_addr, 16);
                iface->has_ipv6 = 1;
            }
        }
    }
    freeifaddrs(ifaddr);

    /* Drop the ones without an address and the ones the rules leave out. */
    int kept = 0;
    for (int i = 0; i < count; i++) {
        if ((out[i].ipv4 || out[i].has_ipv6) && out[i].index4 &&
            !mdns_ifname_rejected(out[i].name, mdns_has_gateway(out[i].name), filter_set,
                                  mdns_iface_named(out[i].name, out[i].ipv4))) {
            out[kept++] = out[i];
        }
    }
    return kept;
}
#endif

static int mdns_iface_lists_equal(const mdns_iface_t *a, int na, const mdns_iface_t *b, int nb)
{
    if (na != nb) {
        return 0;
    }
    for (int i = 0; i < na; i++) {
        if (strcmp(a[i].name, b[i].name) || a[i].index4 != b[i].index4 ||
            a[i].index6 != b[i].index6 || a[i].ipv4 != b[i].ipv4 ||
            a[i].has_ipv6 != b[i].has_ipv6 || memcmp(a[i].ipv6, b[i].ipv6, 16)) {
            return 0;
        }
    }
    return 1;
}

/* ----------------------------------------------------------------- sockets */

static int mdns_open_socket(mdnsd_t *mdnsd, int family)
{
    int fd;
    int one = 1;
#ifdef WIN32
    DWORD on = 1;
    DWORD mttl = 255;
    DWORD loop = 1;
#else
    int on = 1;
    unsigned char mttl = 255;
    unsigned char loop = 1;
    unsigned int loop6 = 1;
#endif
    int ttl = 255;

    fd = (int) socket(family == FAM4 ? AF_INET : AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == -1) {
        return -SOCKET_GET_ERROR();
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, (const char *) &one, sizeof(one));
#endif

    if (family == FAM4) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(MDNS_PORT);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) == -1) {
            int error = SOCKET_GET_ERROR();
            CLOSESOCKET(fd);
            return -error;
        }
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char *) &mttl, sizeof(mttl));
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *) &loop, sizeof(loop));
        setsockopt(fd, IPPROTO_IP, IP_TTL, (const char *) &ttl, sizeof(ttl));
#ifdef IP_PKTINFO
        setsockopt(fd, IPPROTO_IP, IP_PKTINFO, (const char *) &on, sizeof(on));
#endif
    } else {
        struct sockaddr_in6 addr;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *) &one, sizeof(one));
        memset(&addr, 0, sizeof(addr));
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(MDNS_PORT);
        addr.sin6_addr = in6addr_any;
        if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) == -1) {
            int error = SOCKET_GET_ERROR();
            CLOSESOCKET(fd);
            return -error;
        }
        setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, (const char *) &ttl, sizeof(ttl));
        setsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, (const char *) &ttl, sizeof(ttl));
#ifdef WIN32
        setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, (const char *) &loop, sizeof(loop));
        setsockopt(fd, IPPROTO_IPV6, IPV6_PKTINFO, (const char *) &on, sizeof(on));
#else
        setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, (const char *) &loop6, sizeof(loop6));
#ifdef IPV6_RECVPKTINFO
        setsockopt(fd, IPPROTO_IPV6, IPV6_RECVPKTINFO, (const char *) &on, sizeof(on));
#endif
#endif
    }

#ifdef WIN32
    {
        GUID guid = WSAID_WSARECVMSG;
        DWORD bytes = 0;
        mdnsd->wsa_recvmsg[family] = NULL;
        if (WSAIoctl((SOCKET) fd, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid),
                     &mdnsd->wsa_recvmsg[family], sizeof(mdnsd->wsa_recvmsg[family]),
                     &bytes, NULL, NULL) != 0) {
            mdnsd->wsa_recvmsg[family] = NULL;
        }
    }
#else
    (void) mdnsd;
#endif
    return fd;
}

static int mdns_join(int fd, int family, const mdns_iface_t *iface)
{
    if (family == FAM4) {
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        inet_pton(AF_INET, MDNS_ADDR4, &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = iface->ipv4;
        if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *) &mreq, sizeof(mreq)) == -1) {
            return SOCKET_GET_ERROR();
        }
    } else {
        struct ipv6_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        inet_pton(AF_INET6, MDNS_ADDR6, &mreq.ipv6mr_multiaddr);
        mreq.ipv6mr_interface = iface->index6;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, (const char *) &mreq, sizeof(mreq)) == -1) {
            return SOCKET_GET_ERROR();
        }
    }
    return 0;
}

/* Does UXPLAY_MDNS_V4_SEND ask for the shared socket (the pre-2026-12-16 way)? */
static int mdns_v4_send_shared(void)
{
    const char *mode = getenv("UXPLAY_MDNS_V4_SEND");
    return mode && !strcmp(mode, "shared");
}

/* This interface's own IPv4 multicast socket: bound to its address and port 5353 (so the source
 * is that address and port, RFC 6762 section 6), IP_MULTICAST_IF set to that address once, TTL
 * 255, loopback on as on the shared socket. Not joined to the group, so it receives only unicast
 * sent to that address and port, which the thread answers like any query sent to us. Returns the
 * socket, or the negated socket error. */
static int mdns_open_send4(const mdns_iface_t *iface)
{
    struct sockaddr_in addr;
    struct in_addr ifaddr;
    int one = 1;
#ifdef WIN32
    DWORD mttl = 255;
    DWORD loop = 1;
    DWORD on = 1;
#else
    unsigned char mttl = 255;
    unsigned char loop = 1;
    int on = 1;
#endif
    int ttl = 255;
    int fd = (int) socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int error;

    if (fd == -1) {
        return -SOCKET_GET_ERROR();
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, (const char *) &one, sizeof(one));
#endif
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MDNS_PORT);
    addr.sin_addr.s_addr = iface->ipv4;
    ifaddr.s_addr = iface->ipv4;
    if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) == -1 ||
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (const char *) &ifaddr, sizeof(ifaddr)) != 0) {
        error = SOCKET_GET_ERROR();
        CLOSESOCKET(fd);
        return -(error ? error : 1);
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char *) &mttl, sizeof(mttl));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *) &loop, sizeof(loop));
    setsockopt(fd, IPPROTO_IP, IP_TTL, (const char *) &ttl, sizeof(ttl));
#ifdef IP_PKTINFO
    setsockopt(fd, IPPROTO_IP, IP_PKTINFO, (const char *) &on, sizeof(on));
#else
    (void) on;
#endif
    return fd;
}

static void mdns_close_sockets_locked(mdnsd_t *mdnsd)
{
    for (int family = FAM4; family <= FAM6; family++) {
        if (mdnsd->sock_fd[family] != -1) {
            CLOSESOCKET(mdnsd->sock_fd[family]);
            mdnsd->sock_fd[family] = -1;
        }
    }
    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        if (iface->send4_open) {
            CLOSESOCKET(iface->send4_fd);
            iface->send4_open = 0;
        }
    }
}

/* Open both sockets and join the group on every interface. Returns 0 when the
 * IPv4 or the IPv6 socket is open, else the negated socket error. */
static int mdns_open_sockets_locked(mdnsd_t *mdnsd, int quiet)
{
    int error = 0;

    mdns_close_sockets_locked(mdnsd);
    for (int family = FAM4; family <= FAM6; family++) {
        int fd = mdns_open_socket(mdnsd, family);
        if (fd < 0) {
            if (family == FAM4) {
                error = fd;
            }
            mdns_log("cannot open the %s socket on UDP port %d: error %d (%s)", mdns_family_name(family),
                     MDNS_PORT, -fd, SOCKET_ERROR_STRING(-fd));
            continue;
        }
        mdnsd->sock_fd[family] = fd;
    }

    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        char addr4[INET_ADDRSTRLEN] = "-";
        char addr6[INET6_ADDRSTRLEN] = "-";
        const char *state[2] = { "no address", "no address" };
        char state_buf[2][48];
        int joined_state;

        iface->open_error4 = 0;
        for (int family = FAM4; family <= FAM6; family++) {
            int has = family == FAM4 ? iface->ipv4 != 0 : iface->has_ipv6;
            iface->joined[family] = 0; /* send_error is 0 in a scanned list, or carried over */
            if (!has) {
                continue;
            }
            if (mdnsd->sock_fd[family] == -1) {
                state[family] = "no socket";
                if (family == FAM4) {
                    iface->open_error4 = error ? -error : 1;
                }
                continue;
            }
            int join_error = mdns_join(mdnsd->sock_fd[family], family, iface);
            if (join_error) {
                if (family == FAM4) {
                    iface->open_error4 = join_error;
                }
                snprintf(state_buf[family], sizeof(state_buf[family]), "join failed, error %d", join_error);
                state[family] = state_buf[family];
            } else {
                iface->joined[family] = 1;
                state[family] = "joined";
            }
        }
        if (iface->ipv4) {
            struct in_addr in;
            in.s_addr = iface->ipv4;
            inet_ntop(AF_INET, &in, addr4, sizeof(addr4));
        }
        if (iface->has_ipv6) {
            inet_ntop(AF_INET6, iface->ipv6, addr6, sizeof(addr6));
        }
        joined_state = (iface->joined[FAM4] ? MDNS_LOGGED_JOINED4 : 0) | (iface->joined[FAM6] ? MDNS_LOGGED_JOINED6 : 0);
        if (!quiet || (iface->ipv4 && !iface->joined[FAM4]) || (iface->has_ipv6 && !iface->joined[FAM6]) ||
            (iface->logged_state & (MDNS_LOGGED_JOINED4 | MDNS_LOGGED_JOINED6)) != joined_state) {
            mdns_log("interface \"%s\" (index %u): IPv4 %s %s, IPv6 %s %s", iface->name, iface->index4,
                     addr4, state[FAM4], addr6, state[FAM6]);
        }

        iface->send4_open = 0;
        if (iface->joined[FAM4]) {
            if (mdns_v4_send_shared()) {
                if (!quiet) {
                    mdns_log("IPv4 multicast on \"%s\" goes out the shared socket (UXPLAY_MDNS_V4_SEND=shared)",
                             iface->name);
                }
            } else {
                int fd = mdns_open_send4(iface);
                if (fd >= 0) {
                    iface->send4_fd = fd;
                    iface->send4_open = 1;
                    if (!quiet || !(iface->logged_state & MDNS_LOGGED_BOUND4)) {
                        mdns_log("IPv4 multicast on \"%s\" goes out from %s:%d (bound socket)", iface->name,
                                 addr4, MDNS_PORT);
                    }
                } else {
                    iface->open_error4 = -fd;
                    mdns_log("IPv4 multicast on \"%s\" cannot use a bound socket: error %d (%s); it goes out "
                             "the shared socket", iface->name, -fd, SOCKET_ERROR_STRING(-fd));
                }
            }
        }
        iface->logged_state = joined_state | (iface->send4_open ? MDNS_LOGGED_BOUND4 : 0);
    }
    if (!mdnsd->iface_count) {
        mdns_log("no usable network interface yet; checking again every %d s", MDNS_RESCAN_MS / 1000);
    }

    if (mdnsd->sock_fd[FAM4] == -1 && mdnsd->sock_fd[FAM6] == -1) {
        return error ? error : -1;
    }
    return 0;
}

/* Before a rebuilt list is opened: an interface with the same name and IPv4 address keeps its
 * forced-rescan back-off, its last logged send error (so a forced rescan does not log the same
 * failure again), what its lines last said (so a quiet rebuild logs only changes) and its mark,
 * which mdns_send4_remark settles once the new sockets are open. */
static void mdns_send4_carry(mdns_iface_t *ifaces, int count, const mdns_iface_t *old, int old_count)
{
    for (int i = 0; i < count; i++) {
        for (int j = 0; j < old_count; j++) {
            if (!strcmp(ifaces[i].name, old[j].name) && ifaces[i].ipv4 == old[j].ipv4) {
                ifaces[i].send4_streak = old[j].send4_streak;
                ifaces[i].send4_reopen_at = old[j].send4_reopen_at;
                ifaces[i].send4_reopens = old[j].send4_reopens;
                ifaces[i].send_error[FAM4] = old[j].send_error[FAM4];
                ifaces[i].logged_state = old[j].logged_state;
                ifaces[i].send4_reopen = old[j].send4_reopen; /* settled by mdns_send4_remark */
                break;
            }
        }
    }
}

/* After the sockets are opened (at start or in a rebuild): an interface with IPv4 that did not
 * join the group, or did not get its bound socket (unless UXPLAY_MDNS_V4_SEND=shared), is marked
 * (again), so it is retried on its own back-off rather than left so while the list looks
 * unchanged; a marked one that did get them has its mark cleared. Returns how many marked
 * interfaces came back. */
static int mdns_send4_remark(mdns_iface_t *ifaces, int count)
{
    int back = 0;

    for (int i = 0; i < count; i++) {
        if (ifaces[i].ipv4 && ifaces[i].open_error4) {
            ifaces[i].send4_reopen = ifaces[i].open_error4;
        } else if (ifaces[i].send4_reopen) {
            ifaces[i].send4_reopen = 0;
            back++;
        }
    }
    return back;
}

/* Rescan the interfaces; close and reopen every socket (joining the groups again) when the list
 * changed or MDNS_RESCAN_FORCE is set. The mdnsd thread only, before it snapshots the sockets for
 * select. */
static void mdns_rescan_locked(mdnsd_t *mdnsd, int how)
{
    mdns_iface_t scanned[MDNS_MAX_IFACES];
    mdns_iface_t old[MDNS_MAX_IFACES];
    int old_count = mdnsd->iface_count;
    int count = mdns_scan_ifaces(scanned, MDNS_MAX_IFACES);
    int same = mdns_iface_lists_equal(scanned, count, mdnsd->ifaces, mdnsd->iface_count);
    int back;

    if (same && !(how & MDNS_RESCAN_FORCE)) {
        return;
    }
    if (!same) {
        mdns_log("network interfaces changed");
    }
    memcpy(old, mdnsd->ifaces, sizeof(old[0]) * (size_t) old_count);
    mdns_close_sockets_locked(mdnsd); /* the old list's per-interface sockets go with it */
    memcpy(mdnsd->ifaces, scanned, sizeof(scanned[0]) * (size_t) count);
    mdnsd->iface_count = count;
    mdns_send4_carry(mdnsd->ifaces, count, old, old_count);
    mdns_open_sockets_locked(mdnsd, same && (how & MDNS_RESCAN_QUIET));
    back = mdns_send4_remark(mdnsd->ifaces, count);
    /* A forced rebuild announces only if a marked interface came back: one that fails for good
     * does not announce on every retry. */
    if (!same || ((how & MDNS_RESCAN_ANNOUNCE) && back)) {
        mdns_schedule_announce_locked(mdnsd);
    }
}

/* Is this forced rescan, the streak-th in a row for an interface, one to log? */
static int mdns_send4_reopen_logged(int streak)
{
    return streak == 1 || streak % MDNS_REOPEN_LOG_EVERY == 0;
}

/* Before the thread's rescan: does an interface that a failed send or a failed open marked
 * (mdns_send4_failed_locked, mdns_send4_remark) have its back-off run out? Then the rescan is
 * forced, even when the list looks unchanged (a flap that DHCP answered with the same address),
 * so the bound send socket is reopened and the
 * shared socket joins the group again. Counts it per interface and logs it (the first in a row
 * and every 10th, with the send counters, which a rebuild does not reset). Returns the
 * mdns_rescan_locked flags; 0 when nothing is due. */
static int mdns_send4_rescan_flags_locked(mdnsd_t *mdnsd, uint64_t now)
{
    int how = 0;
    int logged = 0;

    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        const mdns_counter_t *c = &mdnsd->stats[FAM4].mcast;
        char addr4[INET_ADDRSTRLEN] = "?";
        struct in_addr in;
        uint64_t next_wait;

        if (!iface->send4_reopen || now < mdns_send4_due(iface)) {
            continue;
        }
        how |= MDNS_RESCAN_FORCE;
        iface->send4_streak++;
        iface->send4_reopen_at = now;
        iface->send4_reopens++;
        if (!mdns_send4_reopen_logged(iface->send4_streak)) {
            continue;
        }
        logged = 1;
        in.s_addr = iface->ipv4;
        inet_ntop(AF_INET, &in, addr4, sizeof(addr4));
        next_wait = mdns_send4_due(iface) - now;
        mdns_log("reopen IPv4 \"%s\" from %s:%d: error %d (%s); reopening all sockets, %d in a row, "
                 "%lu in all, next no sooner than %d s; multicast sent %lu, ok %lu, failed %lu",
                 iface->name, addr4, MDNS_PORT, iface->send4_reopen, SOCKET_ERROR_STRING(iface->send4_reopen),
                 iface->send4_streak, iface->send4_reopens, (int) (next_wait / 1000), c->sent, c->ok,
                 c->failed);
    }
    if (!how) {
        return 0;
    }
    if (!logged) {
        how |= MDNS_RESCAN_QUIET;
    }
    if (!mdnsd->send4_forced_at || now - mdnsd->send4_forced_at >= MDNS_REOPEN_ANNOUNCE_MS) {
        how |= MDNS_RESCAN_ANNOUNCE; /* RFC 6762 section 8.3, but not on every retry */
    }
    mdnsd->send4_forced_at = now;
    return how;
}

/* After the rescan: bring next_rescan forward to the end of the back-off of any interface still
 * marked (one whose back-off had not run out when nothing forced a rebuild). */
static void mdns_send4_schedule_locked(mdnsd_t *mdnsd)
{
    for (int i = 0; i < mdnsd->iface_count; i++) {
        if (mdnsd->ifaces[i].send4_reopen) {
            uint64_t due = mdns_send4_due(&mdnsd->ifaces[i]);
            if (due < mdnsd->next_rescan) {
                mdnsd->next_rescan = due;
            }
        }
    }
}

/* ------------------------------------------------------------------- input */

typedef struct {
    struct sockaddr_storage from;
    socklen_t from_len;
    unsigned int ifindex;     /* 0: unknown */
    int dst_known;
    int dst_multicast;
} mdns_recv_info_t;

static int mdns_recv(mdnsd_t *mdnsd, int fd, int family, unsigned char *buffer, size_t buffer_len,
                     mdns_recv_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->from_len = sizeof(info->from);

#ifdef WIN32
    if (mdnsd->wsa_recvmsg[family]) {
        WSAMSG msg;
        WSABUF buf;
        DWORD received = 0;
        union {
            WSACMSGHDR align;
            char bytes[256];
        } control;

        memset(&msg, 0, sizeof(msg));
        buf.buf = (char *) buffer;
        buf.len = (ULONG) buffer_len;
        msg.name = (LPSOCKADDR) &info->from;
        msg.namelen = info->from_len;
        msg.lpBuffers = &buf;
        msg.dwBufferCount = 1;
        msg.Control.buf = control.bytes;
        msg.Control.len = sizeof(control.bytes);
        if (mdnsd->wsa_recvmsg[family]((SOCKET) fd, &msg, &received, NULL, NULL) != 0) {
            return -1;
        }
        info->from_len = msg.namelen;
        for (WSACMSGHDR *cmsg = WSA_CMSG_FIRSTHDR(&msg); cmsg; cmsg = WSA_CMSG_NXTHDR(&msg, cmsg)) {
            if (family == FAM4 && cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO) {
                IN_PKTINFO *pi = (IN_PKTINFO *) WSA_CMSG_DATA(cmsg);
                info->ifindex = pi->ipi_ifindex;
                info->dst_known = 1;
                info->dst_multicast = (ntohl(pi->ipi_addr.s_addr) & 0xf0000000u) == 0xe0000000u;
            } else if (family == FAM6 && cmsg->cmsg_level == IPPROTO_IPV6 && cmsg->cmsg_type == IPV6_PKTINFO) {
                IN6_PKTINFO *pi = (IN6_PKTINFO *) WSA_CMSG_DATA(cmsg);
                info->ifindex = pi->ipi6_ifindex;
                info->dst_known = 1;
                info->dst_multicast = pi->ipi6_addr.s6_addr[0] == 0xff;
            }
        }
        return (int) received;
    }
    return (int) recvfrom(fd, (char *) buffer, (int) buffer_len, 0,
                          (struct sockaddr *) &info->from, &info->from_len);
#else
    struct msghdr msg;
    struct iovec iov;
    (void) mdnsd;
    union {
        struct cmsghdr align;
        char bytes[256];
    } control;
    ssize_t received;

    memset(&msg, 0, sizeof(msg));
    iov.iov_base = buffer;
    iov.iov_len = buffer_len;
    msg.msg_name = &info->from;
    msg.msg_namelen = info->from_len;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.bytes;
    msg.msg_controllen = sizeof(control.bytes);
    received = recvmsg(fd, &msg, 0);
    if (received < 0) {
        return -1;
    }
    info->from_len = msg.msg_namelen;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
#ifdef IP_PKTINFO
        if (family == FAM4 && cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO) {
            struct in_pktinfo pi;
            memcpy(&pi, CMSG_DATA(cmsg), sizeof(pi));
            info->ifindex = (unsigned int) pi.ipi_ifindex;
            info->dst_known = 1;
            info->dst_multicast = (ntohl(pi.ipi_addr.s_addr) & 0xf0000000u) == 0xe0000000u;
        }
#endif
#ifdef IPV6_PKTINFO
        if (family == FAM6 && cmsg->cmsg_level == IPPROTO_IPV6 && cmsg->cmsg_type == IPV6_PKTINFO) {
            struct in6_pktinfo pi;
            memcpy(&pi, CMSG_DATA(cmsg), sizeof(pi));
            info->ifindex = (unsigned int) pi.ipi6_ifindex;
            info->dst_known = 1;
            info->dst_multicast = pi.ipi6_addr.s6_addr[0] == 0xff;
        }
#endif
    }
    return (int) received;
#endif
}

/* The interface a packet came in on: by IP_PKTINFO, else by the sender's
 * subnet (IPv4) or scope id (IPv6), else the only interface there is. */
static mdns_iface_t *mdns_find_iface(mdnsd_t *mdnsd, int family, const mdns_recv_info_t *info)
{
    mdns_iface_t *only = NULL;
    int candidates = 0;

    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        if (!iface->joined[family]) {
            continue;
        }
        candidates++;
        only = iface;
        if (info->ifindex && info->ifindex == (family == FAM4 ? iface->index4 : iface->index6)) {
            return iface;
        }
    }
    /* An index we do not know (an interface left out, or loopback for a
     * query from this host): match the sender's subnet, never "the only one". */
    for (int i = 0; i < mdnsd->iface_count; i++) {
        mdns_iface_t *iface = &mdnsd->ifaces[i];
        if (!iface->joined[family]) {
            continue;
        }
        if (family == FAM4) {
            uint32_t src = ((const struct sockaddr_in *) &info->from)->sin_addr.s_addr;
            if (iface->mask4 && (src & iface->mask4) == (iface->ipv4 & iface->mask4)) {
                return iface;
            }
        } else {
            const struct sockaddr_in6 *src = (const struct sockaddr_in6 *) &info->from;
            if (src->sin6_scope_id && src->sin6_scope_id == iface->index6) {
                return iface;
            }
        }
    }
    return (!info->ifindex && candidates == 1) ? only : NULL;
}

static unsigned short mdns_from_port(int family, const mdns_recv_info_t *info)
{
    if (family == FAM4) {
        return ntohs(((const struct sockaddr_in *) &info->from)->sin_port);
    }
    return ntohs(((const struct sockaddr_in6 *) &info->from)->sin6_port);
}

static int mdns_type_matches(uint16_t qtype, uint16_t type)
{
    return qtype == type || qtype == DNS_TYPE_ANY;
}

static void mdns_answer_question(const mdnsd_t *mdnsd, const mdns_name_t *name, uint16_t qtype,
                                 const mdns_iface_t *iface, int family,
                                 unsigned int *answers, unsigned int *additional)
{
    const int enum_rec[2] = { REC_ENUM_AP, REC_ENUM_RAOP };
    const int ptr_rec[2] = { REC_PTR_AP, REC_PTR_RAOP };
    const int srv_rec[2] = { REC_SRV_AP, REC_SRV_RAOP };
    const int txt_rec[2] = { REC_TXT_AP, REC_TXT_RAOP };
    const int nsec_rec[2] = { REC_NSEC_AP, REC_NSEC_RAOP };

    for (int slot = 0; slot < 2; slot++) {
        if (!mdns_slot_service(mdnsd, slot)->registered) {
            continue;
        }
        if (mdns_name_equal(name, &mdnsd->services_enum) && mdns_type_matches(qtype, DNS_TYPE_PTR)) {
            *answers |= REC_BIT(enum_rec[slot]);
        }
        if (mdns_name_equal(name, &mdnsd->type_name[slot]) && mdns_type_matches(qtype, DNS_TYPE_PTR)) {
            /* RFC 6763 section 12.1, plus both address families and the NSECs (RFC 6762 6.1). */
            *answers |= REC_BIT(ptr_rec[slot]);
            *additional |= REC_BIT(srv_rec[slot]) | REC_BIT(txt_rec[slot]) |
                           mdns_instance_nsec(slot) | mdns_host_records(iface);
        }
        if (mdns_name_equal(name, &mdnsd->instance_name[slot])) {
            if (mdns_type_matches(qtype, DNS_TYPE_SRV)) {
                *answers |= REC_BIT(srv_rec[slot]);
            }
            if (mdns_type_matches(qtype, DNS_TYPE_TXT)) {
                *answers |= REC_BIT(txt_rec[slot]);
            }
            if (qtype != DNS_TYPE_SRV && qtype != DNS_TYPE_TXT && qtype != DNS_TYPE_ANY) {
                *answers |= REC_BIT(nsec_rec[slot]);
            }
            /* Any answer about the instance: the host's addresses, both families, and the NSECs. */
            *additional |= mdns_instance_nsec(slot) | mdns_host_records(iface);
        }
    }

    if (iface && mdns_name_equal(name, &mdnsd->host)) {
        if (mdns_type_matches(qtype, DNS_TYPE_A) && iface->ipv4) {
            *answers |= REC_BIT(REC_A);
        }
        if (mdns_type_matches(qtype, DNS_TYPE_AAAA) && iface->has_ipv6) {
            *answers |= REC_BIT(REC_AAAA);
        }
        if ((qtype == DNS_TYPE_A && !iface->ipv4) || (qtype == DNS_TYPE_AAAA && !iface->has_ipv6) ||
            (qtype != DNS_TYPE_A && qtype != DNS_TYPE_AAAA && qtype != DNS_TYPE_ANY)) {
            *answers |= REC_BIT(REC_NSEC_HOST);
        }
        /* The other family's address and the NSEC, whichever family asked. */
        *additional |= mdns_host_records(iface);
    }
    (void) family;
}

/* Known-answer suppression (RFC 6762 7.1) for the shared PTR records. */
static unsigned int mdns_known_answers(const mdnsd_t *mdnsd, const unsigned char *bytes,
                                       size_t length, size_t offset, uint16_t ancount)
{
    unsigned int known = 0;

    for (uint16_t i = 0; i < ancount; i++) {
        mdns_name_t owner;
        mdns_name_t target;
        uint16_t type;
        uint32_t ttl;
        uint16_t rdlength;
        size_t rdata;

        if (mdns_read_name(bytes, length, &offset, &owner) || offset + 10 > length) {
            break;
        }
        type = mdns_read_u16(bytes + offset);
        ttl = mdns_read_u32(bytes + offset + 4);
        rdlength = mdns_read_u16(bytes + offset + 8);
        offset += 10;
        rdata = offset;
        if (offset + rdlength > length) {
            break;
        }
        offset += rdlength;
        if (type != DNS_TYPE_PTR || ttl < MDNSD_TTL_SERVICE / 2 ||
            mdns_read_name(bytes, length, &rdata, &target)) {
            continue;
        }
        for (int slot = 0; slot < 2; slot++) {
            if (mdns_name_equal(&owner, &mdnsd->services_enum) &&
                mdns_name_equal(&target, &mdnsd->type_name[slot])) {
                known |= REC_BIT(slot == 0 ? REC_ENUM_AP : REC_ENUM_RAOP);
            }
            if (mdns_name_equal(&owner, &mdnsd->type_name[slot]) &&
                mdns_name_equal(&target, &mdnsd->instance_name[slot])) {
                known |= REC_BIT(slot == 0 ? REC_PTR_AP : REC_PTR_RAOP);
            }
        }
    }
    return known;
}

static void mdns_handle_packet(mdnsd_t *mdnsd, int family, const unsigned char *bytes,
                               size_t length, const mdns_recv_info_t *info)
{
    uint16_t id, flags, qdcount, ancount;
    size_t offset = 12;
    unsigned int answers = 0;
    unsigned int additional = 0;
    int any_qm = 0;
    int on_link;
    unsigned short from_port;
    mdns_iface_t *iface;
    uint64_t now;

    if (length < 12) {
        return;
    }
    id = mdns_read_u16(bytes);
    flags = mdns_read_u16(bytes + 2);
    qdcount = mdns_read_u16(bytes + 4);
    ancount = mdns_read_u16(bytes + 6);
    if ((flags & DNS_FLAG_RESPONSE) || (flags & DNS_OPCODE_MASK) || !qdcount) {
        return;
    }

    iface = mdns_find_iface(mdnsd, family, info);
    if (!iface) {
        return;
    }
    from_port = mdns_from_port(family, info);

    for (uint16_t i = 0; i < qdcount; i++) {
        mdns_name_t name;
        uint16_t qtype, qclass;
        unsigned int before = answers;

        if (mdns_read_name(bytes, length, &offset, &name) || offset + 4 > length) {
            return;
        }
        qtype = mdns_read_u16(bytes + offset);
        qclass = mdns_read_u16(bytes + offset + 2);
        offset += 4;
        if ((qclass & 0x7fff) != DNS_CLASS_IN && (qclass & 0x7fff) != DNS_CLASS_ANY) {
            continue;
        }
        mdns_answer_question(mdnsd, &name, qtype, iface, family, &answers, &additional);
        if (answers != before && !(qclass & DNS_UNICAST_RESPONSE)) {
            any_qm = 1;
        }
    }
    if (!answers) {
        return;
    }

    on_link = mdns_source_on_link(family, iface, (const struct sockaddr *) &info->from);

    if (from_port != MDNS_PORT) {
        /* Legacy unicast (RFC 6762 6.7): a plain DNS resolver. Answer it alone,
         * and only on-link (RFC 6762 11). */
        if (!on_link) {
            return;
        }
        mdns_emit(mdnsd, iface, family, SEND_LEGACY, (const struct sockaddr *) &info->from,
                  info->from_len, answers, additional, 0, id, bytes + 12, offset - 12, qdcount);
        return;
    }

    answers &= ~mdns_known_answers(mdnsd, bytes, length, offset, ancount);
    if (!answers) {
        return;
    }

    if (info->dst_known && !info->dst_multicast) {
        /* A query sent to our own address (RFC 6762 5.5): answer by unicast,
         * on-link only. */
        if (!on_link) {
            return;
        }
        mdns_emit(mdnsd, iface, family, SEND_UNICAST, (const struct sockaddr *) &info->from,
                  info->from_len, answers, additional, 0, 0, NULL, 0, 0);
        return;
    }

    now = mdns_now_ms();
    if (!on_link) {
        /* QU from off-link: no unicast; the rate-limited multicast below. */
        any_qm = 1;
    }
    if (!any_qm) {
        /* Every question asked for a unicast reply (QU, RFC 6762 5.4). */
        unsigned int stale = 0;
        mdns_emit(mdnsd, iface, family, SEND_UNICAST, (const struct sockaddr *) &info->from,
                  info->from_len, answers, additional, 0, 0, NULL, 0, 0);
        for (int rec = 0; rec < REC_COUNT; rec++) {
            uint64_t quarter = (uint64_t) mdns_record_ttl(rec) * 250u;
            if ((answers & REC_BIT(rec)) && now - iface->last_multicast[family][rec] > quarter) {
                stale |= REC_BIT(rec);
            }
        }
        if (!stale) {
            return;
        }
        answers = stale;
    } else {
        /* Multicast, at most once a second per record (RFC 6762 6). */
        int unicast_copy = on_link;
        if (unicast_copy) {
            /* A QM question from an on-link querier on port 5353 also gets its answer by
             * unicast, before the rate limit. This helps queriers that take any on-link
             * unicast answer. It does NOT help Apple devices: mDNSResponder keeps a unicast
             * answer only within 2 s of its own QU query for that record (mDNS.c,
             * ExpectingUnicastResponseForRecord), and its retries and cache refreshes are
             * QM. Apple devices need the multicast answer below. */
            mdns_emit(mdnsd, iface, family, SEND_UNICAST, (const struct sockaddr *) &info->from,
                      info->from_len, answers, additional, 0, 0, NULL, 0, 0);
        }
        for (int rec = 0; rec < REC_COUNT; rec++) {
            /* Per record (RFC 6762 section 6): an answer multicast for one record never
             * holds back a different record asked for in the next second. */
            if ((answers & REC_BIT(rec)) && iface->last_multicast[family][rec] &&
                now - iface->last_multicast[family][rec] < MDNS_RATE_LIMIT_MS) {
                answers &= ~REC_BIT(rec);
            }
        }
        if (!answers) {
            return;
        }
    }
    mdns_emit(mdnsd, iface, family, SEND_MULTICAST, NULL, 0, answers, additional, 0, 0, NULL, 0, 0);
}

/* ------------------------------------------------------------------ thread */

static void mdns_sleep_ms(unsigned int ms)
{
#ifdef WIN32
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long) (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* Is fd still the bound IPv4 socket of one of our interfaces? */
static int mdns_is_send4_fd(const mdnsd_t *mdnsd, int fd)
{
    for (int i = 0; i < mdnsd->iface_count; i++) {
        if (mdnsd->ifaces[i].send4_open && mdnsd->ifaces[i].send4_fd == fd) {
            return 1;
        }
    }
    return 0;
}

static THREAD_RETVAL mdns_thread(void *arg)
{
    mdnsd_t *mdnsd = arg;
    unsigned char buffer[MDNS_RECV_MAX];

    for (;;) {
        fd_set rfds;
        struct timeval tv;
        int fds[2];
        int send4[MDNS_MAX_IFACES];
        int send4_count = 0;
        int max_fd = -1;
        int ret;
        uint64_t now;

        MUTEX_LOCK(mdnsd->mutex);
        if (!mdnsd->running) {
            MUTEX_UNLOCK(mdnsd->mutex);
            break;
        }
        now = mdns_now_ms();
        if (now >= mdnsd->next_rescan) {
            mdns_rescan_locked(mdnsd, mdns_send4_rescan_flags_locked(mdnsd, now));
            mdnsd->next_rescan = now + MDNS_RESCAN_MS;
            mdns_send4_schedule_locked(mdnsd); /* may bring it forward again */
        }
        if (now >= mdnsd->next_reannounce) {
            mdns_schedule_announce_locked(mdnsd);
            mdnsd->announce_left = 1;
        }
        if (mdnsd->announce_left > 0 && now >= mdnsd->next_announce) {
            mdns_announce_all_locked(mdnsd);
            mdnsd->announce_left--;
            mdnsd->next_announce = now + (uint64_t) mdnsd->announce_interval;
            mdnsd->announce_interval *= 2;
        }
        if (now >= mdnsd->next_stats) {
            mdns_log_stats_locked(mdnsd);
            mdnsd->next_stats = now + MDNS_STATS_MS;
        }
        fds[FAM4] = mdnsd->sock_fd[FAM4];
        fds[FAM6] = mdnsd->sock_fd[FAM6];
        for (int i = 0; i < mdnsd->iface_count; i++) {
            if (mdnsd->ifaces[i].send4_open) {
                send4[send4_count++] = mdnsd->ifaces[i].send4_fd;
            }
        }
        MUTEX_UNLOCK(mdnsd->mutex);

        if (fds[FAM4] == -1 && fds[FAM6] == -1 && !send4_count) {
            mdns_sleep_ms(250);
            continue;
        }
        FD_ZERO(&rfds);
        for (int family = FAM4; family <= FAM6; family++) {
            if (fds[family] != -1) {
                FD_SET(fds[family], &rfds);
                if (fds[family] > max_fd) {
                    max_fd = fds[family];
                }
            }
        }
        for (int i = 0; i < send4_count; i++) {
            FD_SET(send4[i], &rfds);
            if (send4[i] > max_fd) {
                max_fd = send4[i];
            }
        }
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        ret = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (ret <= 0) {
            continue;
        }
        for (int family = FAM4; family <= FAM6; family++) {
            mdns_recv_info_t info;
            int received;
            if (fds[family] == -1 || !FD_ISSET(fds[family], &rfds)) {
                continue;
            }
            MUTEX_LOCK(mdnsd->mutex);
            if (mdnsd->running && mdnsd->sock_fd[family] == fds[family]) {
                received = mdns_recv(mdnsd, fds[family], family, buffer, sizeof(buffer), &info);
                if (received > 0) {
                    mdns_handle_packet(mdnsd, family, buffer, (size_t) received, &info);
                }
            }
            MUTEX_UNLOCK(mdnsd->mutex);
        }
        for (int i = 0; i < send4_count; i++) {
            mdns_recv_info_t info;
            int received;
            if (!FD_ISSET(send4[i], &rfds)) {
                continue;
            }
            MUTEX_LOCK(mdnsd->mutex);
            if (mdnsd->running && mdns_is_send4_fd(mdnsd, send4[i])) {
                /* Unicast to this interface's address and port 5353 lands here (the more
                 * specific bind wins): answer it as a query sent to us. A multicast copy, if the
                 * stack delivers one, is left to the shared socket, which joined the group. */
                received = mdns_recv(mdnsd, send4[i], FAM4, buffer, sizeof(buffer), &info);
                if (received > 0 && !(info.dst_known && info.dst_multicast)) {
                    mdns_handle_packet(mdnsd, FAM4, buffer, (size_t) received, &info);
                }
            }
            MUTEX_UNLOCK(mdnsd->mutex);
        }
    }

    return NULL;
}

/* -------------------------------------------------------------------- API */

int mdnsd_txt_add(mdnsd_txt_t *txt, const char *key, const char *value)
{
    char item[256];
    int length = snprintf(item, sizeof(item), "%s=%s", key, value ? value : "");

    if (length < 0 || length > 255 ||
        txt->length + length + 1 > (int) sizeof(txt->bytes)) {
        return -1;
    }

    txt->bytes[txt->length++] = (unsigned char) length;
    memcpy(txt->bytes + txt->length, item, (size_t) length);
    txt->length += length;
    return 0;
}

mdnsd_t *mdnsd_init(const char *host_name)
{
    mdnsd_t *mdnsd = calloc(1, sizeof(*mdnsd));
    size_t length;

    if (!mdnsd) {
        return NULL;
    }
    if (!host_name || !*host_name) {
        host_name = "UxPlay.local";
    }
    length = strcspn(host_name, ".");
    if (length > MDNSD_MAX_LABEL) {
        length = MDNSD_MAX_LABEL;
    }
    memcpy(mdnsd->host_label, host_name, length);
    mdnsd->host_label[length] = '\0';
    if (mdns_name_make(&mdnsd->host, mdnsd->host_label, "local") ||
        mdns_name_make(&mdnsd->services_enum, NULL, "_services._dns-sd._udp.local")) {
        free(mdnsd);
        return NULL;
    }
    mdnsd->sock_fd[FAM4] = -1;
    mdnsd->sock_fd[FAM6] = -1;
    MUTEX_CREATE(mdnsd->mutex);
    return mdnsd;
}

void mdnsd_destroy(mdnsd_t *mdnsd)
{
    if (!mdnsd) {
        return;
    }

    mdnsd_stop(mdnsd);
    MUTEX_DESTROY(mdnsd->mutex);
    free(mdnsd);
}

int mdnsd_start(mdnsd_t *mdnsd)
{
    int ret;

    if (!mdnsd) {
        return -1;
    }

    MUTEX_LOCK(mdnsd->mutex);
    if (mdnsd->running) {
        MUTEX_UNLOCK(mdnsd->mutex);
        return 0;
    }

    mdns_log("host name %s.local", mdnsd->host_label);
    mdnsd->iface_count = mdns_scan_ifaces(mdnsd->ifaces, MDNS_MAX_IFACES);
    ret = mdns_open_sockets_locked(mdnsd, 0);
    if (ret) {
        mdns_close_sockets_locked(mdnsd);
        MUTEX_UNLOCK(mdnsd->mutex);
        return ret;
    }
    mdnsd->next_rescan = mdns_now_ms() + MDNS_RESCAN_MS;
    mdnsd->next_stats = mdns_now_ms() + MDNS_STATS_FIRST_MS;
    memset(mdnsd->stats, 0, sizeof(mdnsd->stats));
    mdnsd->send4_forced_at = 0;
    mdns_send4_remark(mdnsd->ifaces, mdnsd->iface_count); /* a failed bind or join at start is retried */
    mdns_send4_schedule_locked(mdnsd);
    mdns_schedule_announce_locked(mdnsd);
    mdnsd->announce_left = 0; /* mdnsd_announce starts the burst */

    mdnsd->running = 1;
    THREAD_CREATE(mdnsd->thread, mdns_thread, mdnsd);
    if (!mdnsd->thread) {
        mdns_close_sockets_locked(mdnsd);
        mdnsd->running = 0;
        MUTEX_UNLOCK(mdnsd->mutex);
        return -1;
    }

    MUTEX_UNLOCK(mdnsd->mutex);
    return 0;
}

void mdnsd_stop(mdnsd_t *mdnsd)
{
    thread_handle_t thread = 0;

    if (!mdnsd) {
        return;
    }

    MUTEX_LOCK(mdnsd->mutex);
    if (mdnsd->running) {
        mdnsd->running = 0;
        thread = mdnsd->thread;
        mdnsd->thread = 0;
    }
    MUTEX_UNLOCK(mdnsd->mutex);

    if (thread) {
        THREAD_JOIN(thread);
    }

    MUTEX_LOCK(mdnsd->mutex);
    mdns_close_sockets_locked(mdnsd);
    MUTEX_UNLOCK(mdnsd->mutex);
}

void mdnsd_set_services(mdnsd_t *mdnsd, const mdnsd_service_t *airplay,
                        const mdnsd_service_t *raop)
{
    const mdnsd_service_t *services[2] = { airplay, raop };

    if (!mdnsd) {
        return;
    }

    MUTEX_LOCK(mdnsd->mutex);
    for (int slot = 0; slot < 2; slot++) {
        mdnsd_service_t *dst = slot == 0 ? &mdnsd->airplay : &mdnsd->raop;
        if (services[slot]) {
            *dst = *services[slot];
            if (mdns_name_make(&mdnsd->type_name[slot], NULL, dst->type) ||
                mdns_name_make(&mdnsd->instance_name[slot], dst->instance, dst->type)) {
                dst->registered = 0;
            }
        } else {
            memset(dst, 0, sizeof(*dst));
        }
    }
    MUTEX_UNLOCK(mdnsd->mutex);
}

void mdnsd_announce(mdnsd_t *mdnsd, uint32_t ttl)
{
    (void) ttl;
    if (!mdnsd) {
        return;
    }

    MUTEX_LOCK(mdnsd->mutex);
    mdns_schedule_announce_locked(mdnsd);
    mdns_announce_all_locked(mdnsd);
    mdnsd->announce_left = MDNS_ANNOUNCE_COUNT - 1;
    mdnsd->next_announce = mdns_now_ms() + 1000;
    mdnsd->announce_interval = 2000;
    MUTEX_UNLOCK(mdnsd->mutex);
}

void mdnsd_goodbye(mdnsd_t *mdnsd, const mdnsd_service_t *service)
{
    int slot;
    unsigned int records;

    if (!mdnsd || !service) {
        return;
    }

    MUTEX_LOCK(mdnsd->mutex);
    slot = !strcmp(service->type, mdnsd->raop.type) && strcmp(service->type, mdnsd->airplay.type) ? 1 : 0;
    if (mdns_slot_service(mdnsd, slot)->registered) {
        /* The instance's NSEC goes too (TTL 0), so no cache keeps saying it has SRV and TXT. */
        records = slot == 0 ?
            REC_BIT(REC_PTR_AP) | REC_BIT(REC_SRV_AP) | REC_BIT(REC_TXT_AP) | REC_BIT(REC_NSEC_AP) :
            REC_BIT(REC_PTR_RAOP) | REC_BIT(REC_SRV_RAOP) | REC_BIT(REC_TXT_RAOP) | REC_BIT(REC_NSEC_RAOP);
        for (int i = 0; i < mdnsd->iface_count; i++) {
            for (int family = FAM4; family <= FAM6; family++) {
                if (mdnsd->ifaces[i].joined[family]) {
                    mdns_emit(mdnsd, &mdnsd->ifaces[i], family, SEND_MULTICAST, NULL, 0,
                              records, 0, 1, 0, NULL, 0, 0);
                }
            }
        }
    }
    MUTEX_UNLOCK(mdnsd->mutex);
}
