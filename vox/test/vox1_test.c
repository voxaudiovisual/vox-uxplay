/*
 * Unit test for lib/vox1.c, the VOX1 address line. Plain C, no other dependency:
 *
 *   cc -Wall -Wextra -I lib vox/test/vox1_test.c lib/vox1.c -o vox1_test && ./vox1_test
 *   (MSYS2: add -lws2_32)
 */

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#include "vox1.h"

static int checks = 0;
static int failures = 0;

#define CHECK(condition, what) do { checks++; if (!(condition)) { failures++; \
    printf("FAIL line %d: %s\n", __LINE__, what); } } while (0)

/* Feeds a whole buffer in pieces of at most `piece` bytes, as a socket would. */
static vox1_status_t feed(const char *data, int datalen, int piece, int *total, vox1_address_t *address) {
    vox1_reader_t reader;
    vox1_status_t status = VOX1_MORE;
    int offset = 0;
    memset(&reader, 0, sizeof(reader));
    while (status == VOX1_MORE && offset < datalen) {
        int size = datalen - offset < piece ? datalen - offset : piece;
        int consumed = -1;
        status = vox1_feed(&reader, data + offset, size, &consumed, address);
        CHECK(consumed >= 0 && consumed <= size, "consumed is within the piece");
        offset += consumed;
    }
    *total = offset;
    return status;
}

static vox1_status_t feed_text(const char *text, vox1_address_t *address) {
    int total = 0;
    return feed(text, (int) strlen(text), 4096, &total, address);
}

static int same_address(int family, const unsigned char *got, const char *want) {
    unsigned char bytes[16];
    if (inet_pton(family == 4 ? AF_INET : AF_INET6, want, bytes) != 1) {
        return 0;
    }
    return !memcmp(got, bytes, family == 4 ? 4 : 16);
}

int main(void) {
    vox1_address_t a;
    int total;

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    /* valid IPv4 */
    CHECK(feed_text("VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0\r\n", &a) == VOX1_DONE, "v4 line");
    CHECK(a.family == 4 && a.address_len == 4, "v4 family");
    CHECK(same_address(4, a.remote, "192.0.2.10") && same_address(4, a.local, "192.0.2.1"), "v4 addresses");
    CHECK(a.remote_port == 51000 && a.local_port == 7000 && a.scope_id == 0, "v4 ports and scope");

    /* valid IPv6 */
    CHECK(feed_text("VOX1 6 2001:db8::10 65535 2001:db8::1 1 0\r\n", &a) == VOX1_DONE, "v6 line");
    CHECK(a.family == 6 && a.address_len == 16, "v6 family");
    CHECK(same_address(6, a.remote, "2001:db8::10") && same_address(6, a.local, "2001:db8::1"), "v6 addresses");
    CHECK(a.remote_port == 65535 && a.local_port == 1, "v6 ports");

    /* link-local with scope */
    CHECK(feed_text("VOX1 6 fe80::1c2a:3b4c:5d6e:7f80 51001 fe80::1 7000 12\r\n", &a) == VOX1_DONE, "link-local");
    CHECK(a.scope_id == 12, "scope id");

    /* the longest legal line fits */
    CHECK(feed_text("VOX1 6 fe80:0000:0000:0000:ffff:ffff:255.255.255.255 65535 "
                    "fe80:0000:0000:0000:ffff:ffff:255.255.255.255 65535 4294967295\r\n", &a) == VOX1_DONE,
          "longest line");

    /* a request glued behind the line stays unread */
    {
        const char *glued = "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0\r\nGET /info RTSP/1.0\r\nCSeq: 1\r\n\r\n";
        int line = (int) (strstr(glued, "GET") - glued);
        int pieces[] = { 4096, 1, 2, 3, 7, 41, 42, 43 };
        for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
            CHECK(feed(glued, (int) strlen(glued), pieces[i], &total, &a) == VOX1_DONE, "split and glued");
            CHECK(total == line, "consumed exactly the line");
            CHECK(a.remote_port == 51000 && same_address(4, a.remote, "192.0.2.10"), "split line parses the same");
        }
    }

    /* incomplete: more bytes wanted */
    CHECK(feed_text("VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0\r", &a) == VOX1_MORE, "CR without LF");
    CHECK(feed_text("VO", &a) == VOX1_MORE, "partial magic");

    /* malformed */
    {
        static const char *bad[] = {
            "GET /info RTSP/1.0\r\nCSeq: 1\r\n\r\n",
            "G",
            "VOX2 4 192.0.2.10 51000 192.0.2.1 7000 0\r\n",
            "vox1 4 192.0.2.10 51000 192.0.2.1 7000 0\r\n",
            "VOX1 5 192.0.2.10 51000 192.0.2.1 7000 0\r\n",
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0\n",                  /* bare LF */
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000\r\n",                  /* field missing */
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0 x\r\n",              /* field extra */
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0 \r\n",               /* trailing space */
            "VOX1  4 192.0.2.10 51000 192.0.2.1 7000 0\r\n",               /* double space */
            "VOX1 4 192.0.2.256 51000 192.0.2.1 7000 0\r\n",
            "VOX1 4 phone.local 51000 192.0.2.1 7000 0\r\n",
            "VOX1 4 2001:db8::10 51000 192.0.2.1 7000 0\r\n",              /* wrong family */
            "VOX1 6 192.0.2.10 51000 2001:db8::1 7000 0\r\n",
            "VOX1 6 [2001:db8::10] 51000 2001:db8::1 7000 0\r\n",
            "VOX1 6 fe80::1%5 51000 fe80::2 7000 5\r\n",                   /* zone suffix */
            "VOX1 6 ::ffff:192.0.2.10 51000 ::ffff:192.0.2.1 7000 0\r\n",  /* must be family 4 */
            "VOX1 4 192.0.2.10 0 192.0.2.1 7000 0\r\n",
            "VOX1 4 192.0.2.10 65536 192.0.2.1 7000 0\r\n",
            "VOX1 4 192.0.2.10 -1 192.0.2.1 7000 0\r\n",
            "VOX1 4 192.0.2.10 51000 192.0.2.1 70x0 0\r\n",
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 4294967296\r\n",
            "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 3\r\n",                /* scope on IPv4 */
            "VOX1 6 2001:db8::10 51000 2001:db8::1 7000 3\r\n",            /* scope, not link-local */
            "VOX1 \r\n",
        };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            CHECK(feed_text(bad[i], &a) == VOX1_BAD, bad[i]);
            CHECK(feed(bad[i], (int) strlen(bad[i]), 1, &total, &a) == VOX1_BAD, bad[i]);
        }
    }

    /* a NUL byte inside the line */
    {
        const char nul[] = "VOX1 4 192.0.2.10 51000 192.0.2.1 7000 0\0zz\r\n";
        CHECK(feed(nul, (int) sizeof(nul) - 1, 4096, &total, &a) == VOX1_BAD, "NUL byte");
    }

    /* too long: refused at 160 bytes, however it arrives */
    {
        char longline[400];
        memset(longline, '1', sizeof(longline));
        memcpy(longline, "VOX1 ", 5);
        CHECK(feed(longline, sizeof(longline), 4096, &total, &a) == VOX1_BAD, "too long");
        CHECK(total <= VOX1_MAX_LINE + 1, "stops at the limit");
        CHECK(feed(longline, VOX1_MAX_LINE, 1, &total, &a) == VOX1_BAD, "160 bytes and no LF");
        CHECK(feed(longline, VOX1_MAX_LINE - 1, 1, &total, &a) == VOX1_MORE, "159 bytes and no LF");
    }

    if (failures) {
        printf("vox1_test: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("vox1_test: %d checks passed\n", checks);
    return 0;
}
