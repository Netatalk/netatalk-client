---
type: C Source File
title: "lib/uams_clrtxt.c"
description: "The Cleartxt Passwrd UAM."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams_clrtxt.c"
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
* System headers: `bsd/string.h`, `stdlib.h`, `string.h`

# Functions

### cleartxt_login

```c
int cleartxt_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 58 to 100. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_login](proto_login.c.md#afp_login), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_cleartxt](uams.c.md#uam_cleartxt)

### cleartxt_passwd

```c
int cleartxt_passwd(struct afp_server *server, char *username, char *passwd, char *newpasswd)
```

Defined at lines 145 to 219. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_changepassword](proto_login.c.md#afp_changepassword), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called through [`afp_uam::do_server_passwd`](uams.c.md#struct-afp_uam) by: [afp_dopasswd](uams.c.md#afp_dopasswd)

Dispatched via: [uam_cleartxt](uams.c.md#uam_cleartxt)
