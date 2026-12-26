---
type: Subsystem
title: "control"
description: "4 files, 8 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/control"
tags: ["control"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

# Files

* [control/afpc.c](control/afpc.c.md): afpc's entry point: dispatch by program name, namespace and command
* [control/controller_fs.h](control/controller_fs.h.md): The fs namespace of afpc and the mount_afpfs form.
* [control/controller_sl.c](control/controller_sl.c.md): The sl namespace of afpc: afpsld's status and exit commands.
* [control/controller_sl.h](control/controller_sl.h.md): The sl namespace of afpc.

# Includes headers from

* [include/netatalk-client](include/netatalk-client.md): 2 includes
* [discovery/client](discovery/client.md): 1 includes

# Headers included by

* [fuse](fuse.md): 1 includes

# Calls into

* [daemon](daemon.md): 3 calls
* [fuse](fuse.md): 2 calls
* [discovery/client](discovery/client.md): 1 calls

# Most called functions

* [afpc_sl_command](control/controller_sl.c.md#afpc_sl_command): 1 callers
* [missing_namespace](control/afpc.c.md#missing_namespace): 1 callers
* [program_basename](control/afpc.c.md#program_basename): 1 callers
* [sl_log_callback](control/controller_sl.c.md#sl_log_callback): 1 callers
* [sl_log_rank](control/controller_sl.c.md#sl_log_rank): 1 callers
* [sl_usage](control/controller_sl.c.md#sl_usage): 1 callers
* [usage](control/afpc.c.md#usage): 1 callers
