---
type: C Header File
title: "include/netatalk-client/transport.h"
description: "The public transport: one AFP session, its connection and commands."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/include/netatalk-client/transport.h"
tags: ["include/netatalk-client"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [include/netatalk-client](../netatalk-client.md) subsystem. Built from the commit recorded in [build](../../../build.md).

# Includes

* System headers: `stddef.h`, `stdint.h`

# Included by

* [lib/transport.c](../../lib/transport.c.md)

# Types

### struct afpc_transport_options

Defined at line 39.
* `const char * host`
* `int port`
* `int requested_version`
* `const char * username`
* `const char * password`
* `unsigned int uam_mask`

# Typedefs and enums

* `typedef void(* afpc_transport_log_callback`
* `enum afpc_dsi_command`: `AFPC_DSI_COMMAND`, `AFPC_DSI_WRITE`
* `enum afpc_uam`: `AFPC_UAM_NO_USER_AUTH`, `AFPC_UAM_CLEARTEXT`, `AFPC_UAM_RANDNUM`, `AFPC_UAM_TWO_WAY_RANDNUM`, `AFPC_UAM_DHCAST128`, `AFPC_UAM_KERBEROS`, `AFPC_UAM_DHX2`, `AFPC_UAM_RECONNECT`, `AFPC_UAM_SRP`
