---
type: C Source File
title: "lib/uams.c"
description: "The client's UAMs: their registry, names, logins and password changes."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams.c"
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
* System headers: `assert.h`, `bsd/string.h`, `gcrypt.h`, `stdio.h`, `stdlib.h`, `string.h`

# Function tables

### uam_cleartxt

Initialized at line 64 as `struct afp_uam`. Assigns:

* `do_server_login`: [cleartxt_login](uams_clrtxt.c.md#cleartxt_login)
* `do_server_passwd`: [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd)

### uam_dhx

Initialized at line 73 as `struct afp_uam`. Assigns:

* `do_server_login`: [dhx_login](uams_dhx.c.md#dhx_login)
* `do_server_passwd`: [dhx_passwd](uams_dhx.c.md#dhx_passwd)

### uam_dhx2

Initialized at line 75 as `struct afp_uam`. Assigns:

* `do_server_login`: [dhx2_login](uams_dhx2.c.md#dhx2_login)
* `do_server_passwd`: [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd)

### uam_noauth

Initialized at line 62 as `struct afp_uam`. Assigns:

* `do_server_login`: [noauth_login](uams.c.md#noauth_login)

### uam_randnum

Initialized at line 69 as `struct afp_uam`. Assigns:

* `do_server_login`: [randnum_login](uams_randnum.c.md#randnum_login)
* `do_server_passwd`: [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### uam_randnum2

Initialized at line 71 as `struct afp_uam`. Assigns:

* `do_server_login`: [randnum2_login](uams_randnum.c.md#randnum2_login)
* `do_server_passwd`: [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### uam_srp

Initialized at line 77 as `struct afp_uam`. Assigns:

* `do_server_login`: [srp_login](uams_srp.c.md#srp_login)

# Functions

### default_uams_mask

```c
unsigned int default_uams_mask(void)
```

Defined at lines 82 to 90. Declared in [lib/afp_internal.h](afp_internal.h.md).

Called by: [afp_sl_default_uams](../daemon/stateless.c.md#afp_sl_default_uams), [afp_sl_getvolid](../daemon/stateless.c.md#afp_sl_getvolid), [afpc_transport_connect](transport.c.md#afpc_transport_connect), [afpc_transport_default_uams](transport.c.md#afpc_transport_default_uams), [do_mount](../fuse/client.c.md#do_mount), [handle_mount_afpfs](../fuse/client.c.md#handle_mount_afpfs)

### get_uam_names_list

```c
char * get_uam_names_list(char *names, size_t size)
```

Defined at lines 99 to 116. Declared in [lib/afp_internal.h](afp_internal.h.md).

Write the names of the registered UAMs, separated by commas.

Parameters:
* `names`: receives the names, cut to fit
* `size`: bytes of names, above 0

Returns: names

Called by: [afp_status_header](status.c.md#afp_status_header)

Uses file-scope variables: `uam_base`

### register_uam

```c
static int register_uam(struct afp_uam *uam)
```

Defined at lines 118 to 140.

Calls: [log_for_client](log.c.md#log_for_client), [uam_string_to_bitmap](uams_def.c.md#uam_string_to_bitmap)

Called by: [init_uams](uams.c.md#init_uams)

Uses file-scope variables: `uam_base`

### find_uam_by_bitmap

```c
static struct afp_uam * find_uam_by_bitmap(unsigned int i)
```

Defined at lines 142 to 152.

Called by: [afp_dologin](uams.c.md#afp_dologin), [afp_dopasswd](uams.c.md#afp_dopasswd)

Uses file-scope variables: `uam_base`

### find_uam_by_name

```c
unsigned int find_uam_by_name(const char *name)
```

Defined at lines 154 to 165. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [resolve_uam_shorthand](uams_def.c.md#resolve_uam_shorthand)

Called by: [afpc_transport_uam_mask](transport.c.md#afpc_transport_uam_mask)

Uses file-scope variables: `uam_base`

### init_uams

```c
int init_uams(void)
```

Defined at lines 172 to 191. Declared in [lib/afp_internal.h](afp_internal.h.md).

Register the client's UAMs.

Returns: 0, or -1 when one does not register

Calls: [register_uam](uams.c.md#register_uam)

Called by: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [list_authenticated_volumes](../fuse/client.c.md#list_authenticated_volumes), [main](../cmdline/getstatus.c.md#main), [main](../daemon/daemon.c.md#main), [main](../fuse/daemon.c.md#main)

Uses file-scope variables: `uam_base`, `uam_cleartxt`, `uam_dhx`, `uam_dhx2`, `uam_noauth`, `uam_randnum`, `uam_randnum2`, `uam_srp`

### noauth_login

```c
static int noauth_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 193 to 200.

Calls: [afp_login](proto_login.c.md#afp_login)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_noauth](uams.c.md#uam_noauth)

### afp_dologin

```c
int afp_dologin(struct afp_server *server, unsigned int uam, char *username, char *passwd)
```

Defined at lines 202 to 214. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [find_uam_by_bitmap](uams.c.md#find_uam_by_bitmap), [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_login](afp.c.md#afp_server_login)

Calls through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam): [cleartxt_login](uams_clrtxt.c.md#cleartxt_login), [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [noauth_login](uams.c.md#noauth_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [srp_login](uams_srp.c.md#srp_login)

### afp_dopasswd

```c
int afp_dopasswd(struct afp_server *server, unsigned int uam, char *username, char *oldpasswd, char *newpasswd)
```

Defined at lines 216 to 236. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [find_uam_by_bitmap](uams.c.md#find_uam_by_bitmap), [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_passwd](afp.c.md#afp_server_passwd)

Calls through [`afp_uam::do_server_passwd`](uams.c.md#struct-afp_uam): [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd), [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd), [dhx_passwd](uams_dhx.c.md#dhx_passwd), [randnum_passwd](uams_randnum.c.md#randnum_passwd)

Mentioned in the documentation of: [afp_server_passwd](afp.c.md#afp_server_passwd)

# Types

### struct afp_uam

Defined at line 47.
* `unsigned int bitmap`
* `char name`
* `int(* do_server_login`: Assigned in [uam_cleartxt](uams.c.md#uam_cleartxt), [uam_dhx](uams.c.md#uam_dhx), [uam_dhx2](uams.c.md#uam_dhx2), [uam_noauth](uams.c.md#uam_noauth), [uam_randnum](uams.c.md#uam_randnum), [uam_randnum2](uams.c.md#uam_randnum2), [uam_srp](uams.c.md#uam_srp); called through by [afp_dologin](uams.c.md#afp_dologin).
* `int(* do_server_passwd`: Assigned in [uam_cleartxt](uams.c.md#uam_cleartxt), [uam_dhx](uams.c.md#uam_dhx), [uam_dhx2](uams.c.md#uam_dhx2), [uam_randnum](uams.c.md#uam_randnum), [uam_randnum2](uams.c.md#uam_randnum2); called through by [afp_dopasswd](uams.c.md#afp_dopasswd).
* `struct afp_uam * next`

# File-scope variables

`uam_base`
