---
type: C Source File
title: "lib/proto_server.c"
description: "AFP server parameter, message, and sleep requests, and their replies."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_server.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [did.h](did.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [forklist.h](forklist.h.md)
* [utils.h](utils.h.md)
* System headers: `stdlib.h`, `string.h`, `time.h`

# Functions

### server_uses_local_time

```c
static int server_uses_local_time(const struct afp_server *server)
```

Defined at lines 42 to 46.

Whether a server's dates are its local time, as AFP 2's are.

Parameters:
* `server`: the server, or NULL

Returns: 1 when they are

Called by: [afp_date_from_unix](proto_server.c.md#afp_date_from_unix), [afp_date_to_unix](proto_server.c.md#afp_date_to_unix), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply)

### afp_date_to_unix

```c
time_t afp_date_to_unix(const struct afp_server *server, uint32_t date)
```

Defined at lines 56 to 75. Declared in [lib/afp_internal.h](afp_internal.h.md).

Convert an AFP date to a time.

Parameters:
* `server`: the server, whose AFP 2 dates are its local time, or NULL
* `date`: the date in network order

Returns: the time

Calls: [server_uses_local_time](proto_server.c.md#server_uses_local_time)

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [parse_date](proto_replyblock.c.md#parse_date), [parse_volbitmap_reply](proto_volume.c.md#parse_volbitmap_reply)

### afp_date_from_unix

```c
uint32_t afp_date_from_unix(const struct afp_server *server, time_t date)
```

Defined at lines 88 to 113. Declared in [lib/afp_internal.h](afp_internal.h.md).

Convert a time to an AFP date.

A time past what AFP's signed 32 bits from 2000 hold takes the nearest date they hold but 0x80000000, the unset date.

Parameters:
* `server`: the server, whose AFP 2 dates are its local time, or NULL
* `date`: the time

Returns: the date in network order

Calls: [server_uses_local_time](proto_server.c.md#server_uses_local_time)

Called by: [set_params](proto_files.c.md#set_params)

### afp_getsrvrparms

```c
int afp_getsrvrparms(struct afp_server *server)
```

Defined at lines 122 to 135. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask a server for its time and volumes with FPGetSrvrParms.

Parameters:
* `server`: the server, which [afp_getsrvrparms_reply()](proto_server.c.md#afp_getsrvrparms_reply) fills

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afpc_transport_get_server_parameters](transport.c.md#afpc_transport_get_server_parameters)

### afp_getsrvrparms_reply

```c
int afp_getsrvrparms_reply(struct afp_server *server, char *msg, unsigned int size, void *other)
```

Defined at lines 150 to 241. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse an FPGetSrvrParms reply into the server's time and volumes.

The volumes change under the list lock, which walkers of every server's volumes hold; a list with a volume attached or mounted is in use and stays.

Parameters:
* `server`: server of the session, which receives the volumes
* `msg`: the reply, DSI header first
* `size`: bytes of msg
* `ignore`: unused

Returns: 0, or -1 for a reply cut short or a volume list not allocated

Calls: [afp_date_to_unix](proto_server.c.md#afp_date_to_unix), [afp_free_volumes](afp.c.md#afp_free_volumes), [afp_lock_server_list](afp.c.md#afp_lock_server_list), [afp_open_lock_init](forklist.c.md#afp_open_lock_init), [afp_unlock_server_list](afp.c.md#afp_unlock_server_list), [convert_mac_roman_to_utf8](codepage.c.md#convert_mac_roman_to_utf8), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [copy_from_pascal](utils.c.md#copy_from_pascal), [dir_cache_init](did.c.md#dir_cache_init), [log_for_client](log.c.md#log_for_client), [server_uses_local_time](proto_server.c.md#server_uses_local_time), [something_is_attached](afp.c.md#something_is_attached), [something_is_mounted](afp.c.md#something_is_mounted)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

Mentioned in the documentation of: [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms)

### afp_getsrvrmsg_reply

```c
int afp_getsrvrmsg_reply(struct afp_server *server, char *buf, unsigned int size, void *other)
```

Defined at lines 253 to 305. Declared in [lib/afp_replies.h](afp_replies.h.md).

Copy the message an FPGetSrvrMsg reply carries.

Parameters:
* `server`: unused
* `buf`: the reply
* `size`: its length
* `other`: receives AFP_LOGINMESG_LEN bytes of message, or NULL

Returns: 0, or -1 for a reply cut short or a message that runs past it

Calls: [copy_from_pascal](utils.c.md#copy_from_pascal), [copy_from_pascal_two](utils.c.md#copy_from_pascal_two), [log_for_client](log.c.md#log_for_client)

Dispatched via: [afp_replies](proto_reply.c.md#afp_replies)

### afp_getsrvrmsg

```c
int afp_getsrvrmsg(struct afp_server *server, unsigned short messagetype, unsigned char utf8, int wait, char *mesg)
```

Defined at lines 318 to 342. Declared in [lib/afp_internal.h](afp_internal.h.md).

Ask a server for its login or server message with FPGetSrvrMsg.

Parameters:
* `server`: the server
* `messagetype`: AFPMESG_LOGIN or AFPMESG_SERVER
* `utf8`: 1 to ask for the message in UTF-8
* `wait`: the reply's wait, as [afpc_dsi_send()](dsi.c.md#afpc_dsi_send) takes it
* `mesg`: receives AFP_LOGINMESG_LEN bytes, or NULL

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afpc_dsi_incoming_attention](dsi.c.md#afpc_dsi_incoming_attention)

### afp_zzzzz

```c
int afp_zzzzz(struct afp_server *server)
```

Defined at lines 351 to 367. Declared in [lib/afp_internal.h](afp_internal.h.md).

Tell a server the session is going to sleep, with FPZzzzz.

Parameters:
* `server`: the server

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_suspend](afp.c.md#afp_server_suspend)
