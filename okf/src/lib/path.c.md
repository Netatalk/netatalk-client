---
type: C Source File
title: "lib/path.c"
description: "Path storage of the public interface: set, copy, join and validation."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/path.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [netatalk-client/path.h](../include/netatalk-client/path.h.md)
* System headers: `errno.h`, `stdlib.h`, `string.h`

# Functions

### afpc_path_validate

```c
int afpc_path_validate(const char *data, size_t max_len, size_t *len)
```

Defined at lines 26 to 49.

Called by: [afpc_path_join](path.c.md#afpc_path_join), [afpc_path_set](path.c.md#afpc_path_set), [convert_path_to_afp_alloc](midlevel.c.md#convert_path_to_afp_alloc), [wire_path_length](../daemon/stateless.c.md#wire_path_length)

### afpc_path_clear

```c
void afpc_path_clear(struct afpc_path *path)
```

Defined at lines 51 to 60.

Called by: [afp_sl_url_clear](../daemon/stateless.c.md#afp_sl_url_clear), [afpc_path_join](path.c.md#afpc_path_join), [afpc_path_set](path.c.md#afpc_path_set), [clear_outgoing_mount_url_path](../fuse/client.c.md#clear_outgoing_mount_url_path), [cmdline_afp_exit](../cmdline/cmdline_afp.c.md#cmdline_afp_exit), [parse_url](afp_url.c.md#parse_url)

### afpc_path_set

```c
int afpc_path_set(struct afpc_path *path, const char *data, size_t max_len)
```

Defined at lines 62 to 94.

Calls: [afpc_path_clear](path.c.md#afpc_path_clear), [afpc_path_validate](path.c.md#afpc_path_validate)

Called by: [afp_sl_url_set_path](../daemon/stateless.c.md#afp_sl_url_set_path), [afpc_path_copy](path.c.md#afpc_path_copy), [duplicate_remote_path](../cmdline/cmdline_afp.c.md#duplicate_remote_path), [set_current_directory](../cmdline/cmdline_afp.c.md#set_current_directory)

### afpc_path_copy

```c
int afpc_path_copy(struct afpc_path *dest, const struct afpc_path *src, size_t max_len)
```

Defined at lines 96 to 104.

Calls: [afpc_path_set](path.c.md#afpc_path_set)

Called by: [afp_sl_url_copy](../daemon/stateless.c.md#afp_sl_url_copy)

### afpc_path_join

```c
int afpc_path_join(struct afpc_path *dest, const char *parent, const char *name, size_t max_len)
```

Defined at lines 106 to 173.

Calls: [afpc_path_clear](path.c.md#afpc_path_clear), [afpc_path_validate](path.c.md#afpc_path_validate)

Called by: [join_local_path](../cmdline/cmdline_afp.c.md#join_local_path), [join_remote_path](../cmdline/cmdline_afp.c.md#join_remote_path), [parse_url](afp_url.c.md#parse_url)
