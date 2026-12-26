---
type: C Source File
title: "lib/dsi.c"
description: "DSI framing, the request queue and reply dispatch of a session."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/dsi.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [afp_replies.h](afp_replies.h.md)
* [client.h](client.h.md)
* [codepage.h](codepage.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [uam_registry.h](uam_registry.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `fcntl.h`, `poll.h`, `signal.h`, `stddef.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/socket.h`, `sys/stat.h`, `sys/time.h`, `sys/types.h`, `sys/uio.h`, `time.h`, `unistd.h`

# Functions

### take_request_id

```c
static uint16_t take_request_id(struct afp_server *server, unsigned int *generation)
```

Defined at lines 85 to 112.

Take the session's next request ID.

A connect restarts the IDs of a server without a replay cache under the same lock, so the generation read with the ID is that of the ID's sequence.

Parameters:
* `server`: the server, whose last request ID advances
* `generation`: receives the generation of the connection the ID is for, or NULL

Returns: the ID, in network byte order

Calls: [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation)

Called by: [afpc_dsi_tickle_unless_busy](dsi.c.md#afpc_dsi_tickle_unless_busy), [send_frame](dsi.c.md#send_frame)

### afpc_dsi_setup_header

```c
void afpc_dsi_setup_header(struct afp_server *server, struct dsi_header *header, char command)
```

Defined at lines 125 to 132.

Fill a DSI header, whose request ID its send takes.

The send takes the ID with the generation of the connection the frame goes out on, so a connect between the two leaves no frame an ID of the sequence the connect ended.

Parameters:
* `server`: unused
* `header`: the header
* `command`: the DSI command

Called by: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_byterangelock](proto_fork.c.md#afp_byterangelock), [afp_byterangelockext](proto_fork.c.md#afp_byterangelockext), [afp_changepassword](proto_login.c.md#afp_changepassword), [afp_closedt](proto_desktop.c.md#afp_closedt), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_disconnectoldsession](proto_session.c.md#afp_disconnectoldsession), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_fork_command](proto_fork.c.md#afp_fork_command), [afp_getappl](proto_desktop.c.md#afp_getappl), [afp_getcomment](proto_desktop.c.md#afp_getcomment), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_geticon](proto_desktop.c.md#afp_geticon), [afp_geticoninfo](proto_desktop.c.md#afp_geticoninfo), [afp_getsessiontoken](proto_session.c.md#afp_getsessiontoken), [afp_getsrvrmsg](proto_server.c.md#afp_getsrvrmsg), [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms), [afp_getuserinfo](proto_map.c.md#afp_getuserinfo), [afp_getvolparms](proto_volume.c.md#afp_getvolparms), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_login](proto_login.c.md#afp_login), [afp_logincont](proto_login.c.md#afp_logincont), [afp_loginext](proto_login.c.md#afp_loginext), [afp_logout](proto_login.c.md#afp_logout), [afp_mapid](proto_map.c.md#afp_mapid), [afp_mapname](proto_map.c.md#afp_mapname), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_opendt](proto_desktop.c.md#afp_opendt), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_rename](proto_directory.c.md#afp_rename), [afp_setextattr](proto_attr.c.md#afp_setextattr), [afp_setforkparms](proto_fork.c.md#afp_setforkparms), [afp_volclose](proto_volume.c.md#afp_volclose), [afp_volopen](proto_volume.c.md#afp_volopen), [afp_zzzzz](proto_server.c.md#afp_zzzzz), [afpc_dsi_opensession](dsi.c.md#afpc_dsi_opensession), [afpc_dsi_tickle_unless_busy](dsi.c.md#afpc_dsi_tickle_unless_busy), [afpc_transport_raw_command](transport.c.md#afpc_transport_raw_command), [send_write](proto_files.c.md#send_write), [set_params](proto_files.c.md#set_params)

### afpc_dsi_tickle_unless_busy

```c
static void afpc_dsi_tickle_unless_busy(struct afp_server *server)
```

Defined at lines 142 to 165.

Send a tickle unless a frame or a full socket is in its way.

The loop thread must not block, as it reads every server's replies; a frame under way keeps the session alive. No tickle goes during a reconnect.

Parameters:
* `server`: server to tickle

Calls: [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame), [take_request_id](dsi.c.md#take_request_id)

Called by: [afpc_dsi_incoming_tickle](dsi.c.md#afpc_dsi_incoming_tickle), [afpc_dsi_sendtickle](dsi.c.md#afpc_dsi_sendtickle)

### afpc_dsi_sendtickle

```c
int afpc_dsi_sendtickle(struct afp_server *server)
```

Defined at lines 173 to 177.

Tell an idle server the session is alive.

Parameters:
* `server`: server to tickle

Returns: 0

Calls: [afpc_dsi_tickle_unless_busy](dsi.c.md#afpc_dsi_tickle_unless_busy)

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

### afpc_dsi_opensession

```c
int afpc_dsi_opensession(struct afp_server *server)
```

Defined at lines 185 to 203.

Open a DSI session, offering the client's attention quantum.

Parameters:
* `server`: the server

Returns: [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s result

Calls: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header)

Called by: [afp_server_open_session](afp.c.md#afp_server_open_session)

Mentioned in the documentation of: [afp_server_open_session](afp.c.md#afp_server_open_session)

### afpc_dsi_remove_from_request_queue

```c
static void afpc_dsi_remove_from_request_queue(struct afp_server *server, struct dsi_request *toremove)
```

Defined at lines 216 to 244.

Take a sender's request off the queue, once no receiver holds it.

The request lives on the sender's stack; a flush may have taken it off already. Every answer and failure is given under the queue's lock to a queued request, so once the call returns no thread writes the request, and the sender reads its result without a lock.

Parameters:
* `server`: server whose queue held the request
* `toremove`: the sender's request

Calls: [afp_get_command_name](debug.c.md#afp_get_command_name), [log_for_client](log.c.md#log_for_client)

Called by: [send_frame](dsi.c.md#send_frame)

### afpc_dsi_flush_request_queue

```c
void afpc_dsi_flush_request_queue(struct afp_server *server)
```

Defined at lines 255 to 282.

Empty a server's queue before it reconnects.

A reply the old connection still delivers then matches no request. A request already answered keeps its result; each other one wakes with -EIO, and its sender's call returns with it.

Parameters:
* `server`: server whose queue to empty

Calls: [log_for_client](log.c.md#log_for_client)

Called by: [reconnect_held](afp.c.md#reconnect_held)

### afpc_dsi_fail_request_queue

```c
void afpc_dsi_fail_request_queue(struct afp_server *server, int error, unsigned int generation)
```

Defined at lines 294 to 317.

Wake every request waiting on a server with an error.

A request already answered, or of a newer connection, is left as it is; each stays queued for its sender to remove.

Parameters:
* `server`: server whose requests fail
* `error`: the result they receive
* `generation`: generation of the connection that ended

Called by: [disconnect_generation](loop.c.md#disconnect_generation)

### afpc_dsi_send

```c
int afpc_dsi_send(struct afp_server *server, char *msg, int size, int wait, unsigned char subcommand, void *other)
```

Defined at lines 333 to 338.

Send a request, whose reply its command's own parser reads.

Parameters:
* `server`: server to send to
* `msg`: request frame, DSI header first
* `size`: bytes of msg
* `wait`: seconds to wait for the reply, as [afpc_dsi_send_with_reply()](dsi.c.md#afpc_dsi_send_with_reply) takes them
* `subcommand`: AFP command, or the DSI command of DSI's own exchanges
* `other`: destination of the reply's contents

Returns: [afpc_dsi_send_with_reply()](dsi.c.md#afpc_dsi_send_with_reply)'s result

Calls: [afpc_dsi_send_with_reply](dsi.c.md#afpc_dsi_send_with_reply)

Called by: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_byterangelock](proto_fork.c.md#afp_byterangelock), [afp_byterangelockext](proto_fork.c.md#afp_byterangelockext), [afp_changepassword](proto_login.c.md#afp_changepassword), [afp_closedt](proto_desktop.c.md#afp_closedt), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_disconnectoldsession](proto_session.c.md#afp_disconnectoldsession), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_fork_command](proto_fork.c.md#afp_fork_command), [afp_getappl](proto_desktop.c.md#afp_getappl), [afp_getcomment](proto_desktop.c.md#afp_getcomment), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_geticon](proto_desktop.c.md#afp_geticon), [afp_geticoninfo](proto_desktop.c.md#afp_geticoninfo), [afp_getsessiontoken](proto_session.c.md#afp_getsessiontoken), [afp_getsrvrmsg](proto_server.c.md#afp_getsrvrmsg), [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms), [afp_getuserinfo](proto_map.c.md#afp_getuserinfo), [afp_getvolparms](proto_volume.c.md#afp_getvolparms), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_login](proto_login.c.md#afp_login), [afp_logincont](proto_login.c.md#afp_logincont), [afp_loginext](proto_login.c.md#afp_loginext), [afp_logout](proto_login.c.md#afp_logout), [afp_mapid](proto_map.c.md#afp_mapid), [afp_mapname](proto_map.c.md#afp_mapname), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_opendt](proto_desktop.c.md#afp_opendt), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_rename](proto_directory.c.md#afp_rename), [afp_setforkparms](proto_fork.c.md#afp_setforkparms), [afp_volclose](proto_volume.c.md#afp_volclose), [afp_volopen](proto_volume.c.md#afp_volopen), [afp_zzzzz](proto_server.c.md#afp_zzzzz), [afpc_dsi_opensession](dsi.c.md#afpc_dsi_opensession), [set_params](proto_files.c.md#set_params)

Mentioned in the documentation of: [afp_closefork](proto_fork.c.md#afp_closefork), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_disconnectoldsession](proto_session.c.md#afp_disconnectoldsession), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_flushfork](proto_fork.c.md#afp_flushfork), [afp_fork_command](proto_fork.c.md#afp_fork_command), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_getsessiontoken](proto_session.c.md#afp_getsessiontoken), [afp_getsrvrmsg](proto_server.c.md#afp_getsrvrmsg), [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms), [afp_getuserinfo](proto_map.c.md#afp_getuserinfo), [afp_login](proto_login.c.md#afp_login), [afp_loginext](proto_login.c.md#afp_loginext), [afp_logout](proto_login.c.md#afp_logout), [afp_mapid](proto_map.c.md#afp_mapid), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [afp_rename](proto_directory.c.md#afp_rename), [afp_setforkparms](proto_fork.c.md#afp_setforkparms), [afp_syncfork](proto_fork.c.md#afp_syncfork), [afp_zzzzz](proto_server.c.md#afp_zzzzz), [afpc_dsi_opensession](dsi.c.md#afpc_dsi_opensession), [byte_range](lowlevel.c.md#byte_range)

### afpc_dsi_unanswered

```c
int afpc_dsi_unanswered(int rc)
```

Defined at lines 349 to 352.

Whether a request went without the server's answer.

AFP's answers are kFPNoErr and -5000 down; anything else leaves open whether the server acted.

Parameters:
* `rc`: the request's result

Returns: 1 for a result that is no answer, 0 for an answer

Called by: [exchange_outcome](midlevel.c.md#exchange_outcome), [reconnect_held](afp.c.md#reconnect_held), [rename_object](midlevel.c.md#rename_object)

### afpc_dsi_transfer_wait

```c
int afpc_dsi_transfer_wait(const struct afp_server *server, uint64_t bytes, unsigned int bytes_per_second)
```

Defined at lines 363 to 368.

Compute the wait for a reply whose data moves at bytes_per_second.

Parameters:
* `server`: server with the default reply timeout
* `bytes`: bytes the command or its reply carries
* `bytes_per_second`: slowest rate to wait for, above 0

Returns: the default timeout plus a second per bytes_per_second bytes, the addition capped at DSI_MAX_TRANSFER_WAIT

Called by: [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [afp_setextattr](proto_attr.c.md#afp_setextattr), [copy_into_destination](midlevel.c.md#copy_into_destination), [ml_fsync](midlevel.c.md#ml_fsync), [send_write](proto_files.c.md#send_write)

### afpc_dsi_set_deadline

```c
void afpc_dsi_set_deadline(struct afp_server *server, struct dsi_request *request)
```

Defined at lines 381 to 402.

Set a written request's deadline.

Since afpd answers a session's requests in order, a request's deadline adds the waits of those written ahead and still awaited to its own. A server that answers out of order only waits longer than it needs. The caller holds send_mutex.

Parameters:
* `server`: server whose request queue to read
* `request`: request just written, with a wait above 0

Called by: [send_frame](dsi.c.md#send_frame)

### afpc_dsi_fork

```c
unsigned short afpc_dsi_fork(const struct afp_server *server, unsigned int session, unsigned short forkid)
```

Defined at lines 419 to 425.

Tie the calling thread's next request to the session of a fork.

A new session reuses fork numbers, so the request fails with EIO once a reconnect has started one. The tie lasts until the thread's next send.

Parameters:
* `server`: the fork's server
* `session`: the session generation that gave the fork
* `forkid`: the fork's number

Returns: forkid

Called by: [close_fork](forklist.c.md#close_fork), [close_unclosed_forks](forklist.c.md#close_unclosed_forks), [flush_dirty_forks_for_file](forklist.c.md#flush_dirty_forks_for_file), [fork_number](forklist.c.md#fork_number)

Uses file-scope variables: `tied_server`, `tied_session`

### afpc_dsi_fork_unsent

```c
int afpc_dsi_fork_unsent(void)
```

Defined at lines 434 to 437.

Whether the thread's last request tied to a fork went unwritten.

The server then holds the fork as it was.

Returns: 1 when the frame was not written, 0 otherwise

Called by: [close_fork](forklist.c.md#close_fork), [close_unclosed_forks](forklist.c.md#close_unclosed_forks)

Uses file-scope variables: `fork_unsent`

### may_write

```c
static int may_write(const struct afp_server *server, int tied, unsigned int session)
```

Defined at lines 450 to 459.

Whether the thread may write a frame to the descriptor it loaded.

The reconnect flag is set before a new descriptor is published and cleared after any new session is counted: a writer on it sees the flag or the count.

Parameters:
* `server`: the server
* `tied`: 1 for a frame tied to a fork
* `session`: that fork's session generation

Returns: 1 when the frame may be written, 0 when it fails with EIO

Calls: [afp_server_reconnect_is_in_progress](afp_internal.h.md#afp_server_reconnect_is_in_progress), [afp_server_reconnects_here](afp.c.md#afp_server_reconnects_here), [afp_server_session_generation](afp_internal.h.md#afp_server_session_generation)

Called by: [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame)

Mentioned in the documentation of: [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame)

### shut_both_ways

```c
static void shut_both_ways(int fd)
```

Defined at lines 469 to 473.

Shut both directions of a connection.

Each direction is shut on a call of its own: macOS refuses SHUT_RDWR once the peer's close has arrived and leaves the write side open.

Parameters:
* `fd`: the connection's descriptor

Called by: [afpc_dsi_end_sends](dsi.c.md#afpc_dsi_end_sends), [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame)

### afpc_dsi_failed_send_ends_connection

```c
int afpc_dsi_failed_send_ends_connection(size_t counted, int err)
```

Defined at lines 488 to 495.

Whether a failed send of a frame must end its connection.

Once part of a frame is queued, the next frame would start inside it. A send that counted bytes queued them, and a BSD kernel fails a send that queued part of its data, so a failure that counted none may have queued some, unless the send would have blocked. A connection the peer reset, or whose sending side or descriptor is gone, takes no next frame.

Parameters:
* `counted`: the frame's bytes the sends counted
* `err`: the failed send's errno, not EINTR

Returns: 1 when the connection must end, 0 otherwise

Called by: [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame)

### afpc_dsi_write_frame

```c
static int afpc_dsi_write_frame(struct afp_server *server, const struct dsi_frame *frame, unsigned char subcommand, int tied, unsigned int session)
```

Defined at lines 511 to 594.

Write one DSI frame to the server's socket.

The caller holds send_mutex: frames never interleave, and the descriptor loaded at the start stays open until the frame ends.

Parameters:
* `server`: server with a connected socket
* `frame`: the frame's head, at any address, and data
* `subcommand`: the AFP command the frame carries, counted for DSICommand and DSIWrite frames
* `tied`: 1 for a frame tied to a fork
* `session`: that fork's session generation

Returns: 0, or -EIO when [may_write()](dsi.c.md#may_write) refuses the frame or the write fails

Calls: [afpc_dsi_failed_send_ends_connection](dsi.c.md#afpc_dsi_failed_send_ends_connection), [log_for_client](log.c.md#log_for_client), [may_write](dsi.c.md#may_write), [shut_both_ways](dsi.c.md#shut_both_ways)

Called by: [afpc_dsi_tickle_unless_busy](dsi.c.md#afpc_dsi_tickle_unless_busy), [send_frame](dsi.c.md#send_frame)

### afpc_dsi_end_sends

```c
void afpc_dsi_end_sends(struct afp_server *server, int fd)
```

Defined at lines 607 to 612.

End the sends on a descriptor taken from its connection.

A sender writes its frame, under send_mutex, to the descriptor it loaded at the frame's start. The shutdown fails a send waiting for room, and taking the mutex waits for the frame, so the caller closes a descriptor no sender writes on, and its number can be reused.

Parameters:
* `server`: server the descriptor was taken from
* `fd`: the descriptor

Calls: [shut_both_ways](dsi.c.md#shut_both_ways)

Called by: [loop_close_descriptor](loop.c.md#loop_close_descriptor)

### send_frame

```c
static int send_frame(struct afp_server *server, const struct dsi_frame *frame, int wait, unsigned char subcommand, void *other, afpc_dsi_reply_handler reply_handler, struct afp_rx_buffer *stream_buffer)
```

Defined at lines 643 to 836.

Send a request's head and data, and wait for its reply.

A request fails while another thread reconnects, as the new connection takes nothing before its session; an expired one's late reply is dropped. A written request's answer or failure that lands before it leaves the queue is the result, even once the wait has expired.

Parameters:
* `server`: server to send to
* `frame`: the request's head, DSI header first and at any address, whose length field the call sets, and its data
* `wait`: seconds to wait for the reply, DSI_DEFAULT_TIMEOUT for the server's default, 0 for no wait, -1 for no limit
* `subcommand`: AFP command, or the DSI command of DSI's own exchanges
* `other`: destination of the reply's contents
* `reply_handler`: parser of the reply, or NULL for the command's own
* `stream_buffer`: buffer that receives a read's data, or NULL for other

Returns: the reply's result, 0 without a wait, ETIMEDOUT once it expires, -EINVAL for a server removed or never set up or a frame too long for the DSI length field, or -EIO for an unusable session, another thread's reconnect, a reconnect into a new session but for a logout, a failed write, or a request without a wait to a disconnected session

Calls: [afp_get_command_name](debug.c.md#afp_get_command_name), [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [afp_server_is_suspended](afp_internal.h.md#afp_server_is_suspended), [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_reconnect_is_in_progress](afp_internal.h.md#afp_server_reconnect_is_in_progress), [afp_server_reconnects_here](afp.c.md#afp_server_reconnects_here), [afp_server_session_generation](afp_internal.h.md#afp_server_session_generation), [afp_wait_for_started_loop](loop.c.md#afp_wait_for_started_loop), [afpc_dsi_remove_from_request_queue](dsi.c.md#afpc_dsi_remove_from_request_queue), [afpc_dsi_set_deadline](dsi.c.md#afpc_dsi_set_deadline), [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame), [log_for_client](log.c.md#log_for_client), [server_still_valid](afp.c.md#server_still_valid), [take_request_id](dsi.c.md#take_request_id)

Called by: [afpc_dsi_send_data](dsi.c.md#afpc_dsi_send_data), [afpc_dsi_send_with_reply](dsi.c.md#afpc_dsi_send_with_reply)

Uses file-scope variables: `fork_unsent`, `tied_server`, `tied_session`

Mentioned in the documentation of: [afpc_dsi_send_data](dsi.c.md#afpc_dsi_send_data), [afpc_dsi_send_with_reply](dsi.c.md#afpc_dsi_send_with_reply)

### afpc_dsi_send_with_reply

```c
int afpc_dsi_send_with_reply(struct afp_server *server, char *msg, int size, int wait, unsigned char subcommand, void *other, afpc_dsi_reply_handler reply_handler, struct afp_rx_buffer *stream_buffer)
```

Defined at lines 856 to 864.

Send a DSI request and wait for its reply.

Parameters:
* `server`: server to send to
* `msg`: request frame, DSI header first, whose length field the call sets
* `size`: bytes of msg
* `wait`: seconds to wait for the reply, as [send_frame()](dsi.c.md#send_frame) takes it
* `subcommand`: AFP command, or the DSI command of DSI's own exchanges
* `other`: destination of the reply's contents
* `reply_handler`: parser of the reply, or NULL for the command's own
* `stream_buffer`: buffer that receives a read's data, or NULL for other

Returns: what [send_frame()](dsi.c.md#send_frame) returns

Calls: [send_frame](dsi.c.md#send_frame)

Called by: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [afpc_transport_raw_command](transport.c.md#afpc_transport_raw_command)

Mentioned in the documentation of: [afpc_dsi_send](dsi.c.md#afpc_dsi_send), [raw_wait](transport.c.md#raw_wait)

### afpc_dsi_send_data

```c
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size, const char *data, size_t data_len, int wait, unsigned char subcommand, void *other)
```

Defined at lines 881 to 892.

Send a DSI request and its data, and wait for its reply.

Parameters:
* `server`: server to send to
* `msg`: the header and parameters, whose length field the call sets to count the data too
* `size`: bytes of msg
* `data`: the data, sent as they are
* `data_len`: bytes of data
* `wait`: seconds to wait for the reply, as [send_frame()](dsi.c.md#send_frame) takes it
* `subcommand`: the AFP command
* `other`: destination of the reply's contents

Returns: what [send_frame()](dsi.c.md#send_frame) returns

Calls: [send_frame](dsi.c.md#send_frame)

Called by: [afp_setextattr](proto_attr.c.md#afp_setextattr), [send_write](proto_files.c.md#send_write)

Mentioned in the documentation of: [afp_setextattr](proto_attr.c.md#afp_setextattr), [afp_write](proto_files.c.md#afp_write), [afp_writeext](proto_files.c.md#afp_writeext), [send_write](proto_files.c.md#send_write)

### afpc_dsi_command_reply

```c
int afpc_dsi_command_reply(struct afp_server *server, unsigned short subcommand, void *other)
```

Defined at lines 902 to 919.

Hand a DSICommand reply to its AFP command's parser.

Parameters:
* `server`: the server, with the reply read so far
* `subcommand`: the AFP command the reply answers
* `other`: the request's caller data

Returns: the parser's result, or -1 for a short reply or no command

Calls: [afp_reply](proto_reply.c.md#afp_reply), [log_for_client](log.c.md#log_for_client)

### afpc_dsi_opensession_reply

```c
void afpc_dsi_opensession_reply(struct afp_server *server)
```

Defined at lines 936 to 985.

Read the session options of a DSIOpenSession reply.

Takes the server's request quantum, or DSI_DEFAULT_QUANTUM when it sends none, 0, or one above DSI_MAX_QUANTUM. Also takes the replay cache size when the server offers one.

Parameters:
* `server`: server whose receive buffer holds the reply

Calls: [log_for_client](log.c.md#log_for_client)

### parse_status_versions

```c
static int parse_status_versions(const char *p, const char *end, struct afp_server_status *status)
```

Defined at lines 995 to 1025.

Read the AFP versions of a status reply.

Parameters:
* `p`: the count byte of the list
* `end`: the end of the reply
* `status`: receives the versions this library knows

Returns: 0, or -EPROTO when the list runs past the reply

Calls: [copy_from_pascal](utils.c.md#copy_from_pascal)

Called by: [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status)

### parse_status_uams

```c
static int parse_status_uams(const char *p, const char *end, struct afp_server_status *status)
```

Defined at lines 1035 to 1058.

Read the UAM names of a status reply.

Parameters:
* `p`: the count byte of the list
* `end`: the end of the reply
* `status`: receives the UAMs as a bitmap

Returns: 0, or -EPROTO when the list runs past the reply

Calls: [copy_from_pascal](utils.c.md#copy_from_pascal), [uam_string_to_bitmap](uams_def.c.md#uam_string_to_bitmap)

Called by: [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status)

### pascal_within

```c
static int pascal_within(const char *data, size_t size, size_t offset)
```

Defined at lines 1068 to 1072.

Test whether a Pascal string at an offset lies within a block.

Parameters:
* `data`: the block
* `size`: bytes of the block
* `offset`: the string's offset in the block

Returns: 1 when its length byte and its bytes lie within the block

Called by: [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status)

### afpc_dsi_parse_status

```c
int afpc_dsi_parse_status(const char *buf, size_t len, struct afp_server_status *status)
```

Defined at lines 1086 to 1218.

Read an FPGetSrvrInfo reply into status.

Every server sends the signature's offset whatever kSrvrSig says; afpd sends all four offsets whatever its flags, other servers those flagged.

Parameters:
* `buf`: the reply, DSI header first
* `len`: bytes of buf
* `status`: the server's names, type, versions, UAMs, flags, signature and icon

Returns: 0, or -EPROTO for a reply cut short or pointing past its end

Calls: [convert_mac_roman_to_utf8](codepage.c.md#convert_mac_roman_to_utf8), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [copy_from_pascal](utils.c.md#copy_from_pascal), [parse_status_uams](dsi.c.md#parse_status_uams), [parse_status_versions](dsi.c.md#parse_status_versions), [pascal_within](dsi.c.md#pascal_within)

Called by: [afpc_dsi_getstatus](dsi.c.md#afpc_dsi_getstatus)

### read_within

```c
static int read_within(int fd, char *buf, size_t len, const struct timespec *deadline)
```

Defined at lines 1235 to 1278.

Read exactly len bytes before a deadline.

Parameters:
* `fd`: the socket
* `buf`: receives the bytes
* `len`: bytes to read
* `deadline`: when the bytes are due, on CLOCK_MONOTONIC

Returns: 0, or a negative errno: -ETIMEDOUT when the deadline passes first, -EIO when the connection ends or fails

Called by: [afpc_dsi_getstatus](dsi.c.md#afpc_dsi_getstatus)

### afpc_dsi_getstatus

```c
int afpc_dsi_getstatus(int fd, struct afp_server_status *status)
```

Defined at lines 1290 to 1357.

Ask a connected server for its status and read the reply.

Parameters:
* `fd`: the connected socket
* `status`: what the server reports

Returns: 0, or a negative errno: -EIO for a connection that ends, -ETIMEDOUT for a server that does not answer in time, -EBUSY for a server at its connection cap, -EPROTO for a reply that is not a status, -ENOMEM for a reply that cannot be held

Calls: [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status), [read_within](dsi.c.md#read_within)

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_probe](afp.c.md#afp_server_probe)

### afpc_dsi_incoming_closesession

```c
void afpc_dsi_incoming_closesession(struct afp_server *server)
```

Defined at lines 1365 to 1371.

Treat the server's DSICloseSession as a transport loss.

Parameters:
* `server`: server that closed the session

Calls: [afp_server_token_ended](afp.c.md#afp_server_token_ended), [loop_disconnect](loop.c.md#loop_disconnect)

### afpc_dsi_incoming_tickle

```c
void afpc_dsi_incoming_tickle(struct afp_server *server)
```

Defined at lines 1378 to 1381.

Answer the server's tickle with one.

Parameters:
* `server`: server that sent the tickle

Calls: [afpc_dsi_tickle_unless_busy](dsi.c.md#afpc_dsi_tickle_unless_busy)

### afpc_dsi_incoming_attention

```c
void * afpc_dsi_incoming_attention(void *other)
```

Defined at lines 1395 to 1478.

Act on an attention the server sent, on a thread of its own.

Reads the server's message when the attention asks for it, and ends the connection for a shutdown notice, unless a connect has replaced the connection that carried it.

Parameters:
* `other`: the attention's context, which the call frees with its reference to the server

Returns: NULL

Calls: [afp_getsrvrmsg](proto_server.c.md#afp_getsrvrmsg), [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [afp_server_release](afp.c.md#afp_server_release), [log_for_client](log.c.md#log_for_client), [loop_disconnect](loop.c.md#loop_disconnect)

### afpc_dsi_find_request

```c
static struct dsi_request * afpc_dsi_find_request(struct afp_server *server, unsigned short request_id, unsigned int generation, unsigned char command)
```

Defined at lines 1495 to 1515.

Find the queued request a reply answers, and hold it.

A reconnect to a server without a replay cache restarts the IDs, so a request of the replaced connection can carry a later request's; a reply answers a request of its own connection and DSI command. Its sender's call waits until [afpc_dsi_release_request()](dsi.c.md#afpc_dsi_release_request) lets it go.

Parameters:
* `server`: server whose queue to search
* `request_id`: the reply's request ID
* `generation`: the generation of the reply's connection
* `command`: the reply's DSI command

Returns: the request, or NULL when none waits for the reply

Called by: [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame)

Mentioned in the documentation of: [afpc_dsi_release_request](dsi.c.md#afpc_dsi_release_request)

### afpc_dsi_release_request

```c
static void afpc_dsi_release_request(struct afp_server *server, struct dsi_request *request)
```

Defined at lines 1523 to 1530.

Let a request [afpc_dsi_find_request()](dsi.c.md#afpc_dsi_find_request) holds go to its sender.

Parameters:
* `server`: server whose queue holds the request
* `request`: the request, which the call no longer touches

Called by: [afpc_dsi_recv](dsi.c.md#afpc_dsi_recv)

Mentioned in the documentation of: [afpc_dsi_find_request](dsi.c.md#afpc_dsi_find_request)

### afpc_dsi_read

```c
static ssize_t afpc_dsi_read(struct afp_server *server, int fd, unsigned int generation, void *buf, size_t len)
```

Defined at lines 1552 to 1567.

Take the bytes that wait on the connection a receive began on.

The read never waits: a socket reports readable below its mark once its buffer fills, and a read waiting there for the mark is not woken by the fewer bytes it lacks, which would hold the loop thread. Bytes read after a connect has replaced the connection belong to no stream this side still follows.

Parameters:
* `server`: server whose stream to read
* `fd`: the connection's descriptor
* `generation`: the connection's generation
* `buf`: receives the bytes
* `len`: bytes to read at most

Returns: what recv() returns, or DSI_READ_NONE

Calls: [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation)

Called by: [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame)

### afpc_dsi_await

```c
static int afpc_dsi_await(struct afp_server *server, int fd, uint64_t took)
```

Defined at lines 1594 to 1648.

Have the socket report readable once the bytes the next pass needs are there.

A pass for each segment of a payload costs the loop thread a wakeup and a read. With part of a payload taken, the socket holds back for the rest: at most DSI_RX_BATCH, so the loop takes a long payload while it arrives, and at most half the receive buffer, which the peer's window always admits. Between frames, and after a pass that took two batches, whose bytes arrive faster than the loop takes them, it reports the first byte. A socket that refuses a mark, as Solaris 11's does, is asked once per connection. Refused while it holds back for more than a byte, it must report the first byte again, or a shorter frame would never wake the loop.

Parameters:
* `server`: server whose receive state names the bytes awaited
* `fd`: the connection's descriptor
* `took`: bytes the pass took

Returns: 0, or -1 where the socket holds back for more than a byte and refuses one byte

Called by: [afpc_dsi_recv](dsi.c.md#afpc_dsi_recv)

### afpc_dsi_command_is_defined

```c
static int afpc_dsi_command_is_defined(uint8_t command)
```

Defined at lines 1656 to 1671.

Whether a DSI command byte names a command DSI defines.

Parameters:
* `command`: the header's command byte

Returns: 1 for a defined command, 0 for another

Called by: [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame)

### afpc_dsi_recv_frame

```c
static int afpc_dsi_recv_frame(struct afp_server *server, int fd, unsigned int generation, struct dsi_request **found)
```

Defined at lines 1682 to 2153.

Read the next piece of the stream, and serve a frame it completes.

Parameters:
* `server`: server whose stream to read
* `fd`: the connection's descriptor
* `generation`: the connection's generation
* `found`: receives the request the call holds, or NULL

Returns: 0, or -1 for a stream that has ended or lost its framing

Calls: [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [afpc_dsi_command_is_defined](dsi.c.md#afpc_dsi_command_is_defined), [afpc_dsi_find_request](dsi.c.md#afpc_dsi_find_request), [afpc_dsi_read](dsi.c.md#afpc_dsi_read), [log_for_client](log.c.md#log_for_client)

Called by: [afpc_dsi_recv](dsi.c.md#afpc_dsi_recv)

### afpc_dsi_recv

```c
int afpc_dsi_recv(struct afp_server *server)
```

Defined at lines 2169 to 2207.

Read the next piece of a server's stream, as the loop thread does.

The receive state describes the stream of one connection, and a new connection starts it afresh. The descriptor and generation are read together, so a connect that has taken the descriptor or replaced the connection meanwhile leaves the call nothing to read, as does a disconnect that has taken it. The pass never waits for bytes, and leaves the socket holding back for those the next pass needs.

Parameters:
* `server`: server whose descriptor is ready

Returns: 0, or -1 for a stream that has ended or lost its framing, or whose socket would hold back its next frame

Calls: [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [afpc_dsi_await](dsi.c.md#afpc_dsi_await), [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame), [afpc_dsi_release_request](dsi.c.md#afpc_dsi_release_request)

Called by: [process_server_fds](loop.c.md#process_server_fds)

# Types

### struct dsi_attention_context

Defined at line 67.
* `struct afp_server * server`
* `unsigned int connection_generation`
* `char packet`

### struct dsi_frame

A frame's bytes: the head, then data from the caller's buffer.

Defined at line 51.
* `char * head`: the DSI header and the command's parameters
* `size_t head_len`: bytes of head
* `const char * data`: the data, or NULL
* `size_t data_len`: bytes of data

# Macros

* Undocumented: `AFP_STATUS_MAX_LEN`, `AFP_STATUS_WAIT`, `DSI_DEFAULT_QUANTUM`, `DSI_MAX_QUANTUM`, `DSI_READ_NONE`, `DSI_RX_BATCH`

# File-scope variables

`fork_unsent`, `tied_server`, `tied_session`
