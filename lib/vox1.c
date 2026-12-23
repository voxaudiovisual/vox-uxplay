/*
 * vox-uxplay: the VOX1 address line (see vox1.h).
 *
 * Added by Vox Audio Visual, 2026-12-23.
 *
 * This library is free software; you can redistribute it and/or modify it under the
 * terms of the GNU Lesser General Public License as published by the Free Software
 * Foundation; either version 2.1 of the License, or (at your option) any later version.
 */

#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "vox1.h"

/* Splits off the next field: the text up to one space. Returns NULL for an empty
 * field (a doubled, leading or trailing space, or too few fields). */
static char *vox1_field(char **cursor) {
    char *field = *cursor;
    char *space;
    if (!field) {
        return NULL;
    }
    space = strchr(field, ' ');
    if (space) {
        *space = '\0';
        *cursor = space + 1;
    } else {
        *cursor = NULL;
    }
    return *field ? field : NULL;
}

static int vox1_number(const char *text, unsigned long long max, unsigned long long *value) {
    unsigned long long number = 0;
    if (!text) {
        return -1;
    }
    for (; *text; text++) {
        if (*text < '0' || *text > '9') {
            return -1;
        }
        number = number * 10 + (unsigned long long) (*text - '0');
        if (number > max) {
            return -1;
        }
    }
    *value = number;
    return 0;
}

static int vox1_ip(int family, const char *text, unsigned char *address) {
    if (!text) {
        return -1;
    }
    /* no brackets, zone suffix or host name (some inet_pton accept "%zone") */
    if (text[strspn(text, "0123456789abcdefABCDEF:.")]) {
        return -1;
    }
    return inet_pton(family == 4 ? AF_INET : AF_INET6, text, address) == 1 ? 0 : -1;
}

/* line is NUL-terminated, without its CRLF, and is modified */
static int vox1_parse(char *line, vox1_address_t *address) {
    static const unsigned char mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    static const unsigned char link_local[8] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0 };
    char *cursor = line;
    char *magic = vox1_field(&cursor);
    char *family = vox1_field(&cursor);
    char *remote = vox1_field(&cursor);
    char *remote_port = vox1_field(&cursor);
    char *local = vox1_field(&cursor);
    char *local_port = vox1_field(&cursor);
    char *scope = vox1_field(&cursor);
    unsigned long long number = 0;

    memset(address, 0, sizeof(*address));
    if (cursor || !magic || strcmp(magic, "VOX1") || !family) {
        return -1;
    }
    if (!strcmp(family, "4")) {
        address->family = 4;
        address->address_len = 4;
    } else if (!strcmp(family, "6")) {
        address->family = 6;
        address->address_len = 16;
    } else {
        return -1;
    }
    if (vox1_ip(address->family, remote, address->remote) ||
        vox1_ip(address->family, local, address->local)) {
        return -1;
    }
    if (address->family == 6 && (!memcmp(address->remote, mapped, sizeof(mapped)) ||
                                 !memcmp(address->local, mapped, sizeof(mapped)))) {
        return -1;
    }
    if (vox1_number(remote_port, 65535, &number) || !number) {
        return -1;
    }
    address->remote_port = (unsigned short) number;
    if (vox1_number(local_port, 65535, &number) || !number) {
        return -1;
    }
    address->local_port = (unsigned short) number;
    if (vox1_number(scope, 0xffffffffULL, &number)) {
        return -1;
    }
    /* utils_ipaddress_to_string() gives an empty string for any other address
     * that carries a zone id, and the worker would then have no address to use */
    if (number && (address->family != 6 || memcmp(address->remote, link_local, sizeof(link_local)))) {
        return -1;
    }
    address->scope_id = (unsigned int) number;
    return 0;
}

vox1_status_t vox1_feed(vox1_reader_t *reader, const char *data, int datalen,
                        int *consumed, vox1_address_t *address) {
    static const char magic[] = "VOX1 ";
    int used = 0;

    while (used < datalen) {
        char c = data[used++];
        if (reader->length >= VOX1_MAX_LINE) {
            *consumed = used;
            return VOX1_BAD;
        }
        reader->line[reader->length++] = c;
        /* refuse anything else at once, without waiting for a line end */
        if (reader->length <= (int) sizeof(magic) - 1 && c != magic[reader->length - 1]) {
            *consumed = used;
            return VOX1_BAD;
        }
        if (c == '\n') {
            *consumed = used;
            if (reader->length < 2 || reader->line[reader->length - 2] != '\r') {
                return VOX1_BAD;
            }
            reader->line[reader->length - 2] = '\0';
            if ((int) strlen(reader->line) != reader->length - 2) {
                return VOX1_BAD;    /* a NUL byte inside the line */
            }
            return vox1_parse(reader->line, address) ? VOX1_BAD : VOX1_DONE;
        }
    }
    *consumed = used;
    return reader->length >= VOX1_MAX_LINE ? VOX1_BAD : VOX1_MORE;
}
