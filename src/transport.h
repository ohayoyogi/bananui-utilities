/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
#include <sys/types.h>
/* The fake transport uses AF_UNIX datagrams: little-endian node and port (u32 each),
 * followed by the unmodified QRTR payload. It otherwise uses the same code path. */
typedef struct { int fd; gboolean fake; guint32 local_node; } LocTransport;
#define LOC_CTRL 0xfffffffeu
gboolean loc_transport_open(LocTransport *t, int fake_fd);
gboolean loc_transport_send(LocTransport *t, guint32 node, guint32 port, const void *data, gsize size);
ssize_t loc_transport_receive(LocTransport *t, guint32 *node, guint32 *port, void *data, gsize size);
gboolean loc_transport_lookup(LocTransport *t);
void loc_transport_close(LocTransport *t);
guint16 loc_u16(const guint8 *p);
guint32 loc_u32(const guint8 *p);
