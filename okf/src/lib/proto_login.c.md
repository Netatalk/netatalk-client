---
type: C Source File
title: "lib/proto_login.c"
description: "FPLogin, FPLoginExt, FPLoginCont, FPLogout and FPChangePassword."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_login.c"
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

### afp_logout

```c
int afp_logout(struct afp_server *server, int wait)
```

Defined at lines 40 to 54. Declared in [lib/afp_internal.h](afp_internal.h.md).

Log out with FPLogout.

Parameters:
* `server`: the server
* `wait`: the reply's wait, as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) takes it

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_logout](afp.c.md#afp_server_logout), [reconnect_held](afp.c.md#reconnect_held)

Mentioned in the documentation of: [afp_server_logout](afp.c.md#afp_server_logout)

### afp_login_reply

```c
int afp_login_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 56 to 80. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_changepassword

```c
int afp_changepassword(struct afp_server *server, const char *uaname, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 82 to 125. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called by: [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd), [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd), [dhx_passwd](uams_dhx.c.md#dhx_passwd), [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### afp_changepassword_reply

```c
int afp_changepassword_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 127 to 148. Declared in [lib/afp_replies.h](afp_replies.h.md).

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_login

```c
int afp_login(struct afp_server *server, const char *uaname, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 163 to 205. Declared in [lib/afp_internal.h](afp_internal.h.md).

Log in with FPLogin.

Parameters:
* `server`: the server
* `ua_name`: the UAM's name
* `userauthinfo`: the UAM's authentication info, or NULL for none
* `userauthinfo_len`: bytes of userauthinfo, 0 for none
* `rx`: receives the reply's authentication info, or NULL

Returns: the server's AFP result, -1 when the request cannot be built, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when it fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal), [log_for_client](log.c.md#log_for_client)

Called by: [cleartxt_login](uams_clrtxt.c.md#cleartxt_login), [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [noauth_login](uams.c.md#noauth_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login)

### afp_loginext

```c
int afp_loginext(struct afp_server *server, const char *uaname, const char *username, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 221 to 301. Declared in [lib/afp_internal.h](afp_internal.h.md).

Log in with FPLoginExt, the AFP 3 login, naming the user in UTF-8.

Parameters:
* `server`: the server
* `ua_name`: the UAM's name
* `username`: the user's name
* `userauthinfo`: the UAM's authentication info
* `userauthinfo_len`: bytes of userauthinfo
* `rx`: receives the reply's authentication info, or NULL

Returns: the server's AFP result, -1 when the request cannot be built, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when it fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal), [log_for_client](log.c.md#log_for_client)

Called by: [srp_login](uams_srp.c.md#srp_login)

### afp_logincont

```c
int afp_logincont(struct afp_server *server, unsigned short id, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 304 to 341. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [log_for_client](log.c.md#log_for_client)

Called by: [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [srp_login](uams_srp.c.md#srp_login)
