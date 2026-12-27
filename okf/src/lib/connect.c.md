---
type: C Source File
title: "lib/connect.c"
description: "Address lookup and the full connection of a server, through login."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/connect.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [client.h](client.h.md)
* [codepage.h](codepage.h.md)
* [dsi.h](dsi.h.md)
* [uam_registry.h](uam_registry.h.md)
* [users.h](users.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `netdb.h`, `signal.h`, `string.h`, `sys/socket.h`

# Functions

### afp_get_address

```c
struct addrinfo * afp_get_address(void *priv, const char *hostname, unsigned int port)
```

Defined at lines 37 to 56. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_full_connect](connect.c.md#afp_server_full_connect), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

### afp_server_full_connect

```c
struct afp_server * afp_server_full_connect(void *priv, struct afp_connection_request *req)
```

Defined at lines 67 to 128. Declared in [lib/afp_internal.h](afp_internal.h.md).

Connect to a server and log in, as a mount or a session needs.

Parameters:
* `priv`: the caller's context for log messages
* `req`: the server's URL, the login it asks for, and its UAM mask, which can change to guest

Returns: the connected server, or NULL with errno set

Calls: [afp_get_address](connect.c.md#afp_get_address), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_init](afp.c.md#afp_server_init), [afp_server_release](afp.c.md#afp_server_release), [afp_server_remove](afp.c.md#afp_server_remove), [afp_validate_username](utils.c.md#afp_validate_username), [log_for_client](log.c.md#log_for_client)

Called by: [afpc_transport_connect](transport.c.md#afpc_transport_connect), [list_authenticated_volumes](../fuse/client.c.md#list_authenticated_volumes), [process_connect](../daemon/commands.c.md#process_connect), [process_mount](../fuse/commands.c.md#process_mount)
