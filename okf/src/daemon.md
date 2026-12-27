---
type: Subsystem
title: "daemon"
description: "11 files, 231 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/daemon"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

# Files

* [daemon/commands.c](daemon/commands.c.md): The command handlers of afpsld, the stateless daemon.
* [daemon/commands.h](daemon/commands.h.md): afpsld's command entry and its attach of a volume
* [daemon/daemon.c](daemon/daemon.c.md): afpsld's entry point: its options, its fork, its listener and its log
* [daemon/daemon.h](daemon/daemon.h.md): The event loop's and afpsld's calls that the command handlers make.
* [daemon/daemon_client.c](daemon/daemon_client.c.md): afpsld's client connections: pool, hand-over, answers and heartbeats
* [daemon/daemon_client.h](daemon/daemon_client.h.md): afpsld's record of a client connection, and the pool's calls
* [daemon/metadata.c](daemon/metadata.c.md): libafpsl's metadata transfers and the local metadata stores
* [daemon/metadata.h](daemon/metadata.h.md): The local metadata stores of libafpsl.
* [daemon/stateless.c](daemon/stateless.c.md): libafpsl's calls to afpsld, and its URL, UAM and log helpers
* [daemon/stateless_internal.h](daemon/stateless_internal.h.md): libafpsl's reading of an answer from afpsld
* [daemon/stateless_ipc.h](daemon/stateless_ipc.h.md): afpsld's IPC protocol: its commands, results, requests and answers

# Includes headers from

* [lib](lib.md): 32 includes
* [include/netatalk-client](include/netatalk-client.md): 4 includes
* [common](common.md): 1 includes

# Calls into

* [lib](lib.md): 214 calls
* [common](common.md): 2 calls

# Called from

* [cmdline](cmdline.md): 93 calls
* [control](control.md): 3 calls

# Most called functions

* [finish_response](daemon/commands.c.md#finish_response): 30 callers
* [send_command](daemon/daemon_client.c.md#send_command): 30 callers
* [server_result_to_errno](daemon/stateless.c.md#server_result_to_errno): 29 callers
* [send_to_daemon](daemon/stateless.c.md#send_to_daemon): 20 callers
* [volume_server_is_connected](daemon/commands.c.md#volume_server_is_connected): 17 callers
* [afp_sl_stat](daemon/stateless.c.md#afp_sl_stat): 15 callers
* [wire_path_length](daemon/stateless.c.md#wire_path_length): 15 callers
* [afp_sl_getvolid](daemon/stateless.c.md#afp_sl_getvolid): 13 callers
* [ensure_daemon_connection](daemon/stateless.c.md#ensure_daemon_connection): 13 callers
* [send_command](daemon/stateless.c.md#send_command): 13 callers

# Functions without a static caller

No call, table or documentation edge reaches these functions in the scanned sources. Library entry points, functions called only from outside the scanned directories or from functions this build leaves out, callbacks set in a variable's initializer rather than in a table, and functions whose callers Doxygen missed appear here too.

[afp_sl_url_copy](daemon/stateless.c.md#afp_sl_url_copy), [afp_sl_url_set_path](daemon/stateless.c.md#afp_sl_url_set_path), [default_log_callback](daemon/stateless.c.md#default_log_callback), [get_debug_mode](daemon/daemon.c.md#get_debug_mode)
