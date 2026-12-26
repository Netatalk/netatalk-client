---
type: C Source File
title: "lib/proto_files.c"
description: "AFP file and parameter requests, reads, writes and copies, and the parsers of the replies that carry data."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_files.c"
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
* System headers: `errno.h`, `stdlib.h`, `string.h`

# Functions

### put_word

```c
static char * put_word(char *p, uint32_t value)
```

Defined at lines 42 to 46.

Store a 32-bit value already in network order.

Parameters:
* `p`: where the value goes, at any alignment
* `value`: the value, in network order

Returns: the byte after the value

Called by: [set_params](proto_files.c.md#set_params)

### set_params

```c
static int set_params(struct afp_volume *volume, uint8_t command, unsigned int dirid, const char *pathname, unsigned short bitmap, const struct afp_dirent *e)
```

Defined at lines 65 to 149.

Set parameters of a file or a directory with one AFP command.

The parameters follow the path in the order of their bits.

Parameters:
* `volume`: volume of the object
* `command`: afpSetFileDirParms or afpSetDirParms
* `dirid`: its directory
* `pathname`: its AFP name in dirid
* `bitmap`: the parameters to set: kFPAttributeBit, the creation and modification dates, kFPFinderInfoBit, the owner, the group and kFPUnixPrivsBit
* `e`: their values; kFPOwnerIDBit and kFPGroupIDBit, which a directory alone has, take unixprivs' uid and gid

Returns: the server's answer, ETIMEDOUT for a request without one, or a negative errno for one that failed otherwise, sent or not

Calls: [afp_date_from_unix](proto_server.c.md#afp_date_from_unix), [afp_sec_from_ns](afp_internal.h.md#afp_sec_from_ns), [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [put_word](proto_files.c.md#put_word), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [afp_setdirparms](proto_files.c.md#afp_setdirparms), [afp_setfiledirparms](proto_files.c.md#afp_setfiledirparms)

### afp_setfiledirparms

```c
int afp_setfiledirparms(struct afp_volume *volume, unsigned int dirid, const char *pathname, unsigned short bitmap, const struct afp_dirent *e)
```

Defined at lines 162 to 167. Declared in [lib/afp_internal.h](afp_internal.h.md).

Set parameters files and directories share with FPSetFileDirParms.

Parameters:
* `volume`: volume of the object
* `dirid`: its directory
* `pathname`: its AFP name in dirid
* `bitmap`: the parameters to set
* `e`: their values

Returns: the server's answer, ETIMEDOUT for a request without one, or a negative errno for one that failed otherwise, sent or not

Calls: [set_params](proto_files.c.md#set_params)

Called by: [appledouble_write](resource.c.md#appledouble_write), [copy_into_destination](midlevel.c.md#copy_into_destination), [set_parameters](midlevel.c.md#set_parameters)

### afp_setdirparms

```c
int afp_setdirparms(struct afp_volume *volume, unsigned int dirid, const char *pathname, unsigned short bitmap, const struct afp_dirent *e)
```

Defined at lines 180 to 185. Declared in [lib/afp_internal.h](afp_internal.h.md).

Set a directory's parameters with FPSetDirParms.

Parameters:
* `volume`: volume of the directory
* `dirid`: its parent directory
* `pathname`: its AFP name in dirid
* `bitmap`: the parameters to set
* `e`: their values

Returns: the server's answer, ETIMEDOUT for a request without one, or a negative errno for one that failed otherwise, sent or not

Calls: [set_params](proto_files.c.md#set_params)

Called by: [set_parameters](midlevel.c.md#set_parameters)

### afp_delete

```c
int afp_delete(struct afp_volume *volume, unsigned int dirid, char *pathname)
```

Defined at lines 196 to 236. Declared in [lib/afp_internal.h](afp_internal.h.md).

Delete a file or an empty directory with FPDelete.

Parameters:
* `volume`: volume of the object
* `dirid`: its directory
* `pathname`: AFP name of the object in dirid

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [delete_target](midlevel.c.md#delete_target), [ll_open](lowlevel.c.md#ll_open), [ml_symlink](midlevel.c.md#ml_symlink), [rename_object](midlevel.c.md#rename_object)

### afp_copyfile

```c
int afp_copyfile(struct afp_volume *volume, unsigned int srcdid, char *srcname, unsigned int dstdid, char *dstname, int wait)
```

Defined at lines 253 to 303. Declared in [lib/afp_internal.h](afp_internal.h.md).

Copy a file on the server with FPCopyFile.

The server copies the file with its resource fork and extended attributes to a new file of the same volume. Its reply follows the copy of the data.

Parameters:
* `volume`: volume of both files
* `srcdid`: directory of the source
* `srcname`: AFP name of the source in srcdid
* `dstdid`: directory of the copy
* `dstname`: AFP name of the copy in dstdid, which must not exist
* `wait`: seconds to wait for the reply

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 when it cannot be built

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination)

### afp_read

```c
int afp_read(struct afp_volume *volume, unsigned short forkid, uint32_t offset, uint32_t count, struct afp_rx_buffer *rx)
```

Defined at lines 319 to 351. Declared in [lib/afp_internal.h](afp_internal.h.md).

Read from an open fork with FPRead, the AFP 2 read.

The reply's wait grows with count, at AFP_DATA_BYTES_PER_SECOND.

Parameters:
* `volume`: volume of the fork
* `forkid`: the open fork
* `offset`: byte offset to read from
* `count`: bytes to read
* `rx`: receives the data and its length

Returns: the server's AFP result, kFPEOFErr at the end of the fork, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait)

Called by: [ll_read](lowlevel.c.md#ll_read), [ml_readlink](midlevel.c.md#ml_readlink)

### afp_read_reply

```c
int afp_read_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 365 to 391. Declared in [lib/afp_replies.h](afp_replies.h.md).

Copy an FPRead reply's data into the read's buffer.

Data past the buffer is dropped, and logged.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: the struct [afp_rx_buffer](afp_internal.h.md#struct-afp_rx_buffer), which receives the data, its length and the result

Returns: 0, or -1 for a reply shorter than a DSI header

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_readext

```c
int afp_readext(struct afp_volume *volume, unsigned short forkid, uint64_t offset, uint64_t count, struct afp_rx_buffer *rx)
```

Defined at lines 406 to 434. Declared in [lib/afp_internal.h](afp_internal.h.md).

Read from an open fork with FPReadExt, the AFP 3 read.

The reply's wait grows with count, at AFP_DATA_BYTES_PER_SECOND.

Parameters:
* `volume`: volume of the fork
* `forkid`: the open fork
* `offset`: byte offset to read from
* `count`: bytes to read
* `rx`: receives the data and its length

Returns: the server's AFP result, kFPEOFErr at the end of the fork, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait), [hton64](utils.h.md#hton64)

Called by: [ll_read](lowlevel.c.md#ll_read), [ml_readlink](midlevel.c.md#ml_readlink)

### afp_readext_reply

```c
int afp_readext_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 448 to 474. Declared in [lib/afp_replies.h](afp_replies.h.md).

Copy an FPReadExt reply's data into the read's buffer.

Data past the buffer is dropped, and logged.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: the struct [afp_rx_buffer](afp_internal.h.md#struct-afp_rx_buffer), which receives the data, its length and the result

Returns: 0, or -1 for a reply shorter than a DSI header

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getfiledirparms_reply

```c
int afp_getfiledirparms_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 485 to 517. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPGetFileDirParms reply into a record.

Parameters:
* `server`: the server, for the dates
* `buf`: the reply
* `size`: its length
* `other`: the struct [afp_dirent](afp_internal.h.md#struct-afp_dirent) to fill

Returns: 0, or non-zero for an error reply or a malformed one

Calls: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getfiledirparms

```c
int afp_getfiledirparms(struct afp_volume *volume, unsigned int did, unsigned int filebitmap, unsigned int dirbitmap, const char *pathname, struct afp_dirent *e)
```

Defined at lines 533 to 578. Declared in [lib/afp_internal.h](afp_internal.h.md).

Read one file's or directory's parameters with FPGetFileDirParms.

Parameters:
* `volume`: volume of the object
* `did`: its directory
* `filebitmap`: parameters to read for a file
* `dirbitmap`: parameters to read for a directory
* `pathname`: AFP name of the object in did
* `e`: receives them

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without a pathname or memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [afp2_fork_reaches](lowlevel.c.md#afp2_fork_reaches), [appledouble_read](resource.c.md#appledouble_read), [appledouble_write](resource.c.md#appledouble_write), [fork_still_named](midlevel.c.md#fork_still_named), [get_parameters](midlevel.c.md#get_parameters), [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [ll_open](lowlevel.c.md#ll_open)

### afp_createfile

```c
int afp_createfile(struct afp_volume *volume, unsigned char flag, unsigned int did, char *pathname)
```

Defined at lines 590 to 626. Declared in [lib/afp_internal.h](afp_internal.h.md).

Create a file with FPCreateFile.

Parameters:
* `volume`: volume of the file
* `flag`: kFPSoftCreate, or kFPHardCreate to replace a file there
* `did`: its directory
* `pathname`: AFP name of the file in did

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [ll_createfile](lowlevel.c.md#ll_createfile)

### send_write

```c
static int send_write(struct afp_server *server, char *packet, int size, char *data, uint64_t reqcount, unsigned char command, void *written)
```

Defined at lines 643 to 656.

Frame a write's parameters and send them with its data.

Parameters:
* `server`: the fork's server
* `packet`: room for the DSI header, which the call fills in, then the command's parameters
* `size`: bytes of packet
* `data`: the data
* `reqcount`: bytes of data
* `command`: afpWrite or afpWriteExt
* `written`: receives the offset past the last byte written, or NULL

Returns: the server's AFP result, or [afpc_dsi_send_data()](dsi.c.md#afpc_dsi_send_data)'s error when the request fails

Calls: [afpc_dsi_send_data](dsi.c.md#afpc_dsi_send_data), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait)

Called by: [afp_write](proto_files.c.md#afp_write), [afp_writeext](proto_files.c.md#afp_writeext)

### afp_write

```c
int afp_write(struct afp_volume *volume, unsigned short forkid, unsigned char flag, uint32_t offset, uint32_t reqcount, char *data, uint32_t *written)
```

Defined at lines 675 to 695. Declared in [lib/afp_internal.h](afp_internal.h.md).

Write to an open fork with FPWrite, the AFP 2 write.

The reply's wait grows with reqcount, at AFP_DATA_BYTES_PER_SECOND.

Parameters:
* `volume`: the fork's volume
* `forkid`: the open fork
* `flag`: 0, or AFP_WRITE_FROM_END for an offset from the fork's end
* `offset`: where the data go
* `reqcount`: bytes of data
* `data`: the data
* `written`: receives the offset past the last byte written, or NULL

Returns: the server's AFP result, or [afpc_dsi_send_data()](dsi.c.md#afpc_dsi_send_data)'s error when the request fails

Calls: [send_write](proto_files.c.md#send_write)

Called by: [ll_write](lowlevel.c.md#ll_write)

### afp_write_reply

```c
int afp_write_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 708 to 731. Declared in [lib/afp_replies.h](afp_replies.h.md).

Take the offset an FPWrite reply carries.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: the uint32_t that receives the offset past the last byte written, 0 for an error reply, or NULL

Returns: 0

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_writeext

```c
int afp_writeext(struct afp_volume *volume, unsigned short forkid, unsigned char flag, uint64_t offset, uint64_t reqcount, char *data, uint64_t *written)
```

Defined at lines 750 to 770. Declared in [lib/afp_internal.h](afp_internal.h.md).

Write to an open fork with FPWriteExt, the AFP 3 write.

The reply's wait grows with reqcount, at AFP_DATA_BYTES_PER_SECOND.

Parameters:
* `volume`: the fork's volume
* `forkid`: the open fork
* `flag`: 0, or AFP_WRITE_FROM_END for an offset from the fork's end
* `offset`: where the data go
* `reqcount`: bytes of data
* `data`: the data
* `written`: receives the offset past the last byte written, or NULL

Returns: the server's AFP result, or [afpc_dsi_send_data()](dsi.c.md#afpc_dsi_send_data)'s error when the request fails

Calls: [hton64](utils.h.md#hton64), [send_write](proto_files.c.md#send_write)

Called by: [ll_write](lowlevel.c.md#ll_write), [ml_symlink](midlevel.c.md#ml_symlink)

### afp_writeext_reply

```c
int afp_writeext_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 783 to 806. Declared in [lib/afp_replies.h](afp_replies.h.md).

Take the offset an FPWriteExt reply carries.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: the uint64_t that receives the offset past the last byte written, 0 for an error reply, or NULL

Returns: 0

Calls: [ntoh64](utils.h.md#ntoh64)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)
