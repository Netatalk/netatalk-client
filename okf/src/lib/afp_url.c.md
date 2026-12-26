---
type: C Source File
title: "lib/afp_url.c"
description: "AFP URLs: their parsing and their defaults."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/afp_url.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [client.h](client.h.md)
* [uam_registry.h](uam_registry.h.md)
* System headers: `bsd/string.h`, `errno.h`, `stdio.h`, `stdlib.h`, `string.h`

# Functions

### afp_default_url

```c
void afp_default_url(struct afpc_url *url)
```

Defined at lines 34 to 39. Declared in [lib/afp_internal.h](afp_internal.h.md).

Called by: [afp_sl_url_init](../daemon/stateless.c.md#afp_sl_url_init), [afpc_transport_connect](transport.c.md#afpc_transport_connect), [handle_mount_afpfs](../fuse/client.c.md#handle_mount_afpfs), [main](../cmdline/getstatus.c.md#main)

### check_servername

```c
static int check_servername(char *servername)
```

Defined at lines 41 to 48.

Called by: [parse_url](afp_url.c.md#parse_url)

### check_port

```c
static int check_port(char *port)
```

Defined at lines 50 to 66.

Called by: [parse_url](afp_url.c.md#parse_url)

### check_uamname

```c
static int check_uamname(char *uam)
```

Defined at lines 68 to 71.

Calls: [uam_string_to_bitmap](uams_def.c.md#uam_string_to_bitmap)

Called by: [parse_url](afp_url.c.md#parse_url)

### escape_string

```c
static void escape_string(char *string, char c)
```

Defined at lines 73 to 98.

Called by: [escape_url](afp_url.c.md#escape_url)

### escape_url

```c
static void escape_url(struct afpc_url *url)
```

Defined at lines 100 to 104.

Calls: [escape_string](afp_url.c.md#escape_string)

Called by: [parse_url](afp_url.c.md#parse_url)

### escape_strrchr

```c
static char * escape_strrchr(char *haystack, int c, const char *toescape)
```

Defined at lines 107 to 129.

Called by: [parse_url](afp_url.c.md#parse_url)

### escape_strchr

```c
static char * escape_strchr(char *haystack, int c, const char *toescape)
```

Defined at lines 131 to 156.

Called by: [parse_url](afp_url.c.md#parse_url)

### parse_url

```c
static int parse_url(struct afpc_url *url, const char *toparse, int log_messages)
```

Defined at lines 168 to 402.

Calls: [afpc_path_clear](path.c.md#afpc_path_clear), [afpc_path_join](path.c.md#afpc_path_join), [check_port](afp_url.c.md#check_port), [check_servername](afp_url.c.md#check_servername), [check_uamname](afp_url.c.md#check_uamname), [escape_strchr](afp_url.c.md#escape_strchr), [escape_strrchr](afp_url.c.md#escape_strrchr), [escape_url](afp_url.c.md#escape_url)

Called by: [afp_parse_url](afp_url.c.md#afp_parse_url), [afp_parse_url_quiet](afp_url.c.md#afp_parse_url_quiet)

### afp_parse_url

```c
int afp_parse_url(struct afpc_url *url, const char *text)
```

Defined at lines 404 to 407. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [parse_url](afp_url.c.md#parse_url)

Called by: [handle_mount_afpfs](../fuse/client.c.md#handle_mount_afpfs), [main](../cmdline/getstatus.c.md#main)

### afp_parse_url_quiet

```c
int afp_parse_url_quiet(struct afpc_url *url, const char *text)
```

Defined at lines 409 to 412. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [parse_url](afp_url.c.md#parse_url)

Called by: [afp_sl_url_parse](../daemon/stateless.c.md#afp_sl_url_parse)

# Macros

* Undocumented: `URL_LOG`
