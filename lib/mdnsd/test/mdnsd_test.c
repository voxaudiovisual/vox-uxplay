/**
 * Unit tests for lib/mdnsd (Vox Audio Visual, 2026-12-15). Not part of the uxplay build; the
 * vox-windows CI workflow compiles and runs it. It includes mdnsd.c to reach its static functions.
 *
 *   cc -I lib -I lib/mdnsd lib/mdnsd/test/mdnsd_test.c -o mdnsd_test -lpthread        (POSIX)
 *   gcc -I lib -I lib/mdnsd lib/mdnsd/test/mdnsd_test.c lib/compat.c -o mdnsd_test.exe -lws2_32 -liphlpapi
 *
 * On Windows it also scans the runner's real adapters with UXPLAY_MDNS_IF set to each adapter's
 * own IPv4 address, the way Vox Cast sets it, and checks that adapter is the one used.
 *
 * Covers: the on-link rule for unicast replies (RFC 6762 section 11), including a full legacy
 * query through mdns_handle_packet over loopback; the Windows adapter rules (VPN, host-side
 * virtual switches, no default gateway, UXPLAY_MDNS_IF); the POSIX interface-name rules.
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
    CHECK(!mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet", 1, 0, 0, 0), "wired NIC with a gateway is used");
    CHECK(mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet 2", 0, 0, 0, 0), "NIC with no gateway is left out");
    CHECK(!mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet 2", 0, 1, 1, 0), "NIC with no gateway is used when UXPLAY_MDNS_IF names it");
    CHECK(mdns_adapter_rejected(L"Intel(R) Ethernet Controller I226-V", L"Ethernet", 1, 1, 0, 0), "UXPLAY_MDNS_IF set: an adapter it does not name is left out");
    CHECK(!mdns_adapter_rejected(L"Microsoft Hyper-V Network Adapter", L"Ethernet 3", 1, 0, 0, 0), "a VM's own Hyper-V NIC is used");
    CHECK(mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (WSL)", 1, 0, 0, 0), "host-side Hyper-V switch is left out");
    CHECK(mdns_adapter_rejected(L"Some NIC", L"VETHERNET (Default Switch)", 1, 0, 0, 0), "vEthernet friendly name is left out (any case)");
    CHECK(mdns_adapter_rejected(L"TAP-Windows Adapter V9", L"OpenVPN", 1, 0, 0, 0), "TAP-Windows is left out");
    CHECK(mdns_adapter_rejected(L"tap-windows adapter v9", L"x", 1, 0, 0, 0), "VPN match ignores case");
    CHECK(mdns_adapter_rejected(L"ZeroTier Virtual Port", L"ZeroTier One", 1, 0, 0, 0), "ZeroTier is left out");
    CHECK(mdns_adapter_rejected(L"Wintun Userspace Tunnel", L"x", 1, 0, 0, 0), "Wintun is left out");
    CHECK(mdns_adapter_rejected(L"WireGuard Tunnel", L"wg0", 1, 0, 0, 0), "WireGuard is left out");
    CHECK(mdns_adapter_rejected(L"Tailscale Tunnel", L"Tailscale", 1, 0, 0, 0), "Tailscale is left out");
    CHECK(mdns_adapter_rejected(L"Cisco AnyConnect Secure Mobility Client Virtual Miniport Adapter for Windows x64", L"Ethernet 4", 1, 0, 0, 0), "AnyConnect is left out");
    CHECK(mdns_adapter_rejected(L"WireGuard Tunnel", L"wg0", 1, 1, 1, 0), "a VPN adapter stays out even when named");

    /* 2026-12-15 (SAT-0003): an adapter named by its exact IPv4 address is used even when it is a
     * host-side virtual switch (a Hyper-V external switch carries the LAN); VPNs stay out. */
    CHECK(!mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (External)", 1, 1, MDNS_NAMED_ADDR, 0),
          "host-side Hyper-V switch named by IPv4 in UXPLAY_MDNS_IF is used");
    CHECK(!mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (LAN)", 0, 1, MDNS_NAMED_ADDR, 0),
          "named host-side switch with no gateway is used");
    CHECK(mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (External)", 1, 1, 0, 0) == MDNS_SKIP_NOT_NAMED,
          "UXPLAY_MDNS_IF set: an unnamed host-side switch is left out");
    CHECK(mdns_adapter_rejected(L"Tailscale Tunnel", L"Tailscale", 1, 1, MDNS_NAMED_ADDR, 0) == MDNS_SKIP_VPN,
          "Tailscale named by IPv4 stays out");
    CHECK(mdns_adapter_rejected(L"Wintun Userspace Tunnel", L"x", 1, 1, MDNS_NAMED_ADDR, 0) == MDNS_SKIP_VPN,
          "Wintun named by IPv4 stays out");
    CHECK(mdns_adapter_rejected(L"TAP-Windows Adapter V9", L"OpenVPN", 1, 1, MDNS_NAMED_NAME, 0) == MDNS_SKIP_VPN,
          "TAP-Windows named by name stays out");
    CHECK(mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (External)", 1, 0, 0, 0) == MDNS_SKIP_HOST_SWITCH,
          "unnamed host-side switch is left out by default");
    CHECK(!mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (External)", 1, 0, 0, 1),
          "fallback: a host-side switch with a gateway is used when no other adapter qualified");
    CHECK(mdns_adapter_rejected(L"Hyper-V Virtual Ethernet Adapter", L"vEthernet (Default Switch)", 0, 0, 0, 1) == MDNS_SKIP_NO_GATEWAY,
          "fallback: a host-side switch with no gateway stays out");
    CHECK(mdns_adapter_rejected(L"Realtek PCIe GbE Family Controller", L"Ethernet", 1, 1, 0, 0) == MDNS_SKIP_NOT_NAMED,
          "UXPLAY_MDNS_IF set: the Realtek NIC it does not name is left out");
    CHECK(!mdns_adapter_rejected(L"Realtek PCIe GbE Family Controller", L"Ethernet", 1, 1, MDNS_NAMED_ADDR, 0),
          "the Realtek NIC named by IPv4 is used");

    CHECK(!mdns_ifname_rejected("eth0", 1, 0, 0), "POSIX eth0 with a gateway is used");
    CHECK(mdns_ifname_rejected("eth1", 0, 0, 0), "POSIX interface with no gateway is left out");
    CHECK(!mdns_ifname_rejected("eth1", 0, 1, 1), "POSIX interface with no gateway is used when named");
    CHECK(mdns_ifname_rejected("tailscale0", 1, 0, 0) && mdns_ifname_rejected("wg0", 1, 0, 0) &&
          mdns_ifname_rejected("zt5u4abc", 1, 0, 0) && mdns_ifname_rejected("tap0", 1, 0, 0),
          "POSIX VPN interface names are left out");

    set_filter("Ethernet 2, 10.10.30.175");
    CHECK(mdns_filter_set(), "UXPLAY_MDNS_IF is seen");
    CHECK(mdns_iface_named("ethernet 2", 0) == MDNS_NAMED_NAME, "UXPLAY_MDNS_IF names an interface by name (any case)");
    {
        struct in_addr a;
        inet_pton(AF_INET, "10.10.30.175", &a);
        CHECK(mdns_iface_named("Ethernet", a.s_addr) == MDNS_NAMED_ADDR, "UXPLAY_MDNS_IF names an interface by IPv4 address");
        CHECK(mdns_iface_named(NULL, a.s_addr) == MDNS_NAMED_ADDR, "UXPLAY_MDNS_IF names an address with no interface name");
        inet_pton(AF_INET, "10.10.30.176", &a);
        CHECK(!mdns_iface_named("Ethernet", a.s_addr), "UXPLAY_MDNS_IF does not name another interface");
    }
    set_filter(NULL);
}

/* The runner's real adapters: for each adapter the default scan uses, UXPLAY_MDNS_IF set to its
 * IPv4 address (as Vox Cast sets it) must keep that adapter, with that address, and only it. */
static void test_real_scan(void)
{
    mdns_iface_t all[MDNS_MAX_IFACES];
    char skipped[MDNS_SKIPPED_MAX];
    int n;

    set_filter(NULL);
    n = mdns_scan_ifaces(all, MDNS_MAX_IFACES, skipped, sizeof(skipped));
    printf("info: default scan: %d interface(s); skipped: %s\n", n, skipped[0] ? skipped : "none");
    CHECK(n > 0, "default scan finds at least one adapter on this machine");
    for (int i = 0; i < n; i++) {
        mdns_iface_t one[MDNS_MAX_IFACES];
        char ip[INET_ADDRSTRLEN] = "";
        char what[256];
        struct in_addr in;
        int m;
        if (!all[i].ipv4) {
            continue;
        }
        in.s_addr = all[i].ipv4;
        inet_ntop(AF_INET, &in, ip, sizeof(ip));
        set_filter(ip);
        m = mdns_scan_ifaces(one, MDNS_MAX_IFACES, skipped, sizeof(skipped));
        printf("info: UXPLAY_MDNS_IF=%s: %d interface(s)%s%s; skipped: %s\n", ip, m, m ? ", first " : "",
               m ? one[0].name : "", skipped[0] ? skipped : "none");
        snprintf(what, sizeof(what), "UXPLAY_MDNS_IF=%s keeps exactly \"%s\" with that address", ip, all[i].name);
        CHECK(m == 1 && one[0].ipv4 == all[i].ipv4 && !strcmp(one[0].name, all[i].name), what);
    }
    set_filter("203.0.113.254");
    n = mdns_scan_ifaces(all, MDNS_MAX_IFACES, skipped, sizeof(skipped));
    CHECK(n == 0, "UXPLAY_MDNS_IF naming an address no adapter has keeps nothing");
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
    test_real_scan();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
