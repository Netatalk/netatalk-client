---
type: C Source File
title: "lib/proto_desktop.c"
description: "AFP Desktop database requests and the parsing of their replies."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_desktop.c"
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

### afp_geticon

```c
int afp_geticon(struct afp_volume *volume, unsigned int filecreator, unsigned int filetype, unsigned char icontype, unsigned short length, struct afp_icon *icon)
```

Defined at lines 36 to 66. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [process_desktop_code](../daemon/commands.c.md#process_desktop_code)

### afp_geticon_reply

```c
int afp_geticon_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 68 to 101. Declared in [lib/afp_replies.h](afp_replies.h.md).

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_addcomment_sized

```c
int afp_addcomment_sized(struct afp_volume *volume, unsigned int did, const char *pathname, const void *comment, size_t comment_size)
```

Defined at lines 104 to 176. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [appledouble_write](resource.c.md#appledouble_write), [process_desktop_set_comment](../daemon/commands.c.md#process_desktop_set_comment), [set_comment_length](resource.c.md#set_comment_length)

### afp_getcomment

```c
int afp_getcomment(struct afp_volume *volume, unsigned int did, const char *pathname, struct afp_comment *comment)
```

Defined at lines 178 to 208. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [process_desktop_path](../daemon/commands.c.md#process_desktop_path), [read_comment](resource.c.md#read_comment)

### afp_getcomment_reply

```c
int afp_getcomment_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 210 to 241. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_closedt

```c
int afp_closedt(struct afp_server *server, unsigned short refnum)
```

Defined at lines 243 to 259. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_detach_volume](afp.c.md#afp_detach_volume)

### afp_opendt

```c
int afp_opendt(struct afp_volume *volume, unsigned short *refnum)
```

Defined at lines 263 to 280. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [desktop_ensure_open](../daemon/commands.c.md#desktop_ensure_open), [ensure_dt_opened](resource.c.md#ensure_dt_opened)

### afp_opendt_reply

```c
int afp_opendt_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 283 to 304. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_geticoninfo

```c
int afp_geticoninfo(struct afp_volume *volume, unsigned int filecreator, unsigned short index, struct afp_icon_info *info)
```

Defined at lines 306 to 332. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [process_desktop_code](../daemon/commands.c.md#process_desktop_code)

### afp_geticoninfo_reply

```c
int afp_geticoninfo_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 334 to 362. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getappl

```c
int afp_getappl(struct afp_volume *volume, unsigned int filecreator, unsigned short index, unsigned short bitmap, struct afp_appl *appl)
```

Defined at lines 364 to 393. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [process_desktop_code](../daemon/commands.c.md#process_desktop_code)

### afp_getappl_reply

```c
int afp_getappl_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 404 to 438. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPGetAPPL reply into the application record.

Parameters:
* `server`: the server, for the dates
* `buf`: the reply
* `size`: its length
* `other`: the struct [afp_appl](afp_internal.h.md#struct-afp_appl) to fill

Returns: 0, or non-zero for an error reply or a malformed one

Calls: [log_for_client](log.c.md#log_for_client), [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)
