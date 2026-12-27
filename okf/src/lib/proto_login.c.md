---
type: C Source File
title: "lib/proto_login.c"
description: "FPLogin, FPLoginExt, FPLoginCont, FPLogout and FPChangePassword."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_login.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [proto_login.h](proto_login.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `limits.h`, `stdlib.h`, `string.h`

# Functions

### write_uint16_be

```c
static void write_uint16_be(uint8_t **cursor, uint16_t value)
```

Defined at lines 36 to 41.

Called by: [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload), [write_loginext_name](proto_login.c.md#write_loginext_name)

### write_pascal_string

```c
static void write_pascal_string(uint8_t **cursor, const char *value, size_t value_len)
```

Defined at lines 43 to 49.

Called by: [afp_login_build_payload](proto_login.c.md#afp_login_build_payload), [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload)

### write_loginext_name

```c
static void write_loginext_name(uint8_t **cursor, const char *value, size_t value_len)
```

Defined at lines 51 to 57.

Calls: [write_uint16_be](proto_login.c.md#write_uint16_be)

Called by: [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload)

### afp_loginext_build_payload

```c
int afp_loginext_build_payload(const char *afp_version, const char *uam_name, const char *username, const char *directory_domain, const void *userauthinfo, size_t userauthinfo_len, uint8_t **payload_out, size_t *payload_len_out)
```

Defined at lines 59 to 155.

Calls: [afp_validate_username](utils.c.md#afp_validate_username), [afp_validate_utf8_name](utils.c.md#afp_validate_utf8_name), [write_loginext_name](proto_login.c.md#write_loginext_name), [write_pascal_string](proto_login.c.md#write_pascal_string), [write_uint16_be](proto_login.c.md#write_uint16_be)

Called by: [afp_login_initial_build_payload](proto_login.c.md#afp_login_initial_build_payload)

### afp_loginext_payload_free

```c
void afp_loginext_payload_free(uint8_t *payload, size_t payload_len)
```

Defined at lines 157 to 163.

Called by: [afp_login_initial](proto_login.c.md#afp_login_initial)

### afp_login_build_payload

```c
static int afp_login_build_payload(const char *afp_version, const char *uam_name, const char *username, int pad_before_authinfo, const void *userauthinfo, size_t userauthinfo_len, uint8_t **payload_out, size_t *payload_len_out)
```

Defined at lines 165 to 262.

Calls: [afp_validate_utf8_name](utils.c.md#afp_validate_utf8_name), [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [write_pascal_string](proto_login.c.md#write_pascal_string)

Called by: [afp_login_initial_build_payload](proto_login.c.md#afp_login_initial_build_payload)

### afp_login_initial_build_payload

```c
int afp_login_initial_build_payload(int afp_version_number, const char *afp_version, const char *uam_name, const char *username, int pad_before_authinfo, const void *userauthinfo, size_t userauthinfo_len, uint8_t **payload_out, size_t *payload_len_out)
```

Defined at lines 264 to 286.

Calls: [afp_login_build_payload](proto_login.c.md#afp_login_build_payload), [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload)

Called by: [afp_login_initial](proto_login.c.md#afp_login_initial)

### afp_logout

```c
int afp_logout(struct afp_server *server, int wait)
```

Defined at lines 296 to 310. Declared in [lib/afp_internal.h](afp_internal.h.md).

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

Defined at lines 312 to 336. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_changepassword

```c
int afp_changepassword(struct afp_server *server, const char *uaname, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 338 to 381. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called by: [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd), [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd), [dhx_passwd](uams_dhx.c.md#dhx_passwd), [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### afp_changepassword_reply

```c
int afp_changepassword_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 383 to 404. Declared in [lib/afp_replies.h](afp_replies.h.md).

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_login_initial

```c
int afp_login_initial(struct afp_server *server, const char *uaname, const char *username, int pad_before_authinfo, const void *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 418 to 489. Declared in [lib/afp_internal.h](afp_internal.h.md).

Send FPLogin or FPLoginExt for the negotiated AFP version.

Parameters:
* `server`: the server
* `ua_name`: the UAM's name
* `username`: the user's name, or NULL for a guest
* `pad_before_authinfo`: whether FPLogin aligns UAM data
* `userauthinfo`: the UAM's authentication info, or NULL
* `userauthinfo_len`: bytes of userauthinfo, 0 for none
* `rx`: receives reply data, or NULL

Returns: the server's AFP result or an error building or sending the request

Calls: [afp_login_initial_build_payload](proto_login.c.md#afp_login_initial_build_payload), [afp_loginext_payload_free](proto_login.c.md#afp_loginext_payload_free), [afp_validate_username](utils.c.md#afp_validate_username), [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [log_for_client](log.c.md#log_for_client)

Called by: [cleartxt_login](uams_clrtxt.c.md#cleartxt_login), [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [noauth_login](uams.c.md#noauth_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [srp_login](uams_srp.c.md#srp_login)

### afp_logincont

```c
int afp_logincont(struct afp_server *server, unsigned short id, char *userauthinfo, unsigned int userauthinfo_len, struct afp_rx_buffer *rx)
```

Defined at lines 492 to 529. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [log_for_client](log.c.md#log_for_client)

Called by: [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [srp_login](uams_srp.c.md#srp_login)
