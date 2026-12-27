---
type: C Header File
title: "lib/utils.h"
description: "String, path and log level helpers."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/utils.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* System headers: `arpa/inet.h`, `stdint.h`, `stdio.h`

# Included by

* [cmdline/cmdline_afp.c](../cmdline/cmdline_afp.c.md)
* [cmdline/cmdline_main.c](../cmdline/cmdline_main.c.md)
* [cmdline/getstatus.c](../cmdline/getstatus.c.md)
* [daemon/commands.c](../daemon/commands.c.md)
* [daemon/daemon.c](../daemon/daemon.c.md)
* [daemon/daemon_client.c](../daemon/daemon_client.c.md)
* [daemon/stateless.c](../daemon/stateless.c.md)
* [fuse/client.c](../fuse/client.c.md)
* [fuse/commands.c](../fuse/commands.c.md)
* [fuse/daemon.c](../fuse/daemon.c.md)
* [lib/afp.c](afp.c.md)
* [lib/afp_url.c](afp_url.c.md)
* [lib/codepage.c](codepage.c.md)
* [lib/connect.c](connect.c.md)
* [lib/dsi.c](dsi.c.md)
* [lib/forklist.c](forklist.c.md)
* [lib/listing.c](listing.c.md)
* [lib/log.c](log.c.md)
* [lib/loop.c](loop.c.md)
* [lib/lowlevel.c](lowlevel.c.md)
* [lib/midlevel.c](midlevel.c.md)
* [lib/proto_attr.c](proto_attr.c.md)
* [lib/proto_desktop.c](proto_desktop.c.md)
* [lib/proto_directory.c](proto_directory.c.md)
* [lib/proto_files.c](proto_files.c.md)
* [lib/proto_fork.c](proto_fork.c.md)
* [lib/proto_login.c](proto_login.c.md)
* [lib/proto_map.c](proto_map.c.md)
* [lib/proto_replyblock.c](proto_replyblock.c.md)
* [lib/proto_server.c](proto_server.c.md)
* [lib/proto_session.c](proto_session.c.md)
* [lib/proto_volume.c](proto_volume.c.md)
* [lib/server.c](server.c.md)
* [lib/transport.c](transport.c.md)
* [lib/uams.c](uams.c.md)
* [lib/uams_clrtxt.c](uams_clrtxt.c.md)
* [lib/uams_dhx.c](uams_dhx.c.md)
* [lib/uams_dhx2.c](uams_dhx2.c.md)
* [lib/uams_randnum.c](uams_randnum.c.md)
* [lib/uams_srp.c](uams_srp.c.md)
* [lib/utils.c](utils.c.md)

# Functions

### hton64

```c
static uint64_t hton64(uint64_t value)
```

Defined at lines 19 to 27.

Called by: [afp_byterangelockext](proto_fork.c.md#afp_byterangelockext), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_readext](proto_files.c.md#afp_readext), [afp_setextattr](proto_attr.c.md#afp_setextattr), [afp_setforkparms](proto_fork.c.md#afp_setforkparms), [afp_writeext](proto_files.c.md#afp_writeext), [ntoh64](utils.h.md#ntoh64)

### ntoh64

```c
static uint64_t ntoh64(uint64_t value)
```

Defined at lines 29 to 32.

Calls: [hton64](utils.h.md#hton64)

Called by: [afp_byterangelockext_reply](proto_fork.c.md#afp_byterangelockext_reply), [afp_writeext_reply](proto_files.c.md#afp_writeext_reply), [parse_u64](proto_replyblock.c.md#parse_u64), [parse_volbitmap_reply](proto_volume.c.md#parse_volbitmap_reply)

# Macros

* Undocumented: `max`, `min`
