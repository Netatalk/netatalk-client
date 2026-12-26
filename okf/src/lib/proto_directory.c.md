---
type: C Source File
title: "lib/proto_directory.c"
description: "AFP requests that create a directory, move, rename, exchange or enumerate, and the parsers of the replies that carry data."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_directory.c"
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
* System headers: `limits.h`, `stdlib.h`, `string.h`

# Functions

### enumerate_max_payload

```c
static unsigned int enumerate_max_payload(struct afp_server *server)
```

Defined at lines 67 to 77.

Compute how many bytes of entries an enumerate reply may carry.

Parameters:
* `server`: server whose receive buffer takes the reply

Returns: the receive buffer less the DSI header and the reply's own header, 0 when the buffer holds no more

Called by: [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [enumerate_max_reply_size](proto_directory.c.md#enumerate_max_reply_size)

Mentioned in the documentation of: [enumerate_max_reply_size](proto_directory.c.md#enumerate_max_reply_size)

### enumerate_max_reply_size

```c
static unsigned int enumerate_max_reply_size(struct afp_server *server)
```

Defined at lines 87 to 91.

Compute the reply size FPEnumerate and FPEnumerateExt may offer.

Their MaxReplySize field is a signed 16-bit value.

Parameters:
* `server`: server whose receive buffer takes the reply

Returns: [enumerate_max_payload()](proto_directory.c.md#enumerate_max_payload), capped at AFP_ENUMERATE_MAX_REPLY_SIZE

Calls: [enumerate_max_payload](proto_directory.c.md#enumerate_max_payload)

Called by: [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext)

### afp_exchangefiles

```c
int afp_exchangefiles(struct afp_volume *volume, unsigned int src_did, unsigned int dst_did, char *src_path, char *dst_path)
```

Defined at lines 104 to 150. Declared in [lib/afp_internal.h](afp_internal.h.md).

Swap two files' contents with FPExchangeFiles.

Parameters:
* `volume`: volume of both files
* `src_did`: directory of the first
* `dst_did`: directory of the second
* `src_path`: AFP name of the first in src_did
* `dst_path`: AFP name of the second in dst_did

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_exchange](midlevel.c.md#ml_exchange), [rename_object](midlevel.c.md#rename_object)

### afp_moveandrename

```c
int afp_moveandrename(struct afp_volume *volume, unsigned int src_did, unsigned int dst_did, char *src_path, char *dst_path, char *new_name)
```

Defined at lines 165 to 234. Declared in [lib/afp_internal.h](afp_internal.h.md).

Move an object, renaming it, with FPMoveAndRename.

Parameters:
* `volume`: volume of the object
* `src_did`: its directory
* `dst_did`: the directory it moves to
* `src_path`: AFP name of the object in src_did
* `dst_path`: AFP name of a folder in dst_did to move into, or NULL
* `new_name`: the name it takes

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [rename_object](midlevel.c.md#rename_object)

### afp_rename

```c
int afp_rename(struct afp_volume *volume, unsigned int dirid, char *path_from, char *path_to)
```

Defined at lines 246 to 286. Declared in [lib/afp_internal.h](afp_internal.h.md).

Rename an object within its directory with FPRename.

Parameters:
* `volume`: volume of the object
* `dirid`: its directory
* `path_from`: its AFP name
* `path_to`: the AFP name it takes

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

### afp_createdir

```c
int afp_createdir(struct afp_volume *volume, unsigned int dirid, const char *pathname, unsigned int *did_p)
```

Defined at lines 299 to 335. Declared in [lib/afp_internal.h](afp_internal.h.md).

Create a folder with FPCreateDir.

Parameters:
* `volume`: volume of the folder
* `dirid`: its parent's directory ID
* `pathname`: its AFP name in dirid
* `did_p`: receives the new folder's ID from a reply, 0 from a reply without one

Returns: the server's AFP result, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_mkdir](midlevel.c.md#ml_mkdir)

### afp_createdir_reply

```c
int afp_createdir_reply(struct afp_server *server, char *buf, unsigned int len, void *dir_p)
```

Defined at lines 346 to 366. Declared in [lib/afp_replies.h](afp_replies.h.md).

Read the new directory's ID from an FPCreateDir reply.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: unsigned int, receives the ID, or 0 without one

Returns: 0, or non-zero for an error reply or one too short for the ID

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### enumerate_reply

```c
static int enumerate_reply(struct afp_server *server, char *buf, unsigned int size, int ext, struct afp_listing *l)
```

Defined at lines 382 to 454.

Parse an enumerate reply's entries into a listing.

A malformed entry, a name too long or a page the listing cannot hold drops the whole page.

Parameters:
* `server`: server of the session
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `ext`: 1 for the FPEnumerateExt and FPEnumerateExt2 entry header, 0 for FPEnumerate's
* `l`: the listing the entries join

Returns: 0, or non-zero for an error reply or a malformed one

Calls: [afp_listing_commit](listing.c.md#afp_listing_commit), [afp_listing_reserve](listing.c.md#afp_listing_reserve), [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

Called by: [afp_enumerate_reply](proto_directory.c.md#afp_enumerate_reply), [afp_enumerateext2_reply](proto_directory.c.md#afp_enumerateext2_reply)

Mentioned in the documentation of: [afp_enumerate_reply](proto_directory.c.md#afp_enumerate_reply), [afp_enumerateext2_reply](proto_directory.c.md#afp_enumerateext2_reply)

### afp_enumerate_reply

```c
int afp_enumerate_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 465 to 469. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPEnumerate reply into the listing other points at.

Parameters:
* `server`: server of the session
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `other`: the struct [afp_listing](afp_internal.h.md#struct-afp_listing) the entries join

Returns: [enumerate_reply()](proto_directory.c.md#enumerate_reply)'s result

Calls: [enumerate_reply](proto_directory.c.md#enumerate_reply)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_enumerateext2_reply

```c
int afp_enumerateext2_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 482 to 486. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPEnumerateExt or FPEnumerateExt2 reply into a listing.

The two commands share the entry header.

Parameters:
* `server`: server of the session
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `other`: the struct [afp_listing](afp_internal.h.md#struct-afp_listing) the entries join

Returns: [enumerate_reply()](proto_directory.c.md#enumerate_reply)'s result

Calls: [enumerate_reply](proto_directory.c.md#enumerate_reply)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_enumerate

```c
int afp_enumerate(struct afp_volume *volume, unsigned int dirid, unsigned int filebitmap, unsigned int dirbitmap, unsigned short reqcount, unsigned short startindex, const char *path, struct afp_listing *l)
```

Defined at lines 503 to 558. Declared in [lib/afp_internal.h](afp_internal.h.md).

List a page of a directory with FPEnumerate.

Parameters:
* `volume`: volume of the directory
* `dirid`: its parent's ID
* `filebitmap`: parameters to read for a file
* `dirbitmap`: parameters to read for a directory
* `reqcount`: entries asked for
* `startindex`: index of the first, from 1
* `pathname`: AFP name of the directory in dirid
* `l`: the listing the page's entries join

Returns: the server's AFP result, kFPObjectNotFound past the last entry, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request or the listing, or for a malformed reply

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [enumerate_max_reply_size](proto_directory.c.md#enumerate_max_reply_size), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

### afp_enumerateext

```c
int afp_enumerateext(struct afp_volume *volume, unsigned int dirid, unsigned int filebitmap, unsigned int dirbitmap, unsigned short reqcount, unsigned short startindex, const char *path, struct afp_listing *l)
```

Defined at lines 575 to 630. Declared in [lib/afp_internal.h](afp_internal.h.md).

List a page of a directory with FPEnumerateExt.

Parameters:
* `volume`: volume of the directory
* `dirid`: its parent's ID
* `filebitmap`: parameters to read for a file
* `dirbitmap`: parameters to read for a directory
* `reqcount`: entries asked for
* `startindex`: index of the first, from 1
* `pathname`: AFP name of the directory in dirid
* `l`: the listing the page's entries join

Returns: the server's AFP result, kFPObjectNotFound past the last entry, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request or the listing, or for a malformed reply

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [enumerate_max_reply_size](proto_directory.c.md#enumerate_max_reply_size), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

### afp_enumerateext2

```c
int afp_enumerateext2(struct afp_volume *volume, unsigned int dirid, unsigned int filebitmap, unsigned int dirbitmap, unsigned short reqcount, unsigned long startindex, const char *path, struct afp_listing *l)
```

Defined at lines 650 to 707. Declared in [lib/afp_internal.h](afp_internal.h.md).

List a page of a directory with FPEnumerateExt2.

Offers the receive buffer less the headers as the reply's 32-bit budget. The reply's wait grows with that budget.

Parameters:
* `volume`: volume of the directory
* `dirid`: parent of the directory
* `filebitmap`: parameters to read for each file
* `dirbitmap`: parameters to read for each directory
* `reqcount`: the cap on entries to return
* `startindex`: index of the first entry, from 1
* `pathname`: AFP name of the directory in dirid
* `l`: the listing the page's entries join

Returns: the server's AFP result, kFPObjectNotFound past the last entry, [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails, or -1 without memory for the request or the listing, or for a malformed reply

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait), [copy_path](utils.c.md#copy_path), [enumerate_max_payload](proto_directory.c.md#enumerate_max_payload), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

# Types

### struct ext2_reply_entry

Defined at line 40.
* `uint16_t size`
* `uint8_t isdir`
* `uint8_t pad`

### struct reply_entry

Defined at line 35.
* `uint8_t size`
* `uint8_t isdir`

# Typedefs and enums

* `typedef struct ext2_reply_entry ext2_reply_entry`
* `typedef struct reply_entry reply_entry`

# Macros

* Undocumented: `AFP_ENUMERATE_BYTES_PER_SECOND`, `AFP_ENUMERATE_MAX_REPLY_SIZE`, `AFP_ENUMERATE_REPLY_HEADER_BYTES`
