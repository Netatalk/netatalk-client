---
type: C Source File
title: "lib/proto_attr.c"
description: "FPListExtAttrs, FPGetExtAttr, FPSetExtAttr and FPRemoveExtAttr."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_attr.c"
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
* System headers: `errno.h`, `stdlib.h`, `string.h`

# Functions

### afp_listextattr

```c
int afp_listextattr(struct afp_volume *volume, unsigned int dirid, unsigned short bitmap, char *pathname, struct afp_extattr_info *info)
```

Defined at lines 36 to 89. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_listxattr](midlevel.c.md#ml_listxattr)

### afp_listextattrs_reply

```c
int afp_listextattrs_reply(struct afp_server *server, char *buf, unsigned int size, void *x)
```

Defined at lines 91 to 148. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getextattr_reply

```c
int afp_getextattr_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 150 to 207. Declared in [lib/afp_replies.h](afp_replies.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getextattr

```c
int afp_getextattr(struct afp_volume *volume, unsigned int dirid, unsigned short bitmap, unsigned int replysize, const char *pathname, unsigned short namelen, const char *name, struct afp_extattr_info *info)
```

Defined at lines 210 to 278. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [hton64](utils.h.md#hton64), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr)

### afp_setextattr

```c
int afp_setextattr(struct afp_volume *volume, unsigned int dirid, unsigned short bitmap, uint64_t offset, const char *pathname, unsigned short namelen, const char *name, unsigned int attribdatalen, const char *attribdata)
```

Defined at lines 300 to 385. Declared in [lib/afp_internal.h](afp_internal.h.md).

Set an extended attribute's value with FPSetExtAttr.

The reply's wait grows with the value, at AFP_DATA_BYTES_PER_SECOND.

Parameters:
* `volume`: the object's volume, or NULL
* `dirid`: the directory the path starts from
* `bitmap`: kXAttrNoFollow, kXAttrCreate and kXAttrReplace, or 0
* `offset`: where the value goes in the attribute, 0
* `pathname`: the object's path
* `namelen`: bytes of name
* `name`: the attribute's name
* `attribdatalen`: bytes of the value
* `attribdata`: the value, or NULL with a length of 0

Returns: the server's AFP result, -1 without a volume, for a NULL value with a length or when the request cannot be built, -E2BIG for a request longer than the server's quantum, or [afpc_dsi_send_data()](dsi.c.md#afpc_dsi_send_data)'s error when it fails

Calls: [afpc_dsi_send_data](dsi.c.md#afpc_dsi_send_data), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait), [copy_path](utils.c.md#copy_path), [hton64](utils.h.md#hton64), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_setxattr](midlevel.c.md#ml_setxattr)

### afp_removeextattr

```c
int afp_removeextattr(struct afp_volume *volume, unsigned int dirid, unsigned short bitmap, const char *pathname, unsigned short namelen, const char *name)
```

Defined at lines 387 to 444. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [copy_path](utils.c.md#copy_path), [log_for_client](log.c.md#log_for_client), [sizeof_path_header](utils.c.md#sizeof_path_header), [unixpath_to_afppath](utils.c.md#unixpath_to_afppath)

Called by: [ml_removexattr](midlevel.c.md#ml_removexattr)
