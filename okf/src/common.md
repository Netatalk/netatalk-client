---
type: Subsystem
title: "common"
description: "2 files, 4 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/common"
tags: ["common"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

# Files

* [common/daemon_socket.c](common/daemon_socket.c.md): The daemons' listening socket, from its bind to its unlink.
* [common/daemon_socket.h](common/daemon_socket.h.md): The daemons' listening socket: its creation, its close, a stale one.

# Headers included by

* [daemon](daemon.md): 1 includes
* [fuse](fuse.md): 1 includes

# Called from

* [fuse](fuse.md): 3 calls
* [daemon](daemon.md): 2 calls

# Most called functions

* [daemon_socket_cleanup_stale](common/daemon_socket.c.md#daemon_socket_cleanup_stale): 2 callers
* [daemon_socket_close](common/daemon_socket.c.md#daemon_socket_close): 2 callers
* [daemon_socket_create](common/daemon_socket.c.md#daemon_socket_create): 2 callers
* [socket_address](common/daemon_socket.c.md#socket_address): 2 callers
