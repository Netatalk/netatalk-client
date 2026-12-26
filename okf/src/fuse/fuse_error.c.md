---
type: C Source File
title: "fuse/fuse_error.c"
description: "libfuse's error output for a mount's client, and mount error text"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/fuse_error.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [fuse_error.h](fuse_error.h.md)
* [lib/client.h](../lib/client.h.md)
* System headers: `errno.h`, `fcntl.h`, `pthread.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/stat.h`, `sys/types.h`, `unistd.h`

# Functions

### report_fuse_errors

```c
void report_fuse_errors(void *log_context, int started)
```

Defined at lines 54 to 82.

End the capture of standard error and log what it caught.

Output of a mount that has started, such as libfuse's debug output under -d, is logged at debug level; a failed or unfinished start's is an error.

Parameters:
* `log_context`: the client the message goes to, or NULL
* `started`: 1 when the mount has started, 0 otherwise

Calls: [log_for_client](../lib/log.c.md#log_for_client)

Called by: [process_mount](commands.c.md#process_mount)

Uses file-scope variables: `captured_fd`, `captured_stderr_fd`, `pos`

Mentioned in the documentation of: [fuse_capture_stderr_start](fuse_error.c.md#fuse_capture_stderr_start)

### fuse_capture_stderr_start

```c
void fuse_capture_stderr_start(void)
```

Defined at lines 87 to 111.

Send standard error to a capture until [report_fuse_errors()](fuse_error.c.md#report_fuse_errors).

Called by: [afp_fuse_main](fuse_fs.c.md#afp_fuse_main)

Uses file-scope variables: `captured_fd`, `captured_stderr_fd`, `pos`

### fuse_result_to_string

```c
const char * fuse_result_to_string(int fuse_result)
```

Defined at lines 119 to 149.

Describe a result of fuse_main().

Parameters:
* `fuse_result`: the result

Returns: its description

Called by: [process_mount](commands.c.md#process_mount)

### mount_errno_to_string

```c
const char * mount_errno_to_string(int err)
```

Defined at lines 157 to 199.

Describe the errno of a failed mount, with a hint where one helps.

Parameters:
* `err`: the errno

Returns: its description

Called by: [process_mount](commands.c.md#process_mount)

# Macros

* Undocumented: `FUSE_ERROR_PREFIX`, `FUSE_OUTPUT_PREFIX`

# File-scope variables

`captured_fd`, `captured_stderr_fd`, `pos`
