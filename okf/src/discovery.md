---
type: Subsystem
title: "discovery"
description: "7 files, 51 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/discovery"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

# Files

* [discovery/backend.h](discovery/backend.h.md): The discovery backend: its operations and the events it emits.
* [discovery/backend_avahi.c](discovery/backend_avahi.c.md): The Avahi backend of discovery.
* [discovery/backend_dnssd.c](discovery/backend_dnssd.c.md): The DNS-SD backend of discovery.
* [discovery/backend_stub.c](discovery/backend_stub.c.md): The discovery backend of a build without Zeroconf.
* [discovery/discovery.c](discovery/discovery.c.md): Discovery of AFP services: a session's events, snapshot and resolve.
* [discovery/discovery.h](discovery/discovery.h.md): Discovery of AFP services: the options, events and calls.
* [discovery/service_types.h](discovery/service_types.h.md): The DNS-SD service types of an AFP server's advertisements.

# Headers included by

* [cmdline](cmdline.md): 1 includes
* [discovery/client](discovery/client.md): 1 includes

# Called from

* [discovery/client](discovery/client.md): 16 calls
* [cmdline](cmdline.md): 6 calls

# Most called functions

* [afpc_discovery_free_endpoints](discovery/discovery.c.md#afpc_discovery_free_endpoints): 5 callers
* [afpc_discovery_endpoint_host](discovery/discovery.c.md#afpc_discovery_endpoint_host): 4 callers
* [copy_string](discovery/backend_dnssd.c.md#copy_string): 4 callers
* [afpc_discovery_backend_emit](discovery/discovery.c.md#afpc_discovery_backend_emit): 3 callers
* [afpc_discovery_close](discovery/discovery.c.md#afpc_discovery_close): 3 callers
* [afpc_discovery_open](discovery/discovery.c.md#afpc_discovery_open): 3 callers
* [afpc_discovery_resolve](discovery/discovery.c.md#afpc_discovery_resolve): 3 callers
* [copy_network_text](discovery/discovery.c.md#copy_network_text): 3 callers
* [afpc_discovery_free_services](discovery/discovery.c.md#afpc_discovery_free_services): 2 callers
* [afpc_discovery_next](discovery/discovery.c.md#afpc_discovery_next): 2 callers
