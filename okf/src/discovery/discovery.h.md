---
type: C Header File
title: "discovery/discovery.h"
description: "Discovery of AFP services: the options, events and calls."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/discovery.h"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [service_types.h](service_types.h.md)
* System headers: `stddef.h`, `stdint.h`, `sys/socket.h`

# Included by

* [cmdline/discover.c](../cmdline/discover.c.md)
* [discovery/backend.h](backend.h.md)
* [discovery/client/discover.c](client/discover.c.md)

# Types

### struct afpc_discovery_endpoint

Defined at line 45.
* `char target`
* `uint16_t port`
* `struct sockaddr_storage address`
* `socklen_t address_len`
* `unsigned int interface_index`
* `unsigned char * txt`
* `size_t txt_len`

### struct afpc_discovery_event

Defined at line 62.
* `enum afpc_discovery_event_type type`
* `struct afpc_discovery_service service`
* `int error`
* `char message`

### struct afpc_discovery_options

Defined at line 31.
* `const char * service_type`
* `const char * domain`
* `unsigned int interface_index`

### struct afpc_discovery_service

Defined at line 38.
* `char instance`
* `char type`
* `char domain`
* `unsigned int interface_index`

# Typedefs and enums

* `enum afpc_discovery_event_type`: `AFPC_DISCOVERY_EVENT_ADD`, `AFPC_DISCOVERY_EVENT_UPDATE`, `AFPC_DISCOVERY_EVENT_REMOVE`, `AFPC_DISCOVERY_EVENT_ERROR`

# Macros

* Undocumented: `AFPC_DISCOVERY_DOMAIN_LEN`, `AFPC_DISCOVERY_ERROR_LEN`, `AFPC_DISCOVERY_INSTANCE_LEN`, `AFPC_DISCOVERY_TARGET_LEN`, `AFPC_DISCOVERY_TYPE_LEN`
