/**
 * Unit tests for lib/mdnsd (Vox Audio Visual, 2026-12-15). Not part of the uxplay build; the
 * vox-windows CI workflow compiles and runs it. It includes mdnsd.c to reach its static functions.
 *
 *   cc -I lib -I lib/mdnsd lib/mdnsd/test/mdnsd_test.c -o mdnsd_test -lpthread        (POSIX)
 *   gcc -I lib -I lib/mdnsd lib/mdnsd/test/mdnsd_test.c lib/compat.c -o mdnsd_test.exe -lws2_32 -liphlpapi
 *
 * Covers: the on-link rule for unicast replies (RFC 6762 section 11), including a full legacy
 * query through mdns_handle_packet over loopback; instance names with a space and an '@' in the
 * PTR target and the SRV and TXT owners (RFC 6763 4.1), and the cache-flush bit; the Windows adapter rules (VPN, host-side
 * virtual switches, no default gateway, UXPLAY_MDNS_IF); the POSIX interface-name rules; the
 * per-record multicast rate limit; IPv4 multicast through the interface's own bound socket, the
 * send counters and the "stats" line (2026-12-16); a send error on a bound socket forces a full
 * rescan, with a per-interface back-off, a log throttle and an announce gate; a rebuild that
 * fails is retried, and so is a bind or join that fails at start (2026-12-16); every answer about
 * the instance or the host carries A, AAAA and the NSECs on either family, the NSEC encoding, and
 * a full SRV+TXT reply through mdns_handle_packet (2026-12-17).
 */
#include "../mdnsd.c"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s\n", what); } \
                               else { printf("ok:   %s\n", what); } } while (0)

static void set_filter(const char *value)
{
#ifdef WIN32
    _putenv_s("UXPLAY_MDNS_IF", value ? value : "");
#else
    if (value) setenv("UXPLAY_MDNS_IF", value, 1); else unsetenv("UXPLAY_MDNS_IF");
#endif
}

static struct sockaddr_in v4(const char *ip, unsigned short port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static mdns_iface_t iface4(const char *ip, const char *mask, unsigned int index)
{
    mdns_iface_t i;
    struct in_addr a;
    memset(&i, 0, sizeof(i));
    snprintf(i.name, sizeof(i.name), "test%u", index);
    inet_pton(AF_INET, ip, &a);
    i.ipv4 = a.s_addr;
    inet_pton(AF_INET, mask, &a);
    i.mask4 = a.s_addr;
    i.index4 = i.index6 = index;
    i.joined[FAM4] = 1;
    return i;
}

static void test_on_link(void)
{
    mdns_iface_t i = iface4("10.10.30.175", "255.255.255.0", 7);
    struct sockaddr_in in_subnet = v4("10.10.30.152", 5353);
    struct sockaddr_in off_subnet = v4("203.0.113.9", 5353);
    struct sockaddr_in6 ll, ll_other, global;

    CHECK(mdns_source_on_link(FAM4, &i, (struct sockaddr *) &in_subnet), "IPv4 sender in the interface's subnet is on-link");
    CHECK(!mdns_source_on_link(FAM4, &i, (struct sockaddr *) &off_subnet), "IPv4 sender outside the subnet is off-link");
    i.mask4 = 0;
    CHECK(!mdns_source_on_link(FAM4, &i, (struct sockaddr *) &in_subnet), "IPv4 with an unknown netmask is never on-link");

    memset(&ll, 0, sizeof(ll));
    ll.sin6_family = AF_INET6;
    inet_pton(AF_INET6, "fe80::1234", &ll.sin6_addr);
    ll.sin6_scope_id = 7;
    ll_other = ll;
    ll_other.sin6_scope_id = 9;
    global = ll;
    inet_pton(AF_INET6, "2001:db8::5", &global.sin6_addr);
    CHECK(mdns_source_on_link(FAM6, &i, (struct sockaddr *) &ll), "IPv6 link-local sender with this interface's scope is on-link");
    CHECK(!mdns_source_on_link(FAM6, &i, (struct sockaddr *) &ll_other), "IPv6 link-local sender with another scope is off-link");
    CHECK(!mdns_source_on_link(FAM6, &i, (struct sockaddr *) &global), "IPv6 global sender is off-link");
}

static void test_adapters(void)
{
    set_filter(NULL);
    CHECK(!mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet", 1, 0, 0), "wired NIC with a gateway is used");
    CHECK(mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet 2", 0, 0, 0), "NIC with no gateway is left out");
    CHECK(!mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet 2", 0, 1, 1), "NIC with no gateway is used when UXPLAY_MDNS_IF names it");
    CHECK(mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet", 1, 1, 0), "UXPLAY_MDNS_IF set: an adapter it does not name is left out");
    CHECK(!mdns_adapter_rejected(L"Microsoft Hyper-V Network Adapter", L"Ethernet 3", 1, 0, 0), "a VM's own Hyper-V NIC is used");
    CHECK(mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (WSL)", 1, 0, 0), "host-side Hyper-V switch is left out");
    CHECK(mdns_adapter_rejected(L"Some NIC", L"VETHERNET (Default Switch)", 1, 0, 0), "vEthernet friendly name is left out (any case)");
    CHECK(mdns_adapter_rejected(L"TAP-Windows Adapter V9", L"OpenVPN", 1, 0, 0), "TAP-Windows is left out");
    CHECK(mdns_adapter_rejected(L"tap-windows adapter v9", L"x", 1, 0, 0), "VPN match ignores case");
    CHECK(mdns_adapter_rejected(L"ZeroTier Virtual Port", L"ZeroTier One", 1, 0, 0), "ZeroTier is left out");
    CHECK(mdns_adapter_rejected(L"Wintun Userspace Tunnel", L"x", 1, 0, 0), "Wintun is left out");
    CHECK(mdns_adapter_rejected(L"WireGuard Tunnel", L"wg0", 1, 0, 0), "WireGuard is left out");
    CHECK(mdns_adapter_rejected(L"Tailscale Tunnel", L"Tailscale", 1, 0, 0), "Tailscale is left out");
    CHECK(mdns_adapter_rejected(L"Cisco AnyConnect Secure Mobility Client Virtual Miniport Adapter for Windows x64", L"Ethernet 4", 1, 0, 0), "AnyConnect is left out");
    CHECK(mdns_adapter_rejected(L"WireGuard Tunnel", L"wg0", 1, 1, 1), "a VPN adapter stays out even when named");

    CHECK(!mdns_ifname_rejected("eth0", 1, 0, 0), "POSIX eth0 with a gateway is used");
    CHECK(mdns_ifname_rejected("eth1", 0, 0, 0), "POSIX interface with no gateway is left out");
    CHECK(!mdns_ifname_rejected("eth1", 0, 1, 1), "POSIX interface with no gateway is used when named");
    CHECK(mdns_ifname_rejected("tailscale0", 1, 0, 0) && mdns_ifname_rejected("wg0", 1, 0, 0) &&
          mdns_ifname_rejected("zt5u4abc", 1, 0, 0) && mdns_ifname_rejected("tap0", 1, 0, 0),
          "POSIX VPN interface names are left out");

    set_filter("Ethernet 2, 10.10.30.175");
    CHECK(mdns_filter_set(), "UXPLAY_MDNS_IF is seen");
    CHECK(mdns_iface_named("ethernet 2", 0), "UXPLAY_MDNS_IF names an interface by name (any case)");
    {
        struct in_addr a;
        inet_pton(AF_INET, "10.10.30.175", &a);
        CHECK(mdns_iface_named("Ethernet", a.s_addr), "UXPLAY_MDNS_IF names an interface by IPv4 address");
        inet_pton(AF_INET, "10.10.30.176", &a);
        CHECK(!mdns_iface_named("Ethernet", a.s_addr), "UXPLAY_MDNS_IF does not name another interface");
    }
    set_filter(NULL);
}

/* A legacy PTR query for _airplay._tcp.local through mdns_handle_packet, the reply sent over
 * loopback to a socket of ours: answered when the sender is on-link, dropped when it is not. */
static int legacy_round_trip(const char *iface_ip, const char *iface_mask, uint16_t id, unsigned char *reply, int reply_len)
{
    mdnsd_t *m = mdnsd_init("test-host.local");
    mdnsd_service_t ap;
    struct sockaddr_in rx_addr = v4("127.0.0.1", 0);
    socklen_t len = sizeof(rx_addr);
    int rx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    int tx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    unsigned char query[64];
    size_t q = 0;
    mdns_recv_info_t info;
    fd_set fds;
    struct timeval tv;
    int got = 0;

    bind(rx, (struct sockaddr *) &rx_addr, sizeof(rx_addr));
    getsockname(rx, (struct sockaddr *) &rx_addr, &len);

    memset(&ap, 0, sizeof(ap));
    snprintf(ap.type, sizeof(ap.type), "_airplay._tcp.local");
    snprintf(ap.instance, sizeof(ap.instance), "Vox Showroom");
    ap.port = 7000;
    ap.registered = 1;
    mdnsd_txt_add(&ap.txt, "deviceid", "00:e0:0f:00:63:f6");
    mdnsd_set_services(m, &ap, NULL);
    m->ifaces[0] = iface4(iface_ip, iface_mask, 1);
    m->iface_count = 1;
    m->sock_fd[FAM4] = tx;

    query[q++] = (unsigned char) (id >> 8); query[q++] = (unsigned char) id;
    query[q++] = 0; query[q++] = 0; query[q++] = 0; query[q++] = 1;
    memset(query + q, 0, 6); q += 6;
    memcpy(query + q, "\x08_airplay\x04_tcp\x05local\x00", 21); q += 21;
    query[q++] = 0; query[q++] = DNS_TYPE_PTR; query[q++] = 0; query[q++] = 1;

    memset(&info, 0, sizeof(info));
    memcpy(&info.from, &rx_addr, sizeof(rx_addr));
    info.from_len = sizeof(rx_addr);
    info.ifindex = 1;           /* IP_PKTINFO named the interface: the on-link check still applies */
    info.dst_known = 1;
    info.dst_multicast = 1;
    mdns_handle_packet(m, FAM4, query, q, &info);

    FD_ZERO(&fds);
    FD_SET(rx, &fds);
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    if (select(rx + 1, &fds, NULL, NULL, &tv) > 0) {
        got = (int) recv(rx, (char *) reply, reply_len, 0);
    }
    m->sock_fd[FAM4] = -1;
    CLOSESOCKET(tx);
    CLOSESOCKET(rx);
    mdnsd_destroy(m);
    return got;
}

static void test_handle_packet(void)
{
    unsigned char reply[1500];
    int n = legacy_round_trip("127.0.0.1", "255.0.0.0", 0x4242, reply, sizeof(reply));
    CHECK(n > 12 && reply[0] == 0x42 && reply[1] == 0x42 && reply[5] == 1 && reply[7] >= 1,
          "on-link legacy query: unicast answer with the same ID and the question echoed");
    n = legacy_round_trip("10.1.0.5", "255.255.255.0", 0x4343, reply, sizeof(reply));
    CHECK(n <= 0, "off-link legacy query (sender outside the interface's subnet): no unicast reply");
}

/* Find the next record of a type in a response; its owner (and, for PTR, its target) read
 * through any compression pointers. Returns the class, or -1. */
static int find_record(const unsigned char *pkt, size_t len, uint16_t want, mdns_name_t *owner,
                       mdns_name_t *target)
{
    size_t off = 12;
    uint16_t qd = mdns_read_u16(pkt + 4);
    unsigned int rr = (unsigned int) mdns_read_u16(pkt + 6) + mdns_read_u16(pkt + 8) + mdns_read_u16(pkt + 10);
    for (uint16_t i = 0; i < qd; i++) {
        mdns_name_t skip;
        if (mdns_read_name(pkt, len, &off, &skip)) return -1;
        off += 4;
    }
    for (unsigned int i = 0; i < rr; i++) {
        uint16_t type, klass, rdlength;
        size_t rdata;
        if (mdns_read_name(pkt, len, &off, owner) || off + 10 > len) return -1;
        type = mdns_read_u16(pkt + off);
        klass = mdns_read_u16(pkt + off + 2);
        rdlength = mdns_read_u16(pkt + off + 8);
        rdata = off + 10;
        off = rdata + rdlength;
        if (type != want) continue;
        if (target) {
            if (type == DNS_TYPE_SRV) rdata += 6;
            if (mdns_read_name(pkt, len, &rdata, target)) return -1;
        }
        return klass;
    }
    return -1;
}

/* RFC 6763 section 4.1: an instance name is one label of UTF-8 and may hold spaces, '@' and
 * dots. It must reach the wire unchanged in the PTR target and the SRV and TXT owners. */
static void test_instance_names(void)
{
    const char *names[2] = { "Vox Showroom", "00E00F0063F6@Vox Showroom" };
    mdnsd_t *m = mdnsd_init("VOX-SAT-0003.local");
    mdnsd_service_t ap, raop;
    mdns_iface_t i = iface4("10.10.30.175", "255.255.255.0", 7);
    mdns_record_ctx_t ctx;
    mdns_packet_t pkt;
    const int ptr[2] = { REC_PTR_AP, REC_PTR_RAOP };
    const int srv[2] = { REC_SRV_AP, REC_SRV_RAOP };
    const int txt[2] = { REC_TXT_AP, REC_TXT_RAOP };

    memset(&ap, 0, sizeof(ap));
    memset(&raop, 0, sizeof(raop));
    snprintf(ap.type, sizeof(ap.type), "_airplay._tcp.local");
    snprintf(ap.instance, sizeof(ap.instance), "%s", names[0]);
    snprintf(raop.type, sizeof(raop.type), "_raop._tcp.local");
    snprintf(raop.instance, sizeof(raop.instance), "%s", names[1]);
    ap.port = raop.port = 7000;
    ap.registered = raop.registered = 1;
    mdnsd_txt_add(&ap.txt, "deviceid", "00:e0:0f:00:63:f6");
    mdnsd_txt_add(&raop.txt, "txtvers", "1");
    mdnsd_set_services(m, &ap, &raop);

    for (int mode = SEND_MULTICAST; mode <= SEND_LEGACY; mode++) {
        for (int slot = 0; slot < 2; slot++) {
            mdns_name_t owner, target, srv_owner, txt_owner, back;
            char what[160];
            int ptr_class, srv_class, txt_class;

            ctx.iface = &i;
            ctx.mode = (mdns_send_mode_t) mode;
            ctx.goodbye = 0;
            mdns_begin_packet(&pkt, 0, NULL, 0, 0);
            /* Both services in one packet, so the second one's names are compressed. */
            for (int s2 = 0; s2 < 2; s2++) {
                mdns_put_record(m, &pkt, ptr[s2], &ctx);
                mdns_put_record(m, &pkt, srv[s2], &ctx);
                mdns_put_record(m, &pkt, txt[s2], &ctx);
            }
            mdns_set_u16(&pkt, 6, 6);

            /* Skip to this slot's records: the first PTR, SRV and TXT are slot 0's. */
            {
                size_t off = 12;
                int k = 0, seen_ptr = 0, seen_srv = 0, seen_txt = 0;
                ptr_class = srv_class = txt_class = -1;
                for (k = 0; k < 6; k++) {
                    mdns_name_t o, t;
                    uint16_t type, klass, rdlength;
                    size_t rdata;
                    if (mdns_read_name(pkt.bytes, pkt.length, &off, &o)) break;
                    type = mdns_read_u16(pkt.bytes + off);
                    klass = mdns_read_u16(pkt.bytes + off + 2);
                    rdlength = mdns_read_u16(pkt.bytes + off + 8);
                    rdata = off + 10;
                    off = rdata + rdlength;
                    if (type == DNS_TYPE_PTR && seen_ptr++ == slot) {
                        mdns_read_name(pkt.bytes, pkt.length, &rdata, &t);
                        owner = o; target = t; ptr_class = klass;
                    } else if (type == DNS_TYPE_SRV && seen_srv++ == slot) {
                        srv_owner = o; srv_class = klass;
                    } else if (type == DNS_TYPE_TXT && seen_txt++ == slot) {
                        txt_owner = o; txt_class = klass;
                    }
                }
            }
            (void) owner;
            snprintf(what, sizeof(what), "mode %d: PTR target's first label is \"%s\" (space and '@' intact)",
                     mode, names[slot]);
            CHECK(ptr_class >= 0 && target.count == 4 && target.len[0] == strlen(names[slot]) &&
                  memcmp(target.label[0], names[slot], target.len[0]) == 0, what);
            snprintf(what, sizeof(what), "mode %d, %s: SRV owner equals PTR target", mode, names[slot]);
            CHECK(srv_class >= 0 && mdns_name_equal(&srv_owner, &target) &&
                  memcmp(srv_owner.label[0], names[slot], srv_owner.len[0]) == 0, what);
            snprintf(what, sizeof(what), "mode %d, %s: TXT owner equals PTR target", mode, names[slot]);
            CHECK(txt_class >= 0 && mdns_name_equal(&txt_owner, &target) &&
                  memcmp(txt_owner.label[0], names[slot], txt_owner.len[0]) == 0, what);
            snprintf(what, sizeof(what), "mode %d, %s: PTR is shared (no cache-flush bit)", mode, names[slot]);
            CHECK(ptr_class == DNS_CLASS_IN, what);
            snprintf(what, sizeof(what), "mode %d, %s: SRV and TXT cache-flush bit %s", mode, names[slot],
                     mode == SEND_LEGACY ? "clear (legacy)" : "set");
            CHECK(srv_class == (mode == SEND_LEGACY ? DNS_CLASS_IN : (DNS_CLASS_IN | DNS_CACHE_FLUSH)) &&
                  txt_class == srv_class, what);
            /* The writer's own reader must take the name back: equal to the registered one. */
            CHECK(find_record(pkt.bytes, pkt.length, DNS_TYPE_PTR, &back, NULL) == DNS_CLASS_IN &&
                  mdns_name_equal(&back, &m->type_name[0]), "first PTR owner is _airplay._tcp.local");
        }
    }
    mdnsd_destroy(m);
}

/* A responder with _airplay._tcp registered and one IPv4 interface, for the send tests. */
static mdnsd_t *airplay_responder(const char *iface_ip, const char *iface_mask)
{
    mdnsd_t *m = mdnsd_init("test-host.local");
    mdnsd_service_t ap;
    memset(&ap, 0, sizeof(ap));
    snprintf(ap.type, sizeof(ap.type), "_airplay._tcp.local");
    snprintf(ap.instance, sizeof(ap.instance), "Vox Showroom");
    ap.port = 7000;
    ap.registered = 1;
    mdnsd_txt_add(&ap.txt, "deviceid", "00:e0:0f:00:63:f6");
    mdnsd_set_services(m, &ap, NULL);
    m->ifaces[0] = iface4(iface_ip, iface_mask, 1);
    m->iface_count = 1;
    return m;
}

/* A QM query (port 5353, to the group) for one record of "Vox Showroom._airplay._tcp.local",
 * from an off-link sender so that no unicast copy goes anywhere. */
static void qm_query(mdnsd_t *m, uint16_t qtype)
{
    unsigned char query[96];
    size_t q = 0;
    struct sockaddr_in from = v4("203.0.113.9", 5353);
    mdns_recv_info_t info;

    memset(query, 0, 12);
    query[5] = 1;
    q = 12;
    memcpy(query + q, "\x0cVox Showroom\x08_airplay\x04_tcp\x05local\x00", 34); q += 34;
    query[q++] = (unsigned char) (qtype >> 8); query[q++] = (unsigned char) qtype;
    query[q++] = 0; query[q++] = 1;

    memset(&info, 0, sizeof(info));
    memcpy(&info.from, &from, sizeof(from));
    info.from_len = sizeof(from);
    info.ifindex = 1;
    info.dst_known = 1;
    info.dst_multicast = 1;
    mdns_handle_packet(m, FAM4, query, q, &info);
}

/* RFC 6762 section 6: the one-second limit is per record. A TXT question right after an SRV
 * answer still gets its multicast; the same SRV question again within the second does not. */
static void test_rate_limit_per_record(void)
{
    mdnsd_t *m = airplay_responder("127.0.0.1", "255.0.0.0");
    int tx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    m->sock_fd[FAM4] = tx;

    qm_query(m, DNS_TYPE_SRV);
    CHECK(m->ifaces[0].last_multicast[FAM4][REC_SRV_AP] != 0, "QM SRV: the SRV record is multicast");
    CHECK(m->ifaces[0].last_multicast[FAM4][REC_TXT_AP] == 0, "QM SRV: the TXT record is not marked as multicast");
    CHECK(m->stats[FAM4].mcast.sent == 1, "QM SRV: one multicast packet");
    qm_query(m, DNS_TYPE_TXT);
    CHECK(m->ifaces[0].last_multicast[FAM4][REC_TXT_AP] != 0, "QM TXT in the same second: TXT is still multicast");
    CHECK(m->stats[FAM4].mcast.sent == 2, "QM TXT in the same second: a second multicast packet");
    qm_query(m, DNS_TYPE_SRV);
    CHECK(m->stats[FAM4].mcast.sent == 2, "QM SRV again in the same second: no multicast (rate limit)");
    CHECK(m->stats[FAM4].ucast.sent == 0, "off-link querier: no unicast copy");

    m->sock_fd[FAM4] = -1;
    CLOSESOCKET(tx);
    mdnsd_destroy(m);
}

static int contains(const char *text, const char *part)
{
    return strstr(text, part) != NULL;
}

/* IPv4 multicast goes out of the interface's own socket when it has one, the shared socket
 * otherwise; every send is counted and the stats line says which socket was used. */
static void test_send_socket_and_stats(void)
{
    mdnsd_t *m = airplay_responder("127.0.0.1", "255.0.0.0");
    int shared = (int) socket(AF_INET, SOCK_DGRAM, 0);
    int own = (int) socket(AF_INET, SOCK_DGRAM, 0);
    mdns_packet_t pkt;
    char line[900];
    struct sockaddr_in rx_addr = v4("127.0.0.1", 0);
    socklen_t len = sizeof(rx_addr);
    int rx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    bind(rx, (struct sockaddr *) &rx_addr, sizeof(rx_addr));
    getsockname(rx, (struct sockaddr *) &rx_addr, &len);

    m->sock_fd[FAM4] = shared;
    mdns_begin_packet(&pkt, 0, NULL, 0, 0);

    mdns_send_packet(m, &m->ifaces[0], FAM4, SEND_MULTICAST, NULL, 0, &pkt);
    CHECK(m->stats[FAM4].mcast.sent == 1, "multicast without an own socket is counted");
    CHECK(contains(m->stats[FAM4].mcast_via, "\"test1\" from 127.0.0.1 (shared socket)"), "it went out the shared socket");

    m->ifaces[0].send4_fd = own;
    m->ifaces[0].send4_open = 1;
    mdns_send_packet(m, &m->ifaces[0], FAM4, SEND_MULTICAST, NULL, 0, &pkt);
    CHECK(m->stats[FAM4].mcast.sent == 2, "multicast with an own socket is counted");
    CHECK(contains(m->stats[FAM4].mcast_via, "(bound socket)"), "it went out the interface's own socket");
    CHECK(m->stats[FAM4].mcast.ok + m->stats[FAM4].mcast.failed == 2, "each multicast is ok or failed");

    mdns_send_packet(m, &m->ifaces[0], FAM4, SEND_UNICAST, (struct sockaddr *) &rx_addr, sizeof(rx_addr), &pkt);
    CHECK(m->stats[FAM4].ucast.sent == 1 && m->stats[FAM4].ucast.ok == 1, "a unicast reply over loopback is counted ok");

    mdns_format_stats(m, FAM4, line, sizeof(line));
    printf("      %s\n", line);
    CHECK(!strncmp(line, "stats IPv4: multicast sent 2, ok ", 33) &&
          contains(line, "; unicast sent 1, ok 1, failed 0; multicast via \"test1\" from 127.0.0.1 (bound socket); last error "),
          "stats line format");
    CHECK(!strchr(line, '\n') && !strchr(line, '\r'), "stats line is one line (no CR or LF from an error string)");
    if (m->stats[FAM4].mcast.failed) {
        CHECK(contains(line, "; last error ") && contains(line, ") on multicast via \"test1\""), "last error names the error and the interface");
    }
    mdns_format_stats(m, FAM6, line, sizeof(line));
    CHECK(!strcmp(line, "stats IPv6: multicast sent 0, ok 0, failed 0; unicast sent 0, ok 0, failed 0; "
                        "multicast via none; last error none"), "stats line with nothing sent");

    m->ifaces[0].send4_open = 0;
    m->sock_fd[FAM4] = -1;
    CLOSESOCKET(own);
    CLOSESOCKET(shared);
    CLOSESOCKET(rx);
    mdnsd_destroy(m);
}

/* The interface's own socket: bound to its address and port 5353. */
static void test_open_send4(void)
{
    mdns_iface_t i = iface4("127.0.0.1", "255.0.0.0", 1);
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    int fd = mdns_open_send4(&i);
    if (fd < 0) {
        printf("skip: cannot bind 127.0.0.1:5353 here (error %d)\n", -fd);
        return;
    }
    getsockname(fd, (struct sockaddr *) &a, &len);
    CHECK(a.sin_addr.s_addr == i.ipv4 && ntohs(a.sin_port) == MDNS_PORT, "own IPv4 socket is bound to the interface address, port 5353");
    CLOSESOCKET(fd);
}

#ifdef WIN32
#define ERR_ADDRNOTAVAIL WSAEADDRNOTAVAIL
#define ERR_NETDOWN WSAENETDOWN
#define ERR_OTHER WSAECONNRESET
#else
#define ERR_ADDRNOTAVAIL EADDRNOTAVAIL
#define ERR_NETDOWN ENETDOWN
#define ERR_OTHER ECONNRESET
#endif

/* A link flap with the same address leaves the interface list unchanged; a send error on the
 * bound socket must still force a full rescan, by the thread, backing off 5, 10, 20, 40, 60 s per
 * interface while sends keep failing, starting over after a send works. */
static void test_send4_forced_reopen(void)
{
    mdnsd_t *m = airplay_responder("127.0.0.1", "255.0.0.0");
    mdns_iface_t *i = &m->ifaces[0];
    const uint64_t t0 = 1000000;
    mdns_packet_t pkt;
    int bad = (int) socket(AF_INET, SOCK_DGRAM, 0);
    int own = (int) socket(AF_INET, SOCK_DGRAM, 0);
    int how;

    CHECK(mdns_send4_error_reopens(ERR_ADDRNOTAVAIL) && mdns_send4_error_reopens(ERR_NETDOWN),
          "address-not-available and network-down errors ask for a reopen");
    CHECK(!mdns_send4_error_reopens(ERR_OTHER) && !mdns_send4_error_reopens(0), "other errors do not");

    i->send4_fd = own;
    i->send4_open = 1;
    m->next_rescan = t0 + MDNS_RESCAN_MS;

    mdns_send4_failed_locked(m, i, ERR_OTHER);
    CHECK(!i->send4_reopen && m->next_rescan == t0 + MDNS_RESCAN_MS,
          "a non-matching send error marks nothing and leaves the rescan alone");
    CHECK(mdns_send4_rescan_flags_locked(m, t0) == 0, "nothing marked: the rescan is not forced");

    /* A real failed send on the bound socket with a non-matching error (socket closed under it). */
    i->send4_fd = bad;
    CLOSESOCKET(bad);
    mdns_begin_packet(&pkt, 0, NULL, 0, 0);
    mdns_send_packet(m, i, FAM4, SEND_MULTICAST, NULL, 0, &pkt);
    CHECK(m->stats[FAM4].mcast.failed == 1 && !i->send4_reopen && m->next_rescan == t0 + MDNS_RESCAN_MS,
          "a bound send failing with a bad-socket error is counted failed but not marked");
    i->send4_fd = own;

    mdns_send4_failed_locked(m, i, ERR_ADDRNOTAVAIL);
    CHECK(i->send4_reopen == ERR_ADDRNOTAVAIL && m->next_rescan == 0,
          "address-not-available marks the interface and forces the next rescan now");
    how = mdns_send4_rescan_flags_locked(m, t0);
    CHECK(how == (MDNS_RESCAN_FORCE | MDNS_RESCAN_ANNOUNCE) && i->send4_streak == 1 && i->send4_reopens == 1,
          "first forced rescan: full rebuild, logged (not quiet), announced");

    /* The rebuild replaces the list: the same interface keeps its back-off; its mark is cleared
     * once its new sockets are open, and that counts as coming back (so the rebuild announces). */
    {
        mdns_iface_t fresh = iface4("127.0.0.1", "255.0.0.0", 1);
        mdns_iface_t moved = iface4("10.1.0.5", "255.255.255.0", 1);
        int back;
        mdns_send4_carry(&fresh, 1, i, 1);
        mdns_send4_carry(&moved, 1, i, 1);
        back = mdns_send4_remark(&fresh, 1);
        CHECK(fresh.send4_streak == 1 && fresh.send4_reopen_at == t0 && fresh.send4_reopens == 1 &&
              !fresh.send4_reopen && back == 1,
              "a rebuilt interface keeps its back-off; its new sockets opened, so it is back and unmarked");
        CHECK(!moved.send4_streak && !moved.send4_reopens, "an interface with a new address starts over");
        i->send4_reopen = 0;
    }
    CHECK(m->stats[FAM4].mcast.failed == 1, "the send counters are not reset by a forced rescan");

    /* Fails again 1 s later: marked, but the rescan waits for the 5 s back-off. */
    m->next_rescan = t0 + 1000 + MDNS_RESCAN_MS;
    mdns_send4_failed_locked(m, i, ERR_NETDOWN);
    CHECK(i->send4_reopen == ERR_NETDOWN && m->next_rescan == t0 + 5000,
          "a second error within the back-off: the rescan is due at its end (5 s), not now");
    CHECK(mdns_send4_rescan_flags_locked(m, t0 + 1000) == 0 && i->send4_streak == 1,
          "within the back-off the rescan is not forced");
    m->next_rescan = t0 + 1000 + MDNS_RESCAN_MS;
    mdns_send4_schedule_locked(m);
    CHECK(m->next_rescan == t0 + 5000, "and the next rescan stays due at the end of the back-off");
    how = mdns_send4_rescan_flags_locked(m, t0 + 5000);
    CHECK(how == (MDNS_RESCAN_FORCE | MDNS_RESCAN_QUIET) && i->send4_streak == 2,
          "second in a row: forced, not logged (quiet), not announced (last forced rescan 5 s ago)");
    i->send4_reopen = 0;

    CHECK(mdns_send4_due(i) == t0 + 5000 + 10000, "then the back-off doubles to 10 s");
    i->send4_streak = 3;
    CHECK(mdns_send4_due(i) == i->send4_reopen_at + 20000, "third in a row: 20 s");
    i->send4_streak = 4;
    CHECK(mdns_send4_due(i) == i->send4_reopen_at + 40000, "fourth: 40 s");
    i->send4_streak = 5;
    CHECK(mdns_send4_due(i) == i->send4_reopen_at + 60000, "fifth: 60 s (the cap)");
    i->send4_streak = 40;
    CHECK(mdns_send4_due(i) == i->send4_reopen_at + 60000, "and 60 s from then on");

    CHECK(mdns_send4_reopen_logged(1) && !mdns_send4_reopen_logged(2) && !mdns_send4_reopen_logged(9) &&
          mdns_send4_reopen_logged(10) && mdns_send4_reopen_logged(20) && !mdns_send4_reopen_logged(21),
          "logged: the first in a row, then every 10th");
    i->send4_streak = 9;
    i->send4_reopen = ERR_NETDOWN;
    how = mdns_send4_rescan_flags_locked(m, i->send4_reopen_at + 60000);
    CHECK(how == (MDNS_RESCAN_FORCE | MDNS_RESCAN_ANNOUNCE) && i->send4_streak == 10,
          "the 10th in a row is logged, and announced (last forced rescan 60 s ago)");
    i->send4_reopen = 0;

    /* A bound multicast send that works starts the back-off over. */
    {
        unsigned long ok = m->stats[FAM4].mcast.ok;
        mdns_send_packet(m, i, FAM4, SEND_MULTICAST, NULL, 0, &pkt);
        CHECK(m->stats[FAM4].mcast.ok == ok + 1 ? i->send4_streak == 0 && mdns_send4_due(i) == 0
                                                : i->send4_streak == 10,
              "a bound send that works resets the back-off (first reopen at once again)");
    }

    i->send4_open = 0;
    CLOSESOCKET(own);
    mdnsd_destroy(m);
}

/* A forced rescan that runs while the link is still settling may fail to rejoin or to bind. The
 * rebuild marks the interface again, so it is retried on its back-off and recovers when a later
 * attempt works, even though the interface list never changed. */
static void test_send4_failed_reopen_retried(void)
{
    mdnsd_t *m = airplay_responder("127.0.0.1", "255.0.0.0");
    const uint64_t t0 = 2000000;
    mdns_iface_t old, fresh;

    /* A send error forced the first rescan at t0. */
    m->ifaces[0].send4_reopen = ERR_NETDOWN;
    CHECK(mdns_send4_rescan_flags_locked(m, t0) & MDNS_RESCAN_FORCE, "send error: first forced rescan");

    /* That rebuild could not bind (or join): carried, opened with an error, marked again. */
    old = m->ifaces[0];
    fresh = iface4("127.0.0.1", "255.0.0.0", 1);
    mdns_send4_carry(&fresh, 1, &old, 1);
    fresh.open_error4 = ERR_ADDRNOTAVAIL;
    CHECK(mdns_send4_remark(&fresh, 1) == 0, "nothing came back, so the forced rebuild does not announce");
    m->ifaces[0] = fresh;
    CHECK(fresh.send4_reopen == ERR_ADDRNOTAVAIL && fresh.send4_streak == 1,
          "a rebuild that did not get the bound socket or the group marks the interface again");
    m->next_rescan = t0 + MDNS_RESCAN_MS;
    mdns_send4_schedule_locked(m);
    CHECK(m->next_rescan == t0 + 5000, "the retry is due at the end of the back-off (5 s)");
    CHECK(mdns_send4_rescan_flags_locked(m, t0 + 5000) & MDNS_RESCAN_FORCE && m->ifaces[0].send4_streak == 2,
          "the retry is a forced rescan");

    /* The retry works: nothing is marked and no early rescan is due. */
    old = m->ifaces[0];
    fresh = iface4("127.0.0.1", "255.0.0.0", 1);
    mdns_send4_carry(&fresh, 1, &old, 1);
    fresh.open_error4 = 0;
    CHECK(mdns_send4_remark(&fresh, 1) == 1, "the retry works: the interface is back (the rebuild announces)");
    m->ifaces[0] = fresh;
    m->next_rescan = t0 + 5000 + MDNS_RESCAN_MS;
    mdns_send4_schedule_locked(m);
    CHECK(!fresh.send4_reopen && m->next_rescan == t0 + 5000 + MDNS_RESCAN_MS,
          "a retry that works: not marked, back to the 30 s rescan");

    /* A real open on an address this host does not have: no group or no bound socket, so marked. */
    m->ifaces[0] = iface4("203.0.113.9", "255.255.255.0", 1);
    m->ifaces[0].joined[FAM4] = 0;
    mdns_open_sockets_locked(m, 1);
    mdns_send4_remark(m->ifaces, m->iface_count);
    CHECK(m->ifaces[0].open_error4 != 0 && m->ifaces[0].send4_reopen == m->ifaces[0].open_error4,
          "opening on an address not on this host fails and marks the interface");
    CHECK(!(m->ifaces[0].logged_state & MDNS_LOGGED_BOUND4), "its logged state says not bound");
    mdns_close_sockets_locked(m);
    mdnsd_destroy(m);
}

/* At start (mdnsd_start): a bind or join that failed is marked and retried at once, then on the
 * normal back-off; an interface that opened fine is left alone. */
static void test_send4_start_remark(void)
{
    mdnsd_t *m = airplay_responder("127.0.0.1", "255.0.0.0");
    const uint64_t t0 = 3000000;

    m->ifaces[1] = iface4("10.1.0.5", "255.255.255.0", 2);
    m->iface_count = 2;
    m->ifaces[0].open_error4 = ERR_ADDRNOTAVAIL;
    m->next_rescan = t0 + MDNS_RESCAN_MS;
    CHECK(mdns_send4_remark(m->ifaces, m->iface_count) == 0 && m->ifaces[0].send4_reopen == ERR_ADDRNOTAVAIL &&
          !m->ifaces[1].send4_reopen, "start: the interface whose bind failed is marked, the other is not");
    mdns_send4_schedule_locked(m);
    CHECK(m->next_rescan == 0, "start: its first retry is due at once");
    CHECK(mdns_send4_rescan_flags_locked(m, t0) & MDNS_RESCAN_FORCE, "start: the retry is a forced rescan");
    mdnsd_destroy(m);

#ifdef WIN32
    CHECK(mdns_dad_usable(IpDadStatePreferred) && !mdns_dad_usable(IpDadStateTentative) &&
          !mdns_dad_usable(IpDadStateDuplicate) && !mdns_dad_usable(IpDadStateDeprecated),
          "Windows scan: only an address whose duplicate address detection finished (preferred) is used");
#endif
}

/* ------------------------------------------------- both address families and NSEC (2026-12-17) */

/* An IPv4 interface that also has an IPv6 link-local address, like SAT-0003's Ethernet. */
static mdns_iface_t iface46(void)
{
    mdns_iface_t i = iface4("10.10.30.175", "255.255.255.0", 7);
    inet_pton(AF_INET6, "fe80::35b8:1b01:5167:31a7", i.ipv6);
    i.has_ipv6 = 1;
    i.joined[FAM6] = 1;
    return i;
}

static mdnsd_t *showroom_responder(void)
{
    mdnsd_t *m = mdnsd_init("VOX-SAT-0003.local");
    mdnsd_service_t ap, raop;
    memset(&ap, 0, sizeof(ap));
    memset(&raop, 0, sizeof(raop));
    snprintf(ap.type, sizeof(ap.type), "_airplay._tcp.local");
    snprintf(ap.instance, sizeof(ap.instance), "Vox Showroom");
    snprintf(raop.type, sizeof(raop.type), "_raop._tcp.local");
    snprintf(raop.instance, sizeof(raop.instance), "00E00F0063F6@Vox Showroom");
    ap.port = raop.port = 7000;
    ap.registered = raop.registered = 1;
    mdnsd_txt_add(&ap.txt, "deviceid", "00:e0:0f:00:63:f6");
    mdnsd_txt_add(&raop.txt, "txtvers", "1");
    mdnsd_set_services(m, &ap, &raop);
    return m;
}

/* Which records a question gets, on each family. Every answer about the instance or the host
 * carries A, AAAA and the host's NSEC whichever family it goes out on (the MAXHUB does the
 * same), and every answer about an instance carries that instance's NSEC. */
static void test_records_both_families(void)
{
    mdnsd_t *m = showroom_responder();
    mdns_iface_t i = iface46();
    const unsigned int host = REC_BIT(REC_A) | REC_BIT(REC_AAAA) | REC_BIT(REC_NSEC_HOST);
    char what[160];

    CHECK(mdns_host_records(&i) == host, "host records: A, AAAA and the host NSEC");
    CHECK(mdns_host_records(NULL) == 0, "host records without an interface: none");
    {
        mdns_iface_t only4 = iface4("10.10.30.175", "255.255.255.0", 7);
        CHECK(mdns_host_records(&only4) == (REC_BIT(REC_A) | REC_BIT(REC_NSEC_HOST)),
              "host records, IPv4 only: A and the NSEC (which then says no AAAA)");
    }

    for (int family = FAM4; family <= FAM6; family++) {
        const char *fam = family == FAM4 ? "IPv4" : "IPv6";
        unsigned int an, ar;

        an = ar = 0;
        mdns_answer_question(m, &m->type_name[0], DNS_TYPE_PTR, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s PTR browse: answer PTR; additional SRV, TXT, A, AAAA, host NSEC, instance NSEC", fam);
        CHECK(an == REC_BIT(REC_PTR_AP) &&
              ar == (REC_BIT(REC_SRV_AP) | REC_BIT(REC_TXT_AP) | REC_BIT(REC_NSEC_AP) | host), what);

        an = ar = 0;
        mdns_answer_question(m, &m->instance_name[0], DNS_TYPE_SRV, &i, family, &an, &ar);
        mdns_answer_question(m, &m->instance_name[0], DNS_TYPE_TXT, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s SRV+TXT: answer SRV, TXT; additional A, AAAA, host NSEC, instance NSEC", fam);
        CHECK(an == (REC_BIT(REC_SRV_AP) | REC_BIT(REC_TXT_AP)) && ar == (REC_BIT(REC_NSEC_AP) | host), what);

        an = ar = 0;
        mdns_answer_question(m, &m->instance_name[1], DNS_TYPE_TXT, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s RAOP TXT alone: additional A, AAAA, host NSEC and the RAOP NSEC", fam);
        CHECK(an == REC_BIT(REC_TXT_RAOP) && ar == (REC_BIT(REC_NSEC_RAOP) | host), what);

        an = ar = 0;
        mdns_answer_question(m, &m->instance_name[0], DNS_TYPE_A, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s A question for the instance name: answered by its NSEC", fam);
        CHECK(an == REC_BIT(REC_NSEC_AP), what);

        an = ar = 0;
        mdns_answer_question(m, &m->host, DNS_TYPE_A, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s A for the host: answer A; additional AAAA and host NSEC", fam);
        CHECK(an == REC_BIT(REC_A) && (ar & ~an) == (REC_BIT(REC_AAAA) | REC_BIT(REC_NSEC_HOST)), what);

        an = ar = 0;
        mdns_answer_question(m, &m->host, DNS_TYPE_AAAA, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s AAAA for the host: answer AAAA; additional A and host NSEC", fam);
        CHECK(an == REC_BIT(REC_AAAA) && (ar & ~an) == (REC_BIT(REC_A) | REC_BIT(REC_NSEC_HOST)), what);

        an = ar = 0;
        mdns_answer_question(m, &m->host, DNS_TYPE_ANY, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s ANY for the host: answer A and AAAA; additional host NSEC", fam);
        CHECK(an == (REC_BIT(REC_A) | REC_BIT(REC_AAAA)) && (ar & ~an) == REC_BIT(REC_NSEC_HOST), what);

        an = ar = 0;
        mdns_answer_question(m, &m->host, 13 /* HINFO */, &i, family, &an, &ar);
        snprintf(what, sizeof(what), "%s HINFO for the host: answer the NSEC; additional A and AAAA", fam);
        CHECK(an == REC_BIT(REC_NSEC_HOST) && (ar & ~an) == (REC_BIT(REC_A) | REC_BIT(REC_AAAA)), what);
    }

    CHECK(mdns_announce_nsec(m, &i) == (REC_BIT(REC_NSEC_HOST) | REC_BIT(REC_NSEC_AP) | REC_BIT(REC_NSEC_RAOP)),
          "announcement: host NSEC and both instance NSECs in the additional section");
    mdnsd_destroy(m);
}

/* Write one record and return where its fields start. */
static size_t put_one(mdnsd_t *m, mdns_packet_t *pkt, int rec, const mdns_iface_t *i, mdns_send_mode_t mode)
{
    mdns_record_ctx_t ctx;
    ctx.iface = i;
    ctx.mode = mode;
    ctx.goodbye = 0;
    mdns_begin_packet(pkt, 0, NULL, 0, 0);
    return mdns_put_record(m, pkt, rec, &ctx) ? 0 : 12;
}

/* Read the record at off: owner, type, class, TTL, and the rdata span. */
static int read_rr(const unsigned char *pkt, size_t len, size_t *off, mdns_name_t *owner, uint16_t *type,
                   uint16_t *klass, uint32_t *ttl, size_t *rdata, uint16_t *rdlength)
{
    if (mdns_read_name(pkt, len, off, owner) || *off + 10 > len) return -1;
    *type = mdns_read_u16(pkt + *off);
    *klass = mdns_read_u16(pkt + *off + 2);
    *ttl = mdns_read_u32(pkt + *off + 4);
    *rdlength = mdns_read_u16(pkt + *off + 8);
    *rdata = *off + 10;
    *off = *rdata + *rdlength;
    return *off <= len ? 0 : -1;
}

/* RFC 6762 section 6.1: owner = the name, Next Domain Name = the same name, one window block
 * (0) of at most 32 bytes, and only the types the name has. */
static int check_nsec(mdnsd_t *m, int rec, const mdns_iface_t *i, mdns_send_mode_t mode, const mdns_name_t *name,
                      uint32_t want_ttl, uint16_t want_class, const unsigned char *bitmap, size_t bitmap_len)
{
    mdns_packet_t pkt;
    mdns_name_t owner, next;
    uint16_t type, klass, rdlength;
    uint32_t ttl;
    size_t off = put_one(m, &pkt, rec, i, mode), rdata, p;
    if (!off || read_rr(pkt.bytes, pkt.length, &off, &owner, &type, &klass, &ttl, &rdata, &rdlength)) return 0;
    if (type != DNS_TYPE_NSEC || klass != want_class || ttl != want_ttl || !mdns_name_equal(&owner, name)) return 0;
    p = rdata;
    /* The Next Domain Name is written uncompressed: a pointer would be a first byte >= 0xC0. */
    if (pkt.bytes[p] >= 0xc0 || mdns_read_name(pkt.bytes, pkt.length, &p, &next) || !mdns_name_equal(&next, name)) return 0;
    if (p + 2 + bitmap_len != rdata + rdlength) return 0;
    if (pkt.bytes[p] != 0 || pkt.bytes[p + 1] != bitmap_len) return 0;
    return memcmp(pkt.bytes + p + 2, bitmap, bitmap_len) == 0;
}

static void test_nsec_encoding(void)
{
    mdnsd_t *m = showroom_responder();
    mdns_iface_t both = iface46();
    mdns_iface_t only4 = iface4("10.10.30.175", "255.255.255.0", 7);
    mdns_iface_t only6 = iface46();
    /* Type bitmaps (RFC 4034 4.1.2): A = 1, TXT = 16, AAAA = 28, SRV = 33. */
    const unsigned char host_both[4] = { 0x40, 0x00, 0x00, 0x08 };
    const unsigned char host_v4[1] = { 0x40 };
    const unsigned char host_v6[4] = { 0x00, 0x00, 0x00, 0x08 };
    const unsigned char instance[5] = { 0x00, 0x00, 0x80, 0x00, 0x40 };
    const uint16_t flush = DNS_CLASS_IN | DNS_CACHE_FLUSH;
    only6.ipv4 = 0;

    CHECK(check_nsec(m, REC_NSEC_HOST, &both, SEND_MULTICAST, &m->host, MDNS_TTL_HOST, flush, host_both, 4),
          "host NSEC, A and AAAA: bitmap 40 00 00 08, TTL 120, cache-flush, next name = host");
    CHECK(check_nsec(m, REC_NSEC_HOST, &only4, SEND_MULTICAST, &m->host, MDNS_TTL_HOST, flush, host_v4, 1),
          "host NSEC, IPv4 only: bitmap 40 (one byte)");
    CHECK(check_nsec(m, REC_NSEC_HOST, &only6, SEND_UNICAST, &m->host, MDNS_TTL_HOST, flush, host_v6, 4),
          "host NSEC, IPv6 only: bitmap 00 00 00 08");
    CHECK(check_nsec(m, REC_NSEC_AP, &both, SEND_MULTICAST, &m->instance_name[0], MDNSD_TTL_SERVICE, flush, instance, 5),
          "AirPlay instance NSEC: SRV and TXT only (00 00 80 00 40), TTL 4500, cache-flush");
    CHECK(check_nsec(m, REC_NSEC_RAOP, &both, SEND_MULTICAST, &m->instance_name[1], MDNSD_TTL_SERVICE, flush, instance, 5),
          "RAOP instance NSEC: owner is the RAOP instance, SRV and TXT only");
    CHECK(check_nsec(m, REC_NSEC_HOST, &both, SEND_LEGACY, &m->host, MDNS_TTL_LEGACY, DNS_CLASS_IN, host_both, 4),
          "legacy host NSEC: TTL 10, no cache-flush bit");
    {
        mdns_packet_t pkt;
        mdns_record_ctx_t ctx;
        mdns_name_t owner;
        uint16_t type, klass, rdlength;
        uint32_t ttl = 1;
        size_t rdata, off = 12;
        ctx.iface = &both;
        ctx.mode = SEND_MULTICAST;
        ctx.goodbye = 1;
        mdns_begin_packet(&pkt, 0, NULL, 0, 0);
        CHECK(!mdns_put_record(m, &pkt, REC_NSEC_AP, &ctx) &&
              !read_rr(pkt.bytes, pkt.length, &off, &owner, &type, &klass, &ttl, &rdata, &rdlength) &&
              type == DNS_TYPE_NSEC && ttl == 0, "goodbye: the instance NSEC goes out with TTL 0");
    }
    {
        mdns_packet_t pkt;
        mdns_name_t owner;
        uint16_t type, klass, rdlength;
        uint32_t ttl;
        size_t rdata, off = put_one(m, &pkt, REC_AAAA, &both, SEND_MULTICAST);
        CHECK(off && !read_rr(pkt.bytes, pkt.length, &off, &owner, &type, &klass, &ttl, &rdata, &rdlength) &&
              type == DNS_TYPE_AAAA && rdlength == 16 && !memcmp(pkt.bytes + rdata, both.ipv6, 16) &&
              klass == flush && ttl == MDNS_TTL_HOST, "AAAA record: the interface's link-local address, TTL 120, cache-flush");
    }
    mdnsd_destroy(m);
}

/* A full reply through mdns_handle_packet: a legacy SRV+TXT query over IPv4 loopback gets SRV
 * and TXT, and in the additional section A, AAAA, the host NSEC and the instance NSEC. */
static void test_reply_both_families(void)
{
    mdnsd_t *m = showroom_responder();
    struct sockaddr_in rx_addr = v4("127.0.0.1", 0);
    socklen_t len = sizeof(rx_addr);
    int rx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    int tx = (int) socket(AF_INET, SOCK_DGRAM, 0);
    unsigned char query[128], reply[1500];
    size_t q = 0;
    mdns_recv_info_t info;
    fd_set fds;
    struct timeval tv;
    int n = 0;
    int an_srv = 0, an_txt = 0, ar_a = 0, ar_aaaa = 0, ar_nsec_host = 0, ar_nsec_inst = 0, other = 0;

    bind(rx, (struct sockaddr *) &rx_addr, sizeof(rx_addr));
    getsockname(rx, (struct sockaddr *) &rx_addr, &len);
    m->ifaces[0] = iface46();
    m->ifaces[0].ipv4 = htonl(INADDR_LOOPBACK);
    m->ifaces[0].mask4 = htonl(0xff000000u);
    m->ifaces[0].index4 = m->ifaces[0].index6 = 1;
    m->iface_count = 1;
    m->sock_fd[FAM4] = tx;

    memset(query, 0, 12);
    query[0] = 0x51; query[1] = 0x52; query[5] = 2;
    q = 12;
    memcpy(query + q, "\x0cVox Showroom\x08_airplay\x04_tcp\x05local\x00", 34); q += 34;
    query[q++] = 0; query[q++] = DNS_TYPE_SRV; query[q++] = 0; query[q++] = 1;
    query[q++] = 0xc0; query[q++] = 12;
    query[q++] = 0; query[q++] = DNS_TYPE_TXT; query[q++] = 0; query[q++] = 1;

    memset(&info, 0, sizeof(info));
    memcpy(&info.from, &rx_addr, sizeof(rx_addr));
    info.from_len = sizeof(rx_addr);
    info.ifindex = 1;
    info.dst_known = 1;
    info.dst_multicast = 1;
    mdns_handle_packet(m, FAM4, query, q, &info);

    FD_ZERO(&fds);
    FD_SET(rx, &fds);
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    if (select(rx + 1, &fds, NULL, NULL, &tv) > 0) {
        n = (int) recv(rx, (char *) reply, sizeof(reply), 0);
    }
    CHECK(n > 12, "SRV+TXT over IPv4: a reply came back");
    if (n > 12) {
        size_t off = 12;
        uint16_t qd = mdns_read_u16(reply + 4), ancount = mdns_read_u16(reply + 6), arcount = mdns_read_u16(reply + 10);
        for (uint16_t k = 0; k < qd; k++) {
            mdns_name_t skip;
            mdns_read_name(reply, (size_t) n, &off, &skip);
            off += 4;
        }
        for (unsigned int k = 0; k < (unsigned int) ancount + arcount; k++) {
            mdns_name_t owner;
            uint16_t type, klass, rdlength;
            uint32_t ttl;
            size_t rdata;
            int in_an = k < ancount;
            if (read_rr(reply, (size_t) n, &off, &owner, &type, &klass, &ttl, &rdata, &rdlength)) {
                other++;
                break;
            }
            if (in_an && type == DNS_TYPE_SRV) an_srv++;
            else if (in_an && type == DNS_TYPE_TXT) an_txt++;
            else if (!in_an && type == DNS_TYPE_A && mdns_name_equal(&owner, &m->host)) ar_a++;
            else if (!in_an && type == DNS_TYPE_AAAA && mdns_name_equal(&owner, &m->host) && rdlength == 16 &&
                     !memcmp(reply + rdata, m->ifaces[0].ipv6, 16)) ar_aaaa++;
            else if (!in_an && type == DNS_TYPE_NSEC && mdns_name_equal(&owner, &m->host)) ar_nsec_host++;
            else if (!in_an && type == DNS_TYPE_NSEC && mdns_name_equal(&owner, &m->instance_name[0])) ar_nsec_inst++;
            else other++;
        }
        CHECK(ancount == 2 && an_srv == 1 && an_txt == 1, "SRV+TXT over IPv4: answers SRV and TXT");
        CHECK(ar_a == 1 && ar_aaaa == 1, "SRV+TXT over IPv4: additional A and the link-local AAAA (both families)");
        CHECK(ar_nsec_host == 1 && ar_nsec_inst == 1, "SRV+TXT over IPv4: additional host NSEC and instance NSEC");
        CHECK(arcount == 4 && other == 0, "SRV+TXT over IPv4: nothing else in the reply");
    }
    m->sock_fd[FAM4] = -1;
    CLOSESOCKET(tx);
    CLOSESOCKET(rx);
    mdnsd_destroy(m);
}

int main(void)
{
#ifdef WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    test_on_link();
    test_adapters();
    test_handle_packet();
    test_instance_names();
    test_rate_limit_per_record();
    test_send_socket_and_stats();
    test_open_send4();
    test_send4_forced_reopen();
    test_send4_failed_reopen_retried();
    test_send4_start_remark();
    test_records_both_families();
    test_nsec_encoding();
    test_reply_both_families();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
