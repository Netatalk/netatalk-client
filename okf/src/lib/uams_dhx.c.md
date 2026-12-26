---
type: C Source File
title: "lib/uams_dhx.c"
description: "The DHCAST128 UAM."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams_dhx.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [uam_registry.h](uam_registry.h.md)
* [uams.h](uams.h.md)
* [utils.h](utils.h.md)
* System headers: `assert.h`, `bsd/string.h`, `gcrypt.h`, `stdlib.h`, `string.h`

# Functions

### dhx_login

```c
int dhx_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 77 to 293. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_login](proto_login.c.md#afp_login), [afp_logincont](proto_login.c.md#afp_logincont), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Uses file-scope variables: `dhx_c2siv`, `dhx_s2civ`, `g_binary`, `p_binary`

Dispatched via: [uam_dhx](uams.c.md#uam_dhx)

### dhx_passwd

```c
int dhx_passwd(struct afp_server *server, char *username, char *passwd, char *newpasswd)
```

Defined at lines 349 to 596. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_changepassword](proto_login.c.md#afp_changepassword), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called through [`afp_uam::do_server_passwd`](uams.c.md#struct-afp_uam) by: [afp_dopasswd](uams.c.md#afp_dopasswd)

Uses file-scope variables: `dhx_c2siv`, `dhx_s2civ`, `g_binary`, `p_binary`

Dispatched via: [uam_dhx](uams.c.md#uam_dhx)

# File-scope variables

`dhx_c2siv`, `dhx_s2civ`, `g_binary`, `p_binary`
