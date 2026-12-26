---
type: C Source File
title: "lib/proto_map.c"
description: "FPGetUserInfo, FPMapID and FPMapName: user and group IDs and names."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_map.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [utils.h](utils.h.md)
* System headers: `stdlib.h`, `string.h`

# Functions

### afp_getuserinfo

```c
int afp_getuserinfo(struct afp_server *server, int thisuser, unsigned int userid, unsigned short bitmap, unsigned int *newuid, unsigned int *newgid)
```

Defined at lines 52 to 89. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask the server for a user's ID and primary group's ID.

Parameters:
* `server`: the server
* `thisuser`: 1 for the session's user, 0 for userid
* `userid`: the user to ask about when thisuser is 0
* `bitmap`: kFPGetUserInfo_USER_ID, kFPGetUserInfo_PRI_GROUPID, or both
* `newuid`: receives the user's ID when the bitmap asks for it and the request succeeds; left as it is otherwise
* `newgid`: receives the group's ID likewise

Returns: 0, the server's AFP result, -1 for a reply the parser refuses, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_detect_mapping](users.c.md#afp_detect_mapping)

### afp_getuserinfo_reply

```c
int afp_getuserinfo_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 107 to 152. Declared in [lib/afp_replies.h](afp_replies.h.md).

Take the IDs an FPGetUserInfo reply carries.

Each ID the bitmap names follows it, the user's before the group's; one the bitmap leaves out takes no room.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: the struct uidgid, whose bitmap names the IDs asked for and which receives the IDs, 0 for one the reply does not carry

Returns: 0, or -1 for an error reply, one without an ID asked for, or one too short for its bitmap's IDs

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_mapid

```c
int afp_mapid(struct afp_server *server, unsigned char subfunction, unsigned int id, char *name)
```

Defined at lines 173 to 193. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask the server for the name of a user or group ID with FPMapID.

Parameters:
* `server`: the logged-in server
* `subfunction`: kUserIDToName, kGroupIDToName, kUserIDToUTF8Name or kGroupIDToUTF8Name
* `id`: the ID
* `name`: receives AFPC_MAX_NAME_BYTES bytes, the name NUL-terminated, or NULL

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_detect_mapping](users.c.md#afp_detect_mapping)

### afp_mapid_reply

```c
int afp_mapid_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 210 to 253. Declared in [lib/afp_replies.h](afp_replies.h.md).

Take the name an FPMapID reply carries.

The name follows the DSI header, its length in two bytes for a UTF-8 name and in one for a Mac Roman name.

Parameters:
* `server`: unused
* `buf`: the reply, DSI header first
* `size`: bytes of buf
* `other`: the request's subfunction, and the caller's buffer of AFPC_MAX_NAME_BYTES for the name, which may be NULL

Returns: 0, or -1 for a reply too short for its name's length, one whose name runs past its end, or one that answers an error

Calls: [copy_from_pascal](utils.c.md#copy_from_pascal), [copy_from_pascal_two](utils.c.md#copy_from_pascal_two)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_mapname

```c
int afp_mapname(struct afp_server *server, unsigned char subfunction, char *name, unsigned int *id)
```

Defined at lines 255 to 285. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_to_pascal](utils.c.md#copy_to_pascal)

### afp_mapname_reply

```c
int afp_mapname_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 288 to 304. Declared in [lib/afp_replies.h](afp_replies.h.md).

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

# Types

### struct mapid_name

An FPMapID request's subfunction, and the caller's name buffer.

Defined at line 156.
* `unsigned char subfunction`
* `char * name`

### struct uidgid

[afp_getuserinfo()](proto_map.c.md#afp_getuserinfo)'s bitmap, and the IDs its reply parser takes

Defined at line 32.
* `unsigned short bitmap`
* `unsigned int uid`
* `unsigned int gid`
