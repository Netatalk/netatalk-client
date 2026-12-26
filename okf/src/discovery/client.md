---
type: Subsystem
title: "discovery/client"
description: "2 files, 26 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/discovery/client"
tags: ["discovery/client"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

# Files

* [discovery/client/discover.c](client/discover.c.md): afpc's discover command, and the resolving of a service name
* [discovery/client/discover.h](client/discover.h.md): afpc's discover command, and the resolving of a service name

# Includes headers from

* [discovery](../discovery.md): 1 includes

# Headers included by

* [control](../control.md): 1 includes
* [fuse](../fuse.md): 1 includes

# Calls into

* [discovery](../discovery.md): 16 calls

# Called from

* [control](../control.md): 1 calls
* [fuse](../fuse.md): 1 calls

# Most called functions

* [is_afp_service](client/discover.c.md#is_afp_service): 8 callers
* [is_device_info_service](client/discover.c.md#is_device_info_service): 4 callers
* [service_has_type](client/discover.c.md#service_has_type): 3 callers
* [corresponding_service_records](client/discover.c.md#corresponding_service_records): 2 callers
* [print_hex](client/discover.c.md#print_hex): 2 callers
* [same_logical_service](client/discover.c.md#same_logical_service): 2 callers
* [same_service_identity](client/discover.c.md#same_service_identity): 2 callers
* [afp_service_count](client/discover.c.md#afp_service_count): 1 callers
* [afpc_discover_command](client/discover.c.md#afpc_discover_command): 1 callers
* [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service): 1 callers
