/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 */

#ifndef BONAMI_TOOLS_BA_FORMAT_H
#define BONAMI_TOOLS_BA_FORMAT_H

#include <exec/types.h>
#include <bonami/mdns.h>

BOOL BAFormatAddress(const struct MDNSDiscoveryAddress *address,
    ULONG interfaceIndex, char *out, LONG outmax);
BOOL BAFormatWireName(const UBYTE *wire, LONG length, char *out, LONG outmax);

#endif /* BONAMI_TOOLS_BA_FORMAT_H */
