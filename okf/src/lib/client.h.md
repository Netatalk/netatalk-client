---
type: C Header File
title: "lib/client.h"
description: "A front end's callbacks, the log calls and the loop's wake-up call."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/client.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* System headers: `stdarg.h`, `stdio.h`, `sys/select.h`, `syslog.h`, `unistd.h`

# Included by

* [daemon/commands.c](../daemon/commands.c.md)
* [daemon/daemon_client.c](../daemon/daemon_client.c.md)
* [daemon/stateless.c](../daemon/stateless.c.md)
* [fuse/client.c](../fuse/client.c.md)
* [fuse/commands.c](../fuse/commands.c.md)
* [fuse/fuse_error.c](../fuse/fuse_error.c.md)
* [lib/afp.c](afp.c.md)
* [lib/afp_internal.h](afp_internal.h.md)
* [lib/afp_url.c](afp_url.c.md)
* [lib/client.c](client.c.md)
* [lib/connect.c](connect.c.md)
* [lib/dsi.c](dsi.c.md)
* [lib/log.c](log.c.md)
* [lib/proto_reply.c](proto_reply.c.md)
* [lib/server.c](server.c.md)
* [lib/transport.c](transport.c.md)

# Types

### struct libafpclient

Defined at line 31.
* `int(* unmount_volume`: Assigned in [client](../daemon/daemon.c.md#client), [client](../fuse/commands.c.md#client); called through by [afp_unmount_volume](afp.c.md#afp_unmount_volume).
* `void(* log_for_client`: Assigned in [client](../daemon/daemon.c.md#client), [client](../fuse/client.c.md#client), [client](../fuse/commands.c.md#client), [getstatus_client](../cmdline/getstatus.c.md#getstatus_client), [null_afpclient](client.c.md#null_afpclient), [transport_client](transport.c.md#transport_client); called through by [log_for_clientf](log.c.md#log_for_clientf).
* `void(* forced_ending_hook`: Assigned in [client](../daemon/daemon.c.md#client), [client](../fuse/commands.c.md#client); called through by [just_end_it_now](loop.c.md#just_end_it_now).
* `int(* scan_extra_fds`: Assigned in [client](../daemon/daemon.c.md#client), [client](../fuse/commands.c.md#client); called through by [afp_main_loop](loop.c.md#afp_main_loop).
* `void(* loop_started`: Called through by [afp_main_loop](loop.c.md#afp_main_loop).
* `int(* log_enabled`: whether [log_for_client()](client.h.md#struct-libafpclient) keeps a level's messages; NULL keeps all Assigned in [client](../daemon/daemon.c.md#client), [client](../fuse/client.c.md#client), [client](../fuse/commands.c.md#client), [getstatus_client](../cmdline/getstatus.c.md#getstatus_client); called through by [log_for_clientf](log.c.md#log_for_clientf).

# Typedefs and enums

* `enum logtypes`: `AFPFSD`

# Macros

* Undocumented: `LOG_METHOD_STDOUT`, `LOG_METHOD_SYSLOG`, `MAXLOGSIZE`, `MAX_CLIENT_RESPONSE`, `MAX_ERROR_LEN`, `VOLNAME_LEN`, `log_for_client`
