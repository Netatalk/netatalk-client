---
type: C Source File
title: "common/daemon_socket.c"
description: "The daemons' listening socket, from its bind to its unlink."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/common/daemon_socket.c"
tags: ["common"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [common](../common.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [daemon_socket.h](daemon_socket.h.md)
* System headers: `bsd/string.h`, `errno.h`, `fcntl.h`, `stddef.h`, `stdio.h`, `string.h`, `sys/socket.h`, `sys/stat.h`, `sys/un.h`, `unistd.h`

# Functions

### socket_address

```c
static int socket_address(struct sockaddr_un *address, const char *socket_path, socklen_t *address_len)
```

Defined at lines 39 to 62.

Called by: [daemon_socket_cleanup_stale](daemon_socket.c.md#daemon_socket_cleanup_stale), [daemon_socket_create](daemon_socket.c.md#daemon_socket_create)

### daemon_socket_create

```c
int daemon_socket_create(const char *socket_path, int backlog)
```

Defined at lines 74 to 124.

Listen on a daemon's socket, taking over a stale one at its path.

The listener closes on exec, so no process the daemon starts, such as a mount's daemon, keeps it answering once the daemon has gone.

Parameters:
* `socket_path`: the socket's path
* `backlog`: the listener's backlog

Returns: the listening socket, or -1

Calls: [daemon_socket_cleanup_stale](daemon_socket.c.md#daemon_socket_cleanup_stale), [socket_address](daemon_socket.c.md#socket_address)

Called by: [startup_listener](../daemon/daemon.c.md#startup_listener), [startup_listener](../fuse/daemon.c.md#startup_listener)

### daemon_socket_cleanup_stale

```c
int daemon_socket_cleanup_stale(const char *socket_path)
```

Defined at lines 126 to 186.

Calls: [socket_address](daemon_socket.c.md#socket_address)

Called by: [daemon_socket_create](daemon_socket.c.md#daemon_socket_create), [remove_other_daemon](../fuse/daemon.c.md#remove_other_daemon)

### daemon_socket_close

```c
void daemon_socket_close(int fd, const char *socket_path)
```

Defined at lines 197 to 206.

Retire a daemon's listener.

The name goes first: a client that connects once the listener has closed is refused, starts a daemon of its own, and that daemon's name must stay.

Parameters:
* `fd`: the listener, or -1
* `socket_path`: its name, or NULL

Called by: [close_commands](../daemon/daemon.c.md#close_commands), [close_commands](../fuse/daemon.c.md#close_commands)
