---
type: C Source File
title: "lib/identify.c"
description: "Server type and version from the machine type, and behavior predicates."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/identify.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [dsi.h](dsi.h.md)
* System headers: `ctype.h`, `limits.h`, `stdlib.h`, `string.h`

# Functions

### is_mac_model

```c
static int is_mac_model(const char *machine_type)
```

Defined at lines 43 to 52.

Test whether machine_type starts with the model prefix of a Mac.

Parameters:
* `machine_type`: the server's machine type

Returns: 1 for a Mac model, 0 otherwise

Called by: [afp_identify_machine_type](identify.c.md#afp_identify_machine_type)

Uses file-scope variables: `mac_models`

### afp_identify_machine_type

```c
enum afpc_server_type afp_identify_machine_type(const char *machine_type)
```

Defined at lines 61 to 80. Declared in [lib/afp_internal.h](afp_internal.h.md).

Map the machine type FPGetSrvrInfo reports to a server type.

Parameters:
* `machine_type`: the machine type, or NULL

Returns: the server type, AFPC_SERVER_TYPE_UNKNOWN for NULL or a name it does not know

Calls: [is_mac_model](identify.c.md#is_mac_model)

Called by: [afp_server_identify](identify.c.md#afp_server_identify)

### server_version_parse

```c
int server_version_parse(const char *text, struct afpc_server_version *version)
```

Defined at lines 92 to 119. Declared in [lib/afp_internal.h](afp_internal.h.md).

Parse a version number such as "4.6.1" or "4.7.0dev".

Takes up to three numbers between dots and ignores any suffix. A number above UINT_MAX counts as UINT_MAX.

Parameters:
* `text`: the version text
* `version`: the version, all zero when text has none

Returns: 0, or -1 when text starts with no digit

Called by: [afp_server_identify](identify.c.md#afp_server_identify)

### server_version_at_least

```c
int server_version_at_least(const struct afpc_server_version *version, unsigned int major, unsigned int minor, unsigned int patch)
```

Defined at lines 130 to 143. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether version is major.minor.patch or a later version.

Parameters:
* `version`: the version to test
* `major`: major number of the oldest version that passes
* `minor`: minor number of that version
* `patch`: patch number of that version

Returns: 1 for that version or a later one, 0 otherwise

Called by: [afp_server_drops_long_commands](identify.c.md#afp_server_drops_long_commands), [afp_server_gives_directory_ids_to_files](identify.c.md#afp_server_gives_directory_ids_to_files), [afp_server_keeps_directory_modes](identify.c.md#afp_server_keeps_directory_modes)

### afp_server_identify

```c
void afp_server_identify(struct afp_server *s)
```

Defined at lines 154 to 205. Declared in [lib/afp_internal.h](afp_internal.h.md).

Identify a server from the machine type FPGetSrvrInfo reported.

Sets the server type and the version a Netatalk server appends to its machine type, all zero when it appends none. Also sets the reply timeout, which is longer for a Time Capsule.

Parameters:
* `s`: server with its machine_type set

Calls: [afp_identify_machine_type](identify.c.md#afp_identify_machine_type), [log_for_client](log.c.md#log_for_client), [server_version_parse](identify.c.md#server_version_parse)

Called by: [afp_server_adopt_status](afp.c.md#afp_server_adopt_status)

### afp_server_is_apple

```c
int afp_server_is_apple(const struct afp_server *s)
```

Defined at lines 213 to 218. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether the server gets the Apple compatibility flushes.

Parameters:
* `s`: identified server

Returns: 1 for a Time Capsule, an AirPort, or a Mac, 0 otherwise

Called by: [appledouble_close](resource.c.md#appledouble_close), [copy_range_on_server](midlevel.c.md#copy_range_on_server), [ll_read](lowlevel.c.md#ll_read)

### afp_server_reports_fork_length

```c
int afp_server_reports_fork_length(const struct afp_server *s)
```

Defined at lines 228 to 232. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether a data fork's open asks the server for its length.

The open asks only Netatalk on AFP 3, the one server known to report it.

Parameters:
* `s`: identified server with a negotiated AFP version

Returns: 1 when the open asks for the length, 0 otherwise

Called by: [ll_open](lowlevel.c.md#ll_open)

### afp_server_copies_files

```c
int afp_server_copies_files(const struct afp_server *s)
```

Defined at lines 240 to 243. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether the offload may copy files with the server's FPCopyFile.

Parameters:
* `s`: server whose FPGetSrvrInfo flags are read

Returns: 1 for a server whose flags announce FPCopyFile, 0 otherwise

Called by: [copy_range_on_server](midlevel.c.md#copy_range_on_server), [ll_open](lowlevel.c.md#ll_open), [open_reading_truncated](midlevel.c.md#open_reading_truncated)

Mentioned in the documentation of: [open_reading_truncated](midlevel.c.md#open_reading_truncated)

### afp_server_drops_long_commands

```c
int afp_server_drops_long_commands(const struct afp_server *s)
```

Defined at lines 253 to 257. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether a command past afpd's idle limit drops the session.

afpd before 4.5 runs the idle limit in a signal handler.

Parameters:
* `s`: identified server

Returns: 1 for Netatalk before 4.5 or of an unknown version, 0 otherwise

Calls: [server_version_at_least](identify.c.md#server_version_at_least)

Called by: [copy_range_on_server](midlevel.c.md#copy_range_on_server)

### afp_server_continues_sessions

```c
int afp_server_continues_sessions(const struct afp_server *s)
```

Defined at lines 270 to 275. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether a reconnect can continue the session it lost.

FPDisconnectOldSession moves a new connection to the session its token names, open forks and volumes kept. Netatalk on AFP 3 does so without announcing kSupportsReconnect.

Parameters:
* `s`: identified server with a negotiated AFP version

Returns: 1 for a server whose flags announce reconnects, or Netatalk on AFP 3, 0 otherwise

Called by: [afp_server_take_token](afp.c.md#afp_server_take_token)

### afp_server_gives_directory_ids_to_files

```c
int afp_server_gives_directory_ids_to_files(const struct afp_server *s)
```

Defined at lines 286 to 290. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether the server gives a directory's new ids to its files.

Netatalk 2 changes the owner and group of every file in the directory with the directory's.

Parameters:
* `s`: identified server

Returns: 1 for Netatalk before 3, 0 otherwise

Calls: [server_version_at_least](identify.c.md#server_version_at_least)

Called by: [set_owner](midlevel.c.md#set_owner)

### afp_server_keeps_unset_ids

```c
int afp_server_keeps_unset_ids(const struct afp_server *s)
```

Defined at lines 298 to 301. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether the server keeps an owner or a group of -1 as it is.

Parameters:
* `s`: identified server

Returns: 1 for Netatalk, 0 otherwise

Called by: [ml_setattr](midlevel.c.md#ml_setattr), [set_created_mode](midlevel.c.md#set_created_mode), [set_owner](midlevel.c.md#set_owner)

### afp_server_keeps_directory_modes

```c
int afp_server_keeps_directory_modes(const struct afp_server *s)
```

Defined at lines 312 to 316. Declared in [lib/afp_internal.h](afp_internal.h.md).

Test whether the server may keep a directory's mode, answering success.

Netatalk 2 drops chmod(2)'s EPERM for a directory, and from 2.3 sets no directory's own mode.

Parameters:
* `s`: identified server

Returns: 1 for Netatalk before 3, 0 otherwise

Calls: [server_version_at_least](identify.c.md#server_version_at_least)

Called by: [ml_setattr](midlevel.c.md#ml_setattr)

# File-scope variables

`mac_models`
