---
type: C Header File
title: "daemon/daemon_client.h"
description: "afpsld's record of a client connection, and the pool's calls"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/daemon_client.h"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [stateless_ipc.h](stateless_ipc.h.md)
* System headers: `pthread.h`

# Included by

* [daemon/commands.c](commands.c.md)
* [daemon/commands.h](commands.h.md)
* [daemon/daemon_client.c](daemon_client.c.md)

# Types

### struct daemon_client

Defined at line 22.
* `char incoming_header`
* `size_t incoming_header_size`
* `char * complete_packet`
* `int completed_packet_size`
* `int ipc_ready`
* `int deny_write`: deny-write mode of its opens, from hello or attach
* `int heartbeat`: its hello asked for frames while a command runs
* `int working`: a command of its runs unanswered, under the pool's lock
* `pthread_mutex_t command_string_mutex`
* `char outgoing_string`
* `size_t outgoing_string_len`
* `int fd`
* `int lock`
* `char * shmem`
* `int toremove`
* `int pending`
* `pthread_t processing_thread`
* `pthread_mutex_t processing_mutex`
* `int used`

# Macros

* Undocumented: `AFPSL_IPC_MAX_REQUEST`, `DAEMON_NUM_CLIENTS`
