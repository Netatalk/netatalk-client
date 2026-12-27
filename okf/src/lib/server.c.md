---
type: C Source File
title: "lib/server.c"
description: "The steps of a connection after the socket: session, version, login."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/server.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [client.h](client.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [uam_registry.h](uam_registry.h.md)
* [users.h](users.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `string.h`, `sys/time.h`, `time.h`

# Functions

### afp_server_complete_connection

```c
struct afp_server * afp_server_complete_connection(void *priv, struct afp_server *server, char *username, char *password, unsigned int requested_version, unsigned int uam_mask)
```

Defined at lines 52 to 194. Declared in [lib/afp_internal.h](afp_internal.h.md).

Open the DSI session, log in, take its token, read server parameters.

The password is wiped as soon as the login returns, whether or not it succeeded.

Parameters:
* `priv`: the caller's context for log messages
* `server`: server with a connected socket and its status's versions and UAMs
* `username`: the user to log in as
* `password`: the user's password
* `requested_version`: the highest AFP version to use, 0 for the highest both sides support
* `uam_mask`: the UAMs the caller allows

Returns: server, or NULL with errno set and the server removed

Calls: [afp_date_to_unix](proto_server.c.md#afp_date_to_unix), [afp_getsrvrmsg](proto_server.c.md#afp_getsrvrmsg), [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms), [afp_lock_server_list](afp.c.md#afp_lock_server_list), [afp_server_login](afp.c.md#afp_server_login), [afp_server_logout](afp.c.md#afp_server_logout), [afp_server_open_session](afp.c.md#afp_server_open_session), [afp_server_remove](afp.c.md#afp_server_remove), [afp_server_take_token](afp.c.md#afp_server_take_token), [afp_unlock_server_list](afp.c.md#afp_unlock_server_list), [afp_validate_username](utils.c.md#afp_validate_username), [log_for_client](log.c.md#log_for_client), [pick_uam](afp.c.md#pick_uam), [pick_version](afp.c.md#pick_version), [uam_bitmap_to_string](uams_def.c.md#uam_bitmap_to_string), [uam_min_afp_version](uams.c.md#uam_min_afp_version), [uams_for_afp_version](uams.c.md#uams_for_afp_version)

Called by: [afp_server_full_connect](connect.c.md#afp_server_full_connect), [getstatus](../cmdline/getstatus.c.md#getstatus)
