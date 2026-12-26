---
type: C Header File
title: "lib/dsi.h"
description: "DSI requests and reply waits of a session."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/dsi.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)

# Included by

* [daemon/commands.c](../daemon/commands.c.md)
* [daemon/daemon.c](../daemon/daemon.c.md)
* [daemon/daemon_client.c](../daemon/daemon_client.c.md)
* [fuse/commands.c](../fuse/commands.c.md)
* [fuse/daemon.c](../fuse/daemon.c.md)
* [fuse/fuse_fs.c](../fuse/fuse_fs.c.md)
* [lib/afp.c](afp.c.md)
* [lib/connect.c](connect.c.md)
* [lib/dsi.c](dsi.c.md)
* [lib/forklist.c](forklist.c.md)
* [lib/identify.c](identify.c.md)
* [lib/loop.c](loop.c.md)
* [lib/midlevel.c](midlevel.c.md)
* [lib/proto_attr.c](proto_attr.c.md)
* [lib/proto_desktop.c](proto_desktop.c.md)
* [lib/proto_directory.c](proto_directory.c.md)
* [lib/proto_files.c](proto_files.c.md)
* [lib/proto_fork.c](proto_fork.c.md)
* [lib/proto_login.c](proto_login.c.md)
* [lib/proto_map.c](proto_map.c.md)
* [lib/proto_server.c](proto_server.c.md)
* [lib/proto_session.c](proto_session.c.md)
* [lib/proto_volume.c](proto_volume.c.md)
* [lib/resource.c](resource.c.md)
* [lib/server.c](server.c.md)
* [lib/status.c](status.c.md)
* [lib/transport.c](transport.c.md)
* [lib/uams.c](uams.c.md)
* [lib/uams_clrtxt.c](uams_clrtxt.c.md)
* [lib/uams_dhx.c](uams_dhx.c.md)
* [lib/uams_dhx2.c](uams_dhx2.c.md)
* [lib/uams_randnum.c](uams_randnum.c.md)
* [lib/uams_srp.c](uams_srp.c.md)

# Types

### struct dsi_request

Defined at line 18.
* `unsigned short requestid`
* `unsigned char subcommand`
* `unsigned char dsi_command`: the DSI command of its frame, which its reply repeats
* `void * other`
* `int wait`
* `struct timespec deadline`
* `int done_waiting`
* `int receiving`: whether the receiver holds the request, which its sender then keeps
* `pthread_cond_t waiting_cond`
* `pthread_mutex_t waiting_mutex`
* `struct dsi_request * next`
* `int return_code`
* `unsigned int connection_generation`
* `afpc_dsi_reply_handler reply_handler`
* `struct afp_rx_buffer * stream_buffer`

# Typedefs and enums

* `typedef int(* afpc_dsi_reply_handler`

# Macros

* Undocumented: `AFP_DATA_BYTES_PER_SECOND`, `DSI_BLOCK_TIMEOUT`, `DSI_DEFAULT_TIMEOUT`, `DSI_DONT_WAIT`, `DSI_LOGIN_TIMEOUT`, `DSI_MAX_TRANSFER_WAIT`, `DSI_OPENVOLUME_TIMEOUT`, `DSI_SERVER_DEFAULT_TIMEOUT`, `DSI_TIMECAPSULE_DEFAULT_TIMEOUT`
