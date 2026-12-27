---
type: C Source File
title: "lib/uams.c"
description: "The client's UAMs: their registry, names, logins and password changes."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams.c"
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
* [uam_registry.h](uam_registry.h.md)
* [uams.h](uams.h.md)
* [utils.h](utils.h.md)
* System headers: `assert.h`, `bsd/string.h`, `gcrypt.h`, `stdio.h`, `stdlib.h`, `string.h`

# Function tables

### uam_cleartxt

Initialized at line 67 as `struct afp_uam`. Assigns:

* `do_server_login`: [cleartxt_login](uams_clrtxt.c.md#cleartxt_login)
* `do_server_passwd`: [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd)

### uam_dhx

Initialized at line 80 as `struct afp_uam`. Assigns:

* `do_server_login`: [dhx_login](uams_dhx.c.md#dhx_login)
* `do_server_passwd`: [dhx_passwd](uams_dhx.c.md#dhx_passwd)

### uam_dhx2

Initialized at line 83 as `struct afp_uam`. Assigns:

* `do_server_login`: [dhx2_login](uams_dhx2.c.md#dhx2_login)
* `do_server_passwd`: [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd)

### uam_noauth

Initialized at line 64 as `struct afp_uam`. Assigns:

* `do_server_login`: [noauth_login](uams.c.md#noauth_login)

### uam_randnum

Initialized at line 72 as `struct afp_uam`. Assigns:

* `do_server_login`: [randnum_login](uams_randnum.c.md#randnum_login)
* `do_server_passwd`: [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### uam_randnum2

Initialized at line 76 as `struct afp_uam`. Assigns:

* `do_server_login`: [randnum2_login](uams_randnum.c.md#randnum2_login)
* `do_server_passwd`: [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### uam_srp

Initialized at line 86 as `struct afp_uam`. Assigns:

* `do_server_login`: [srp_login](uams_srp.c.md#srp_login)

# Functions

### default_uams_mask

```c
unsigned int default_uams_mask(void)
```

Defined at lines 92 to 100. Declared in [lib/afp_internal.h](afp_internal.h.md).

Called by: [afp_sl_default_uams](../daemon/stateless.c.md#afp_sl_default_uams), [afp_sl_getvolid](../daemon/stateless.c.md#afp_sl_getvolid), [afpc_transport_connect](transport.c.md#afpc_transport_connect), [afpc_transport_default_uams](transport.c.md#afpc_transport_default_uams), [do_mount](../fuse/client.c.md#do_mount), [handle_mount_afpfs](../fuse/client.c.md#handle_mount_afpfs)

### get_uam_names_list

```c
char * get_uam_names_list(char *names, size_t size)
```

Defined at lines 109 to 126. Declared in [lib/afp_internal.h](afp_internal.h.md).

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

Defined at lines 128 to 150.

Calls: [log_for_client](log.c.md#log_for_client), [uam_string_to_bitmap](uams_def.c.md#uam_string_to_bitmap)

Called by: [init_uams](uams.c.md#init_uams)

Uses file-scope variables: `uam_base`

### find_uam_by_bitmap

```c
static struct afp_uam * find_uam_by_bitmap(unsigned int i)
```

Defined at lines 152 to 162.

Called by: [afp_dologin](uams.c.md#afp_dologin), [afp_dopasswd](uams.c.md#afp_dopasswd), [uam_min_afp_version](uams.c.md#uam_min_afp_version)

Uses file-scope variables: `uam_base`

### find_uam_by_name

```c
unsigned int find_uam_by_name(const char *name)
```

Defined at lines 164 to 175. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [resolve_uam_shorthand](uams_def.c.md#resolve_uam_shorthand)

Called by: [afpc_transport_uam_mask](transport.c.md#afpc_transport_uam_mask)

Uses file-scope variables: `uam_base`

### uams_for_afp_version

```c
unsigned int uams_for_afp_version(int afp_version)
```

Defined at lines 183 to 194. Declared in [lib/afp_internal.h](afp_internal.h.md).

Return the mask of registered UAMs eligible for an AFP version.

Parameters:
* `afp_version`: AFP version number (e.g. 22 for AFP 2.2, 30 for 3.0)

Returns: bitmask of registered UAMs whose minimum AFP version is met

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection)

Uses file-scope variables: `uam_base`

### uam_min_afp_version

```c
int uam_min_afp_version(unsigned int uam)
```

Defined at lines 203 to 207. Declared in [lib/afp_internal.h](afp_internal.h.md).

Return the minimum AFP version number required by a UAM.

Parameters:
* `uam`: single UAM bit from [uam_registry.h](uam_registry.h.md)

Returns: minimum AFP version number (e.g. 30 for AFP 3.0), or 0 when unrestricted or unknown

Calls: [find_uam_by_bitmap](uams.c.md#find_uam_by_bitmap)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection)

### init_uams

```c
int init_uams(void)
```

Defined at lines 214 to 233. Declared in [lib/afp_internal.h](afp_internal.h.md).

Register the client's UAMs.

Returns: 0, or -1 when one does not register

Calls: [register_uam](uams.c.md#register_uam)

Called by: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [list_authenticated_volumes](../fuse/client.c.md#list_authenticated_volumes), [main](../cmdline/getstatus.c.md#main), [main](../daemon/daemon.c.md#main), [main](../fuse/daemon.c.md#main)

Uses file-scope variables: `uam_base`, `uam_cleartxt`, `uam_dhx`, `uam_dhx2`, `uam_noauth`, `uam_randnum`, `uam_randnum2`, `uam_srp`

### noauth_login

```c
static int noauth_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 235 to 243.

Calls: [afp_login_initial](proto_login.c.md#afp_login_initial)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_noauth](uams.c.md#uam_noauth)

### afp_dologin

```c
int afp_dologin(struct afp_server *server, unsigned int uam, char *username, char *passwd)
```

Defined at lines 245 to 266. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [find_uam_by_bitmap](uams.c.md#find_uam_by_bitmap), [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_login](afp.c.md#afp_server_login)

Calls through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam): [cleartxt_login](uams_clrtxt.c.md#cleartxt_login), [dhx2_login](uams_dhx2.c.md#dhx2_login), [dhx_login](uams_dhx.c.md#dhx_login), [noauth_login](uams.c.md#noauth_login), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [srp_login](uams_srp.c.md#srp_login)

### afp_dopasswd

```c
int afp_dopasswd(struct afp_server *server, unsigned int uam, char *username, char *oldpasswd, char *newpasswd)
```

Defined at lines 268 to 310. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afp_validate_legacy_username](utils.c.md#afp_validate_legacy_username), [afp_validate_utf8_name](utils.c.md#afp_validate_utf8_name), [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [find_uam_by_bitmap](uams.c.md#find_uam_by_bitmap), [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_passwd](afp.c.md#afp_server_passwd)

Calls through [`afp_uam::do_server_passwd`](uams.c.md#struct-afp_uam): [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd), [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd), [dhx_passwd](uams_dhx.c.md#dhx_passwd), [randnum_passwd](uams_randnum.c.md#randnum_passwd)

Mentioned in the documentation of: [afp_server_passwd](afp.c.md#afp_server_passwd)

# Types

### struct afp_uam

Defined at line 48.
* `unsigned int bitmap`
* `char name`
* `int min_version`
* `int(* do_server_login`: Assigned in [uam_cleartxt](uams.c.md#uam_cleartxt), [uam_dhx](uams.c.md#uam_dhx), [uam_dhx2](uams.c.md#uam_dhx2), [uam_noauth](uams.c.md#uam_noauth), [uam_randnum](uams.c.md#uam_randnum), [uam_randnum2](uams.c.md#uam_randnum2), [uam_srp](uams.c.md#uam_srp); called through by [afp_dologin](uams.c.md#afp_dologin).
* `int(* do_server_passwd`: Assigned in [uam_cleartxt](uams.c.md#uam_cleartxt), [uam_dhx](uams.c.md#uam_dhx), [uam_dhx2](uams.c.md#uam_dhx2), [uam_randnum](uams.c.md#uam_randnum), [uam_randnum2](uams.c.md#uam_randnum2); called through by [afp_dopasswd](uams.c.md#afp_dopasswd).
* `struct afp_uam * next`

# File-scope variables

`uam_base`
