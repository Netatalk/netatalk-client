---
type: C Source File
title: "lib/proto_fork.c"
description: "AFP fork requests and the parsing of their replies."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_fork.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [afp_replies.h](afp_replies.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [utils.h](utils.h.md)
* System headers: `stdlib.h`, `string.h`

# Functions

### afp_setforkparms

```c
int afp_setforkparms(struct afp_volume *volume, unsigned short forkid, unsigned short bitmap, uint64_t len)
```

Defined at lines 46 to 93. Declared in [lib/afp_internal.h](afp_internal.h.md).

Set an open fork's length with FPSetForkParms.

With an extended length bit in bitmap, the request carries a 64-bit length. Otherwise it carries the low 32 bits.

Parameters:
* `volume`: volume of the fork
* `forkid`: the open fork
* `bitmap`: the fork's length bit
* `len`: the new length

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [hton64](utils.h.md#hton64)

Called by: [ll_setfork_size](lowlevel.c.md#ll_setfork_size)

### afp_fork_command

```c
static int afp_fork_command(struct afp_server *server, unsigned char command, unsigned short forkid, int wait)
```

Defined at lines 105 to 122.

Send a fork command whose only parameter is the fork.

Parameters:
* `server`: server of the fork's session
* `command`: FPCloseFork, FPFlushFork, or FPSyncFork
* `forkid`: the open fork
* `wait`: the reply's wait, as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) takes it

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_closefork](proto_fork.c.md#afp_closefork), [afp_flushfork](proto_fork.c.md#afp_flushfork), [afp_syncfork](proto_fork.c.md#afp_syncfork)

### afp_closefork

```c
int afp_closefork(struct afp_server *server, unsigned short forkid)
```

Defined at lines 132 to 135. Declared in [lib/afp_internal.h](afp_internal.h.md).

Close an open fork with FPCloseFork.

Parameters:
* `server`: server of the fork's session
* `forkid`: the open fork

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afp_fork_command](proto_fork.c.md#afp_fork_command)

Called by: [close_fork](forklist.c.md#close_fork), [close_unclosed_forks](forklist.c.md#close_unclosed_forks)

Mentioned in the documentation of: [close_fork](forklist.c.md#close_fork)

### afp_flushfork

```c
int afp_flushfork(struct afp_volume *volume, unsigned short forkid, int wait)
```

Defined at lines 149 to 153. Declared in [lib/afp_internal.h](afp_internal.h.md).

Flush an open fork with FPFlushFork.

afpd answers with success whatever its fsync(2) of the fork returns.

Parameters:
* `volume`: volume of the fork
* `forkid`: the open fork
* `wait`: the reply's wait, as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) takes it

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afp_fork_command](proto_fork.c.md#afp_fork_command)

Called by: [appledouble_close](resource.c.md#appledouble_close), [flush_dirty_forks_for_file](forklist.c.md#flush_dirty_forks_for_file), [ml_fsync](midlevel.c.md#ml_fsync)

### afp_syncfork

```c
int afp_syncfork(struct afp_volume *volume, unsigned short forkid, int wait)
```

Defined at lines 166 to 169. Declared in [lib/afp_internal.h](afp_internal.h.md).

Flush an open fork with FPSyncFork.

afpd reports a failed fsync(2) of the fork in the result.

Parameters:
* `volume`: volume of the fork
* `forkid`: the open fork
* `wait`: the reply's wait, as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) takes it

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afp_fork_command](proto_fork.c.md#afp_fork_command)

Called by: [ml_fsync](midlevel.c.md#ml_fsync)

### afp_openfork_reply

```c
int afp_openfork_reply(struct afp_server *server, char *buf, unsigned int size, void *x)
```

Defined at lines 183 to 225. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPOpenFork reply into the open fork's record.

afpd's deny-mode refusal carries fork 0 and the file's parameters. A new session is counted before its first reply, after the old one's last.

Parameters:
* `server`: server of the session
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `x`: the fork's struct [afp_file_info](afp_internal.h.md#struct-afp_file_info)

Returns: 0, or -1 for a reply too short for the fork number

Calls: [afp_server_session_generation](afp_internal.h.md#afp_server_session_generation), [log_for_client](log.c.md#log_for_client), [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_openfork

```c
int afp_openfork(struct afp_volume *volume, unsigned char forktype, unsigned int dirid, unsigned short accessmode, unsigned short bitmap, char *filename, struct afp_file_info *fp)
```

Defined at lines 242 to 288. Declared in [lib/afp_internal.h](afp_internal.h.md).

Open a data or resource fork with FPOpenFork.

Parameters:
* `volume`: volume of the file
* `forktype`: 1 for the resource fork, 0 for the data fork
* `dirid`: directory of the file
* `accessmode`: AFP_OPENFORK_ALLOWREAD, AFP_OPENFORK_ALLOWWRITE and AFP_OPENFORK_DENYWRITE bits
* `bitmap`: file parameters to read into fp, the node ID or the data fork length
* `filename`: AFP name of the file in dirid
* `fp`: receives the fork number and those parameters

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 when it cannot be built

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [ll_open](lowlevel.c.md#ll_open), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink)

Mentioned in the documentation of: [ll_write_access](lowlevel.c.md#ll_write_access)

### afp_byterangelock

```c
int afp_byterangelock(struct afp_volume *volume, unsigned char flag, unsigned short forkid, uint32_t offset, uint32_t len, uint32_t *generated_offset)
```

Defined at lines 290 to 317. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [byte_range](lowlevel.c.md#byte_range)

### afp_byterangelock_reply

```c
int afp_byterangelock_reply(struct afp_server *server, char *buf, unsigned int size, void *x)
```

Defined at lines 319 to 334. Declared in [lib/afp_replies.h](afp_replies.h.md).

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_byterangelockext

```c
int afp_byterangelockext(struct afp_volume *volume, unsigned char flag, unsigned short forkid, uint64_t offset, uint64_t len, uint64_t *generated_offset)
```

Defined at lines 336 to 363. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [hton64](utils.h.md#hton64)

Called by: [byte_range](lowlevel.c.md#byte_range)

### afp_byterangelockext_reply

```c
int afp_byterangelockext_reply(struct afp_server *server, char *buf, unsigned int size, void *x)
```

Defined at lines 365 to 380. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [ntoh64](utils.h.md#ntoh64)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)
