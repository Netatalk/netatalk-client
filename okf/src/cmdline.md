---
type: Subsystem
title: "cmdline"
description: "6 files, 145 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/cmdline"
tags: ["cmdline"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

# Files

* [cmdline/cmdline_afp.c](cmdline/cmdline_afp.c.md): afpcmd's commands, run on a server and its volumes through libafpsl
* [cmdline/cmdline_afp.h](cmdline/cmdline_afp.h.md): afpcmd's commands, and the settings its options give them
* [cmdline/cmdline_main.c](cmdline/cmdline_main.c.md): afpcmd's entry point, its options and its interactive command loop
* [cmdline/discover.c](cmdline/discover.c.md): afpcmd's choice of a discovered server, returned as an AFP URL
* [cmdline/discover.h](cmdline/discover.h.md): afpcmd's choice of a discovered server
* [cmdline/getstatus.c](cmdline/getstatus.c.md): afpgetstatus, which prints the status an AFP server reports

# Includes headers from

* [lib](lib.md): 7 includes
* [include/netatalk-client](include/netatalk-client.md): 2 includes
* [discovery](discovery.md): 1 includes

# Calls into

* [daemon](daemon.md): 93 calls
* [lib](lib.md): 25 calls
* [discovery](discovery.md): 6 calls

# Most called functions

* [get_server_path_alloc](cmdline/cmdline_afp.c.md#get_server_path_alloc): 19 callers
* [escape_paths_alloc](cmdline/cmdline_afp.c.md#escape_paths_alloc): 13 callers
* [display_text](cmdline/cmdline_afp.c.md#display_text): 9 callers
* [join_remote_path](cmdline/cmdline_afp.c.md#join_remote_path): 8 callers
* [cmdline_secure_clear](cmdline/cmdline_afp.c.md#cmdline_secure_clear): 7 callers
* [free_command_words](cmdline/cmdline_afp.c.md#free_command_words): 7 callers
* [current_directory](cmdline/cmdline_afp.c.md#current_directory): 6 callers
* [duplicate_remote_path](cmdline/cmdline_afp.c.md#duplicate_remote_path): 6 callers
* [parse_command_words_alloc](cmdline/cmdline_afp.c.md#parse_command_words_alloc): 6 callers
* [set_current_directory](cmdline/cmdline_afp.c.md#set_current_directory): 6 callers
