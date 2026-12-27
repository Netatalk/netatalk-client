---
type: C Source File
title: "lib/uams_srp.c"
description: "The SRP UAM."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams_srp.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [dsi.h](dsi.h.md)
* [uam_registry.h](uam_registry.h.md)
* [uams.h](uams.h.md)
* [utils.h](utils.h.md)
* System headers: `gcrypt.h`, `stdlib.h`, `string.h`

# Functions

### read_uint16_be

```c
static uint16_t read_uint16_be(unsigned char **p)
```

Defined at lines 52 to 57.

Called by: [srp_login](uams_srp.c.md#srp_login)

### strip_leading_zeros

```c
static const unsigned char * strip_leading_zeros(const unsigned char *buf, size_t len, size_t *out_len)
```

Defined at lines 64 to 74.

Called by: [srp_login](uams_srp.c.md#srp_login)

### mgf1_sha1

```c
static int mgf1_sha1(const unsigned char *seed, size_t seed_len, unsigned char *out, size_t out_len)
```

Defined at lines 80 to 115.

Called by: [srp_login](uams_srp.c.md#srp_login)

### sha1_multi

```c
static void sha1_multi(unsigned char *out,...)
```

Defined at lines 122 to 143.

Called by: [srp_login](uams_srp.c.md#srp_login)

### srp_login

```c
int srp_login(struct afp_server *server, char *username, char *passwd)
```

Defined at lines 145 to 546. Declared in [lib/uams.h](uams.h.md).

Calls: [afp_login_initial](proto_login.c.md#afp_login_initial), [afp_logincont](proto_login.c.md#afp_logincont), [log_for_client](log.c.md#log_for_client), [mgf1_sha1](uams_srp.c.md#mgf1_sha1), [read_uint16_be](uams_srp.c.md#read_uint16_be), [sha1_multi](uams_srp.c.md#sha1_multi), [strip_leading_zeros](uams_srp.c.md#strip_leading_zeros)

Called through [`afp_uam::do_server_login`](uams.c.md#struct-afp_uam) by: [afp_dologin](uams.c.md#afp_dologin)

Dispatched via: [uam_srp](uams.c.md#uam_srp)

# Macros

* Undocumented: `SRP_AUTH_FAILURE`, `SRP_CLIENT_PROOF`, `SRP_INIT_MARKER`, `SRP_MAX_NBYTES`, `SRP_SERVER_PROOF`, `SRP_SHA1_LEN`
