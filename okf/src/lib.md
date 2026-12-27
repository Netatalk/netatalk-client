---
type: Subsystem
title: "lib"
description: "66 files, 586 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/lib"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

# Files

* [lib/afp.c](lib/afp.c.md): Servers and volumes: connecting, attaching, detaching, server list.
* [lib/afp_internal.h](lib/afp_internal.h.md): libafpclient's internal servers, volumes, forks, and their calls
* [lib/afp_protocol.h](lib/afp_protocol.h.md): AFP constants: commands, parameter bitmaps, and result codes.
* [lib/afp_replies.h](lib/afp_replies.h.md): The parsers of AFP replies, and the call that picks one.
* [lib/afp_url.c](lib/afp_url.c.md): AFP URLs: their parsing and their defaults.
* [lib/client.c](lib/client.c.md): A front end's callbacks: their registration and the defaults.
* [lib/client.h](lib/client.h.md): A front end's callbacks, the log calls and the loop's wake-up call.
* [lib/codepage.c](lib/codepage.c.md): Name conversion between client UTF-8 and the AFP name encodings.
* [lib/codepage.h](lib/codepage.h.md): Conversions of names and paths between UNIX and a volume's forms.
* [lib/compat.h](lib/compat.h.md): What a platform's libc or compiler may lack, and its stand-ins.
* [lib/connect.c](lib/connect.c.md): Address lookup and the full connection of a server, through login.
* [lib/debug.c](lib/debug.c.md): The names of the AFP commands.
* [lib/did.c](lib/did.c.md): The directory cache: objects and absences by directory and name.
* [lib/did.h](lib/did.h.md): The directory cache: identities, attributes and absences by name.
* [lib/dsi.c](lib/dsi.c.md): DSI framing, the request queue and reply dispatch of a session.
* [lib/dsi.h](lib/dsi.h.md): DSI requests and reply waits of a session.
* [lib/dsi_protocol.h](lib/dsi_protocol.h.md): DSI's commands, flags, options and results, and its frame header.
* [lib/explicit_bzero.c](lib/explicit_bzero.c.md): explicit_bzero() for a libc with neither it nor memset_explicit()
* [lib/forklist.c](lib/forklist.c.md): A volume's list of open forks, and the flushes and checks it serves.
* [lib/forklist.h](lib/forklist.h.md): Recording and searching a volume's open forks.
* [lib/identify.c](lib/identify.c.md): Server type and version from the machine type, and behavior predicates.
* [lib/listing.c](lib/listing.c.md): Directory listings: the records, their name pool and the stat form.
* [lib/log.c](lib/log.c.md): Log calls that hand the client's logger trimmed, escaped messages.
* [lib/loop.c](lib/loop.c.md): The event loop: the servers' and clients' descriptors and signals.
* [lib/lowlevel.c](lib/lowlevel.c.md): Requests on a name in a directory or on an open data or resource fork.
* [lib/lowlevel.h](lib/lowlevel.h.md): The low level's AFP calls on a name in its directory or an open fork.
* [lib/mac_roman.h](lib/mac_roman.h.md): Mac Roman character mapping tables.
* [lib/map_def.c](lib/map_def.c.md): The names of the ID mappings.
* [lib/mapping.h](lib/mapping.h.md): The ID mappings of a volume, and their names.
* [lib/midlevel.c](lib/midlevel.c.md): POSIX file operations on a volume, carried out with AFP requests.
* [lib/midlevel.h](lib/midlevel.h.md): POSIX file operations on a volume, for the FUSE and afpsld front ends.
* [lib/path.c](lib/path.c.md): Path storage of the public interface: set, copy, join and validation.
* [lib/proto_attr.c](lib/proto_attr.c.md): FPListExtAttrs, FPGetExtAttr, FPSetExtAttr and FPRemoveExtAttr.
* [lib/proto_desktop.c](lib/proto_desktop.c.md): AFP Desktop database requests and the parsing of their replies.
* [lib/proto_directory.c](lib/proto_directory.c.md): AFP requests that create a directory, move, rename, exchange or enumerate, and the parsers of the replies that carry data.
* [lib/proto_files.c](lib/proto_files.c.md): AFP file and parameter requests, reads, writes and copies, and the parsers of the replies that carry data.
* [lib/proto_fork.c](lib/proto_fork.c.md): AFP fork requests and the parsing of their replies.
* [lib/proto_login.c](lib/proto_login.c.md): FPLogin, FPLoginExt, FPLoginCont, FPLogout and FPChangePassword.
* [lib/proto_login.h](lib/proto_login.h.md): No functions or types.
* [lib/proto_map.c](lib/proto_map.c.md): FPGetUserInfo, FPMapID and FPMapName: user and group IDs and names.
* [lib/proto_reply.c](lib/proto_reply.c.md): The table that gives a reply to its AFP command's parser.
* [lib/proto_replyblock.c](lib/proto_replyblock.c.md): The parser of the file and directory parameters a reply carries.
* [lib/proto_server.c](lib/proto_server.c.md): AFP server parameter, message, and sleep requests, and their replies.
* [lib/proto_session.c](lib/proto_session.c.md): A session token's requests, FPGetSessionToken and FPDisconnectOldSession.
* [lib/proto_volume.c](lib/proto_volume.c.md): AFP volume requests: opening and closing volumes, volume parameters.
* [lib/resource.c](lib/resource.c.md): The .AppleDouble pseudo-files that expose a file's metadata.
* [lib/resource.h](lib/resource.h.md): The .AppleDouble view: the kinds of its entries and its operations.
* [lib/server.c](lib/server.c.md): The steps of a connection after the socket: session, version, login.
* [lib/status.c](lib/status.c.md): The status text of a server, its session, and its attached volumes.
* [lib/transport.c](lib/transport.c.md): The public transport: one AFP session that library consumers drive.
* [lib/uam_registry.h](lib/uam_registry.h.md): The UAM bits, their names, and the libgcrypt version five of them need.
* [lib/uams.c](lib/uams.c.md): The client's UAMs: their registry, names, logins and password changes.
* [lib/uams.h](lib/uams.h.md): The login methods' entry points and shared vectors, and the registry's login and password change calls.
* [lib/uams_clrtxt.c](lib/uams_clrtxt.c.md): The Cleartxt Passwrd UAM.
* [lib/uams_def.c](lib/uams_def.c.md): The names of the UAMs: text to bitmap, bitmap to text, short forms.
* [lib/uams_dhx.c](lib/uams_dhx.c.md): The DHCAST128 UAM.
* [lib/uams_dhx2.c](lib/uams_dhx2.c.md): The DHX2 UAM.
* [lib/uams_randnum.c](lib/uams_randnum.c.md): The Randnum Exchange and 2-Way Randnum Exchange UAMs.
* [lib/uams_srp.c](lib/uams_srp.c.md): The SRP UAM.
* [lib/unicode.c](lib/unicode.c.md): UTF-8 and UCS-2 strings: conversion, composition and decomposition.
* [lib/unicode.h](lib/unicode.h.md): UTF-8 and UCS-2 conversion, composition and decomposition calls.
* [lib/users.c](lib/users.c.md): How a volume maps the server's user and group IDs to the client's.
* [lib/users.h](lib/users.h.md): A volume's ID mapping: its detection and its translation of IDs.
* [lib/utils.c](lib/utils.c.md): String, path and log level helpers.
* [lib/utils.h](lib/utils.h.md): String, path and log level helpers.
* [lib/xattr.h](lib/xattr.h.md): Extended attribute names, limits and the record a request fills.

# Includes headers from

* [include/netatalk-client](include/netatalk-client.md): 5 includes

# Headers included by

* [daemon](daemon.md): 32 includes
* [fuse](fuse.md): 27 includes
* [cmdline](cmdline.md): 7 includes

# Called from

* [daemon](daemon.md): 214 calls
* [fuse](fuse.md): 169 calls
* [cmdline](cmdline.md): 25 calls

# Most called functions

* [log_for_client](lib/log.c.md#log_for_client): 139 callers
* [afpc_dsi_setup_header](lib/dsi.c.md#afpc_dsi_setup_header): 49 callers
* [afpc_dsi_send](lib/dsi.c.md#afpc_dsi_send): 45 callers
* [afp_server_release](lib/afp.c.md#afp_server_release): 39 callers
* [afp_volume_find_by_pointer_hold](lib/afp.c.md#afp_volume_find_by_pointer_hold): 21 callers
* [afp_validate_username](lib/utils.c.md#afp_validate_username): 19 callers
* [copy_path](lib/utils.c.md#copy_path): 19 callers
* [sizeof_path_header](lib/utils.c.md#sizeof_path_header): 19 callers
* [unixpath_to_afppath](lib/utils.c.md#unixpath_to_afppath): 19 callers
* [dir_cache_remove](lib/did.c.md#dir_cache_remove): 17 callers

# Functions without a static caller

No call, table or documentation edge reaches these functions in the scanned sources. Library entry points, functions called only from outside the scanned directories or from functions this build leaves out, callbacks set in a variable's initializer rather than in a table, and functions whose callers Doxygen missed appear here too.

[afp_mapname](lib/proto_map.c.md#afp_mapname), [afp_rename](lib/proto_directory.c.md#afp_rename), [afp_server_set_restart_hook](lib/afp.c.md#afp_server_set_restart_hook), [afp_volclose](lib/proto_volume.c.md#afp_volclose), [afpc_dsi_command_reply](lib/dsi.c.md#afpc_dsi_command_reply), [afpc_dsi_incoming_attention](lib/dsi.c.md#afpc_dsi_incoming_attention), [afpc_dsi_incoming_closesession](lib/dsi.c.md#afpc_dsi_incoming_closesession), [afpc_dsi_incoming_tickle](lib/dsi.c.md#afpc_dsi_incoming_tickle), [afpc_dsi_opensession_reply](lib/dsi.c.md#afpc_dsi_opensession_reply), [afpc_transport_attention_quantum](lib/transport.c.md#afpc_transport_attention_quantum), [afpc_transport_close](lib/transport.c.md#afpc_transport_close), [afpc_transport_connect](lib/transport.c.md#afpc_transport_connect), [afpc_transport_default_uams](lib/transport.c.md#afpc_transport_default_uams), [afpc_transport_get_server_parameters](lib/transport.c.md#afpc_transport_get_server_parameters), [afpc_transport_init](lib/transport.c.md#afpc_transport_init), [afpc_transport_raw_command](lib/transport.c.md#afpc_transport_raw_command), [afpc_transport_rx_quantum](lib/transport.c.md#afpc_transport_rx_quantum), [afpc_transport_socket](lib/transport.c.md#afpc_transport_socket), [afpc_transport_supported_uams](lib/transport.c.md#afpc_transport_supported_uams), [afpc_transport_tx_quantum](lib/transport.c.md#afpc_transport_tx_quantum), [afpc_transport_uam_mask](lib/transport.c.md#afpc_transport_uam_mask), [afpc_transport_uam_name](lib/transport.c.md#afpc_transport_uam_name), [afpc_transport_using_uam](lib/transport.c.md#afpc_transport_using_uam), [afpc_transport_using_version](lib/transport.c.md#afpc_transport_using_version), [appledouble_readlink](lib/resource.c.md#appledouble_readlink), [appledouble_rename](lib/resource.c.md#appledouble_rename), [copy_to_pascal_two](lib/utils.c.md#copy_to_pascal_two), [find_server_by_signature](lib/afp.c.md#find_server_by_signature), [ml_getattr_finderinfo](lib/midlevel.c.md#ml_getattr_finderinfo), [utf8_to_string](lib/utils.c.md#utf8_to_string)
