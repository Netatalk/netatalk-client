---
type: C Source File
title: "discovery/backend_stub.c"
description: "The discovery backend of a build without Zeroconf."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/backend_stub.c"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [backend.h](backend.h.md)
* System headers: `errno.h`

# Function tables

### afpc_discovery_backend

Initialized at line 61 as `struct afpc_discovery_backend_ops`. Assigns:

* `iterate`: [stub_iterate](backend_stub.c.md#stub_iterate)
* `resolve`: [stub_resolve](backend_stub.c.md#stub_resolve)
* `start`: [stub_start](backend_stub.c.md#stub_start)
* `stop`: [stub_stop](backend_stub.c.md#stub_stop)

# Functions

### stub_start

```c
static int stub_start(void **context, struct afpc_discovery *discovery, const struct afpc_discovery_options *options)
```

Defined at lines 24 to 31.

Dispatched via: [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend)

### stub_iterate

```c
static int stub_iterate(void *context, struct afpc_discovery *discovery, int timeout_ms)
```

Defined at lines 33 to 40.

Dispatched via: [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend)

### stub_resolve

```c
static int stub_resolve(void *context, struct afpc_discovery *discovery, const struct afpc_discovery_service *service, struct afpc_discovery_endpoint **endpoints, size_t *endpoint_count, int timeout_ms)
```

Defined at lines 42 to 54.

Dispatched via: [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend)

### stub_stop

```c
static void stub_stop(void *context)
```

Defined at lines 56 to 59.

Dispatched via: [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend)
