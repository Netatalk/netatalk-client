---
type: C Source File
title: "lib/proto_volume.c"
description: "AFP volume requests: opening and closing volumes, volume parameters."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_volume.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [utils.h](utils.h.md)
* System headers: `stdlib.h`, `string.h`

# Functions

### take_parameter

```c
static int take_parameter(const char **p, const char *end, void *field, size_t len)
```

Defined at lines 43 to 56.

Take a volume parameter from a reply, at any alignment.

Parameters:
* `p`: the parameter, advanced past it
* `end`: the reply's end
* `field`: receives the parameter's bytes, in network order, or NULL for a parameter to step over
* `len`: bytes of the parameter

Returns: 0, or -1 for a reply too short for the parameter

Called by: [parse_volbitmap_reply](proto_volume.c.md#parse_volbitmap_reply)

### parse_volbitmap_reply

```c
static int parse_volbitmap_reply(struct afp_server *server, struct afp_volume *tmpvol, unsigned short bitmap, const char *msg, unsigned int size)
```

Defined at lines 71 to 178.

Read the volume parameters a bitmap names from a reply.

Each parameter follows the one before, in the bitmap's order, at whatever offset that leaves it.

Parameters:
* `server`: the server, whose AFP 2 dates are its local time
* `tmpvol`: the volume, which receives the parameters
* `bitmap`: the parameters the reply carries
* `msg`: the reply's parameters, after its bitmap
* `size`: bytes of msg

Returns: 0, or -1 for a reply too short for its bitmap's parameters

Calls: [afp_date_to_unix](proto_server.c.md#afp_date_to_unix), [ntoh64](utils.h.md#ntoh64), [take_parameter](proto_volume.c.md#take_parameter)

Called by: [afp_getvolparms_reply](proto_volume.c.md#afp_getvolparms_reply), [afp_volopen_reply](proto_volume.c.md#afp_volopen_reply)

### afp_volclose

```c
int afp_volclose(struct afp_volume *volume)
```

Defined at lines 180 to 196. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

### afp_volopen_reply

```c
int afp_volopen_reply(struct afp_server *server, char *buf, unsigned int size, void *ignored)
```

Defined at lines 199 to 235. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [convert_mac_roman_to_utf8](codepage.c.md#convert_mac_roman_to_utf8), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [parse_volbitmap_reply](proto_volume.c.md#parse_volbitmap_reply)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_volopen

```c
int afp_volopen(struct afp_volume *volume, unsigned short bitmap, char *password)
```

Defined at lines 237 to 292. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called by: [open_volume](afp.c.md#open_volume)

### afp_getvolparms_reply

```c
int afp_getvolparms_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 295 to 325. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client), [parse_volbitmap_reply](proto_volume.c.md#parse_volbitmap_reply)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getvolparms

```c
int afp_getvolparms(struct afp_volume *volume, unsigned short bitmap)
```

Defined at lines 327 to 348. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [ml_statfs](midlevel.c.md#ml_statfs)
