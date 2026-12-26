---
type: C Header File
title: "discovery/backend.h"
description: "The discovery backend: its operations and the events it emits."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/backend.h"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [discovery.h](discovery.h.md)

# Included by

* [discovery/backend_avahi.c](backend_avahi.c.md)
* [discovery/backend_dnssd.c](backend_dnssd.c.md)
* [discovery/backend_stub.c](backend_stub.c.md)
* [discovery/discovery.c](discovery.c.md)

# Types

### struct afpc_discovery_backend_event

Defined at line 22.
* `enum afpc_discovery_event_type type`
* `struct afpc_discovery_service service`
* `unsigned int source`
* `int error`
* `const char * message`

### struct afpc_discovery_backend_ops

Defined at line 30.
* `const char * name`
* `int(* start`: Assigned in [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend).
* `int(* iterate`: Assigned in [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend).
* `int(* resolve`: Assigned in [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend).
* `void(* stop`: Assigned in [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend), [afpc_discovery_backend](backend_stub.c.md#afpc_discovery_backend).

# Typedefs and enums

* `enum afpc_discovery_source`: `AFPC_DISCOVERY_SOURCE_UNSPEC`, `AFPC_DISCOVERY_SOURCE_IPV4`, `AFPC_DISCOVERY_SOURCE_IPV6`
