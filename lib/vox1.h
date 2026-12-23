/*
 * vox-uxplay: the VOX1 address line.
 *
 * Added by Vox Audio Visual, 2026-12-23.
 *
 * This library is free software; you can redistribute it and/or modify it under the
 * terms of the GNU Lesser General Public License as published by the Free Software
 * Foundation; either version 2.1 of the License, or (at your option) any later version.
 *
 * A "-vox-worker" receives its connections from a front door on 127.0.0.1. The first
 * bytes the door writes on every connection say where the phone really is:
 *
 *   VOX1 <4|6> <remoteAddr> <remotePort> <localAddr> <localPort> <scopeId>\r\n
 *
 * ASCII, at most VOX1_MAX_LINE bytes with the CRLF, single spaces, numeric addresses
 * with no brackets and no zone suffix. scopeId is the interface index of an IPv6
 * link-local remote address, else 0. An IPv4-mapped address is sent as family 4.
 */

#ifndef VOX1_H
#define VOX1_H

#define VOX1_MAX_LINE 160

typedef struct {
    int family;                 /* 4 or 6 */
    int address_len;            /* 4 or 16 */
    unsigned char remote[16];
    unsigned char local[16];
    unsigned short remote_port;
    unsigned short local_port;
    unsigned int scope_id;
} vox1_address_t;

typedef struct {
    int length;
    char line[VOX1_MAX_LINE + 1];
} vox1_reader_t;

typedef enum {
    VOX1_MORE = 0,              /* no CRLF yet: consume the bytes and read more */
    VOX1_DONE,                  /* the line is complete and valid */
    VOX1_BAD                    /* malformed or too long: close the connection */
} vox1_status_t;

/* Takes bytes seen on the connection (for example with recv MSG_PEEK) and sets
 * *consumed to the number of them that belong to the line. It never counts a byte
 * after the LF, so the request behind the line stays in the socket. A reader starts
 * zeroed. */
vox1_status_t vox1_feed(vox1_reader_t *reader, const char *data, int datalen,
                        int *consumed, vox1_address_t *address);

#endif
