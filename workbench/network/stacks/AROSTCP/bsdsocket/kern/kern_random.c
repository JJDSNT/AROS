/*
 * Copyright (C) 2026 The AROS Dev Team
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Random bytes for the stack: the keys of the TCP initial sequence numbers
 * (RFC 6528), the ephemeral ports (RFC 6056), the IPv4 and IPv6 fragment
 * identifications (RFC 7739), the IIDs of temporary addresses (RFC 8981).
 *
 * They come from the C runtime's arc4random_buf(), which draws on
 * entropy.resource, which has a stock for small requests, and on its own
 * fallback where there is none.
 */

#include <conf.h>

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/synch.h>

#include <stdlib.h>

#include <kern/amiga_includes.h>
#include <protos/kern/kern_random_protos.h>

void
kern_random(void *buf, size_t len)
{
    arc4random_buf(buf, len);
}

u_int32_t
kern_random32(void)
{
    u_int32_t v;

    kern_random(&v, sizeof(v));
    return v;
}
