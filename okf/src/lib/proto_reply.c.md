---
type: C Source File
title: "lib/proto_reply.c"
description: "The table that gives a reply to its AFP command's parser."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_reply.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_replies.h](afp_replies.h.md)
* [client.h](client.h.md)
* [compat.h](compat.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)

# Function tables

### afp_replies

Initialized at line 51. Dispatches to: [afp_blank_reply](proto_reply.c.md#afp_blank_reply), [afp_byterangelock_reply](proto_fork.c.md#afp_byterangelock_reply), [afp_byterangelockext_reply](proto_fork.c.md#afp_byterangelockext_reply), [afp_changepassword_reply](proto_login.c.md#afp_changepassword_reply), [afp_createdir_reply](proto_directory.c.md#afp_createdir_reply), [afp_enumerate_reply](proto_directory.c.md#afp_enumerate_reply), [afp_enumerateext2_reply](proto_directory.c.md#afp_enumerateext2_reply), [afp_getappl_reply](proto_desktop.c.md#afp_getappl_reply), [afp_getcomment_reply](proto_desktop.c.md#afp_getcomment_reply), [afp_getextattr_reply](proto_attr.c.md#afp_getextattr_reply), [afp_getfiledirparms_reply](proto_files.c.md#afp_getfiledirparms_reply), [afp_geticon_reply](proto_desktop.c.md#afp_geticon_reply), [afp_geticoninfo_reply](proto_desktop.c.md#afp_geticoninfo_reply), [afp_getsessiontoken_reply](proto_session.c.md#afp_getsessiontoken_reply), [afp_getsrvrmsg_reply](proto_server.c.md#afp_getsrvrmsg_reply), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_getuserinfo_reply](proto_map.c.md#afp_getuserinfo_reply), [afp_getvolparms_reply](proto_volume.c.md#afp_getvolparms_reply), [afp_listextattrs_reply](proto_attr.c.md#afp_listextattrs_reply), [afp_login_reply](proto_login.c.md#afp_login_reply), [afp_mapid_reply](proto_map.c.md#afp_mapid_reply), [afp_mapname_reply](proto_map.c.md#afp_mapname_reply), [afp_opendt_reply](proto_desktop.c.md#afp_opendt_reply), [afp_openfork_reply](proto_fork.c.md#afp_openfork_reply), [afp_read_reply](proto_files.c.md#afp_read_reply), [afp_readext_reply](proto_files.c.md#afp_readext_reply), [afp_volopen_reply](proto_volume.c.md#afp_volopen_reply), [afp_write_reply](proto_files.c.md#afp_write_reply), [afp_writeext_reply](proto_files.c.md#afp_writeext_reply)

# Functions

### afp_blank_reply

```c
static int afp_blank_reply(struct afp_server *server, char *buf, unsigned int size, void *ignored)
```

Defined at lines 38 to 49.

Take the result of a reply that carries nothing more.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: unused
* `ignored`: unused

Returns: the reply's error code

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_reply

```c
int afp_reply(unsigned short subcommand, struct afp_server *server, void *other)
```

Defined at lines 142 to 163. Declared in [lib/afp_replies.h](afp_replies.h.md).

Hand a reply to its command's parser.

Parameters:
* `subcommand`: the AFP command the reply answers
* `server`: the server it came from
* `other`: the request's caller data

Returns: the parser's result, 0 without a parser, or -1 for a reply shorter than a DSI header

Calls: [log_for_client](log.c.md#log_for_client)

Called by: [afpc_dsi_command_reply](dsi.c.md#afpc_dsi_command_reply)

Uses file-scope variables: `afp_replies`
