---
type: C Source File
title: "lib/uams_randnum.c"
description: "The Randnum Exchange and 2-Way Randnum Exchange UAMs."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams_randnum.c"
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

### randnum_passwd

```c
int randnum_passwd(struct afp_server *server, char *username, char *passwd, char *newpasswd)
```

Defined at lines 94 to 202. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_changepassword](proto_login.c.md#afp_changepassword), [copy_to_pascal](utils.c.md#copy_to_pascal)

Called through [`afp_uam::do_server_passwd`](uams.c.md#struct-afp_uam) by: [afp_dopasswd](uams.c.md#afp_dopasswd)

Dispatched via: [uam_randnum](uams.c.md#uam_randnum), [uam_randnum2](uams.c.md#uam_randnum2)

### randnum_login

```c
int randnum_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 220 to 350. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_login](proto_login.c.md#afp_login), [afp_logincont](proto_login.c.md#afp_logincont), [copy_to_pascal](utils.c.md#copy_to_pascal), [log_for_client](log.c.md#log_for_client)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_randnum](uams.c.md#uam_randnum)

### randnum2_login

```c
int randnum2_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 384 to 591. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_login](proto_login.c.md#afp_login), [afp_logincont](proto_login.c.md#afp_logincont), [copy_to_pascal](utils.c.md#copy_to_pascal), [log_for_client](log.c.md#log_for_client)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_randnum2](uams.c.md#uam_randnum2)
