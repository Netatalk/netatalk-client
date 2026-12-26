---
type: C Header File
title: "lib/dsi_protocol.h"
description: "DSI's commands, flags, options and results, and its frame header."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/dsi_protocol.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Included by

* [lib/dsi.c](dsi.c.md)
* [lib/proto_attr.c](proto_attr.c.md)
* [lib/proto_desktop.c](proto_desktop.c.md)
* [lib/proto_directory.c](proto_directory.c.md)
* [lib/proto_files.c](proto_files.c.md)
* [lib/proto_fork.c](proto_fork.c.md)
* [lib/proto_login.c](proto_login.c.md)
* [lib/proto_map.c](proto_map.c.md)
* [lib/proto_reply.c](proto_reply.c.md)
* [lib/proto_server.c](proto_server.c.md)
* [lib/proto_session.c](proto_session.c.md)
* [lib/proto_volume.c](proto_volume.c.md)
* [lib/transport.c](transport.c.md)

# Types

### struct dsi_header

Defined at line 33.
* `uint8_t flags`
* `uint8_t command`
* `uint16_t requestid`
* `int error_code`
* `unsigned int data_offset`
* `union dsi_header return_code`
* `uint32_t length`
* `uint32_t reserved`

# Macros

* Undocumented: `DSIERR_SERVBUSY`, `DSI_DSIAttention`, `DSI_DSICloseSession`, `DSI_DSICommand`, `DSI_DSIGetStatus`, `DSI_DSIOpenSession`, `DSI_DSITickle`, `DSI_DSIWrite`, `DSI_REPLY`, `DSI_REQUEST`, `kServerReplayCacheSize`
