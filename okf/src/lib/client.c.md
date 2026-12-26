---
type: C Source File
title: "lib/client.c"
description: "A front end's callbacks: their registration and the defaults."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/client.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [client.h](client.h.md)

# Function tables

### null_afpclient

Initialized at line 24 as `struct libafpclient`. Assigns:

* `log_for_client`: [stdout_log_for_client](log.c.md#stdout_log_for_client)

# Functions

### libafpclient_register

```c
void libafpclient_register(struct libafpclient *tmpclient)
```

Defined at lines 35 to 42. Declared in [lib/client.h](client.h.md).

Called by: [afpc_fs_run](../fuse/client.c.md#afpc_fs_run), [daemon_register_afpclient](../daemon/daemon.c.md#daemon_register_afpclient), [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [fuse_register_afpclient](../fuse/commands.c.md#fuse_register_afpclient), [main](../cmdline/getstatus.c.md#main)

Uses file-scope variables: `null_afpclient`

# File-scope variables

`libafpclient`
