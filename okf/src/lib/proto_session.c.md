---
type: C Source File
title: "lib/proto_session.c"
description: "A session token's requests, FPGetSessionToken and FPDisconnectOldSession."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_session.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [utils.h](utils.h.md)
* System headers: `stdlib.h`, `string.h`

# Functions

### afp_getsessiontoken

```c
int afp_getsessiontoken(struct afp_server *server, int type, unsigned int timestamp, struct afp_token *outgoing_token, struct afp_token *incoming_token)
```

Defined at lines 43 to 112. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask the server for a session token, FPGetSessionToken.

Parameters:
* `server`: the logged-in server
* `type`: the token type; kLoginWithTimeAndID sends the timestamp before the client's ID
* `timestamp`: the time the client made its ID
* `outgoing_token`: the client's ID
* `incoming_token`: receives the server's token

Returns: [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s result, or -1 for a type this client does not send or a request that cannot be allocated

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_take_token](afp.c.md#afp_server_take_token)

### afp_getsessiontoken_reply

```c
int afp_getsessiontoken_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 123 to 155. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPGetSessionToken reply into the token it carries.

Parameters:
* `server`: unused
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `other`: the token, empty for a reply without one

Returns: 0, or -1 for a token longer than the reply or than a token holds

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_disconnectoldsession

```c
int afp_disconnectoldsession(struct afp_server *server, int type, struct afp_token *token)
```

Defined at lines 167 to 206. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask for a token's session on this connection, FPDisconnectOldSession.

Parameters:
* `server`: the server, logged in over the new connection
* `type`: the token's type, 0
* `token`: the token of the session to continue

Returns: the AFP result, ETIMEDOUT or a negative errno as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) gives them, or -1 for a token over AFP_TOKEN_MAX_LEN or a request that cannot be allocated

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [reconnect_held](afp.c.md#reconnect_held)
