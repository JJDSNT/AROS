/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * Formatting shared by the Bonami tools. It deliberately needs neither
 * bsdsocket.library nor a C library formatter.
 */

#include "ba_format.h"

static BOOL
BAAppendChar(char *out, LONG outmax, LONG *at, char c)
{
    if (*at >= outmax - 1) {
        return FALSE;
    }
    out[(*at)++] = c;
    out[*at] = '\0';
    return TRUE;
}

static BOOL
BAAppendUnsigned(char *out, LONG outmax, LONG *at, ULONG value, ULONG base)
{
    static const char digits[] = "0123456789abcdef";
    char reverse[16];
    LONG count = 0;

    do {
        reverse[count++] = digits[value % base];
        value /= base;
    } while (value != 0);
    while (count-- > 0) {
        if (!BAAppendChar(out, outmax, at, reverse[count])) {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL
BAIPv6NeedsScope(const UBYTE *address)
{
    return (BOOL)((address[0] == 0xfe && (address[1] & 0xc0) == 0x80) ||
        (address[0] == 0xff && (address[1] & 0x0f) <= 2));
}

BOOL
BAFormatAddress(const struct MDNSDiscoveryAddress *address,
    ULONG interfaceIndex, char *out, LONG outmax)
{
    LONG at = 0;

    if (address == NULL || out == NULL || outmax <= 0) {
        return FALSE;
    }
    out[0] = '\0';
    if (address->da_Family == MDNS_DISCOVERY_ADDR_IPV4) {
        LONG i;

        for (i = 0; i < 4; i++) {
            if (i != 0 && !BAAppendChar(out, outmax, &at, '.')) {
                return FALSE;
            }
            if (!BAAppendUnsigned(out, outmax, &at,
                    address->da_Address[i], 10)) {
                return FALSE;
            }
        }
        return TRUE;
    }
    if (address->da_Family == MDNS_DISCOVERY_ADDR_IPV6) {
        UWORD words[8];
        LONG best = -1, bestLength = 0;
        LONG i;

        for (i = 0; i < 8; i++) {
            LONG start;

            words[i] = (UWORD)((address->da_Address[i * 2] << 8) |
                address->da_Address[i * 2 + 1]);
            if (words[i] != 0) {
                continue;
            }
            start = i;
            while (i + 1 < 8 && address->da_Address[(i + 1) * 2] == 0 &&
                    address->da_Address[(i + 1) * 2 + 1] == 0) {
                i++;
            }
            if (i - start + 1 > bestLength) {
                best = start;
                bestLength = i - start + 1;
            }
        }
        if (bestLength < 2) {
            best = -1;
        }
        for (i = 0; i < 8;) {
            if (i == best) {
                if (!BAAppendChar(out, outmax, &at, ':') ||
                    !BAAppendChar(out, outmax, &at, ':')) {
                    return FALSE;
                }
                i += bestLength;
                continue;
            }
            if (at != 0 && out[at - 1] != ':' &&
                    !BAAppendChar(out, outmax, &at, ':')) {
                return FALSE;
            }
            if (!BAAppendUnsigned(out, outmax, &at, words[i], 16)) {
                return FALSE;
            }
            i++;
        }
        if (interfaceIndex != 0 && BAIPv6NeedsScope(address->da_Address)) {
            if (!BAAppendChar(out, outmax, &at, '%') ||
                !BAAppendUnsigned(out, outmax, &at, interfaceIndex, 10)) {
                return FALSE;
            }
        }
        return TRUE;
    }
    return FALSE;
}

BOOL
BAFormatWireName(const UBYTE *wire, LONG length, char *out, LONG outmax)
{
    LONG pos = 0, at = 0;

    if (wire == NULL || out == NULL || outmax <= 0 || length <= 0) {
        return FALSE;
    }
    out[0] = '\0';
    while (pos < length) {
        LONG labelLength = wire[pos++];
        LONG i;

        if (labelLength == 0) {
            if (pos != length ||
                !BAAppendChar(out, outmax, &at, '.')) {
                return FALSE;
            }
            return TRUE;
        }
        if (labelLength > 63 || labelLength > length - pos) {
            return FALSE;
        }
        if (at != 0 && !BAAppendChar(out, outmax, &at, '.')) {
            return FALSE;
        }
        for (i = 0; i < labelLength; i++) {
            UBYTE c = wire[pos++];

            if ((c == '.' || c == '\\') &&
                !BAAppendChar(out, outmax, &at, '\\')) {
                return FALSE;
            }
            if (c < 0x20 || c >= 0x7f) {
                c = '?';
            }
            if (!BAAppendChar(out, outmax, &at, (char)c)) {
                return FALSE;
            }
        }
    }
    return FALSE;
}
