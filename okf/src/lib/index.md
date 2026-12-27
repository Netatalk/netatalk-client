# src/lib

* [afp.c](afp.c.md) - Servers and volumes: connecting, attaching, detaching, server list.
* [afp_internal.h](afp_internal.h.md) - libafpclient's internal servers, volumes, forks, and their calls
* [afp_protocol.h](afp_protocol.h.md) - AFP constants: commands, parameter bitmaps, and result codes.
* [afp_replies.h](afp_replies.h.md) - The parsers of AFP replies, and the call that picks one.
* [afp_url.c](afp_url.c.md) - AFP URLs: their parsing and their defaults.
* [client.c](client.c.md) - A front end's callbacks: their registration and the defaults.
* [client.h](client.h.md) - A front end's callbacks, the log calls and the loop's wake-up call.
* [codepage.c](codepage.c.md) - Name conversion between client UTF-8 and the AFP name encodings.
* [codepage.h](codepage.h.md) - Conversions of names and paths between UNIX and a volume's forms.
* [compat.h](compat.h.md) - What a platform's libc or compiler may lack, and its stand-ins.
* [connect.c](connect.c.md) - Address lookup and the full connection of a server, through login.
* [debug.c](debug.c.md) - The names of the AFP commands.
* [did.c](did.c.md) - The directory cache: objects and absences by directory and name.
* [did.h](did.h.md) - The directory cache: identities, attributes and absences by name.
* [dsi.c](dsi.c.md) - DSI framing, the request queue and reply dispatch of a session.
* [dsi.h](dsi.h.md) - DSI requests and reply waits of a session.
* [dsi_protocol.h](dsi_protocol.h.md) - DSI's commands, flags, options and results, and its frame header.
* [explicit_bzero.c](explicit_bzero.c.md) - explicit_bzero() for a libc with neither it nor memset_explicit()
* [forklist.c](forklist.c.md) - A volume's list of open forks, and the flushes and checks it serves.
* [forklist.h](forklist.h.md) - Recording and searching a volume's open forks.
* [identify.c](identify.c.md) - Server type and version from the machine type, and behavior predicates.
* [listing.c](listing.c.md) - Directory listings: the records, their name pool and the stat form.
* [log.c](log.c.md) - Log calls that hand the client's logger trimmed, escaped messages.
* [loop.c](loop.c.md) - The event loop: the servers' and clients' descriptors and signals.
* [lowlevel.c](lowlevel.c.md) - Requests on a name in a directory or on an open data or resource fork.
* [lowlevel.h](lowlevel.h.md) - The low level's AFP calls on a name in its directory or an open fork.
* [mac_roman.h](mac_roman.h.md) - Mac Roman character mapping tables.
* [map_def.c](map_def.c.md) - The names of the ID mappings.
* [mapping.h](mapping.h.md) - The ID mappings of a volume, and their names.
* [midlevel.c](midlevel.c.md) - POSIX file operations on a volume, carried out with AFP requests.
* [midlevel.h](midlevel.h.md) - POSIX file operations on a volume, for the FUSE and afpsld front ends.
* [path.c](path.c.md) - Path storage of the public interface: set, copy, join and validation.
* [proto_attr.c](proto_attr.c.md) - FPListExtAttrs, FPGetExtAttr, FPSetExtAttr and FPRemoveExtAttr.
* [proto_desktop.c](proto_desktop.c.md) - AFP Desktop database requests and the parsing of their replies.
* [proto_directory.c](proto_directory.c.md) - AFP requests that create a directory, move, rename, exchange or enumerate, and the parsers of the replies that carry data.
* [proto_files.c](proto_files.c.md) - AFP file and parameter requests, reads, writes and copies, and the parsers of the replies that carry data.
* [proto_fork.c](proto_fork.c.md) - AFP fork requests and the parsing of their replies.
* [proto_login.c](proto_login.c.md) - FPLogin, FPLoginExt, FPLoginCont, FPLogout and FPChangePassword.
* [proto_login.h](proto_login.h.md) - No functions or types.
* [proto_map.c](proto_map.c.md) - FPGetUserInfo, FPMapID and FPMapName: user and group IDs and names.
* [proto_reply.c](proto_reply.c.md) - The table that gives a reply to its AFP command's parser.
* [proto_replyblock.c](proto_replyblock.c.md) - The parser of the file and directory parameters a reply carries.
* [proto_server.c](proto_server.c.md) - AFP server parameter, message, and sleep requests, and their replies.
* [proto_session.c](proto_session.c.md) - A session token's requests, FPGetSessionToken and FPDisconnectOldSession.
* [proto_volume.c](proto_volume.c.md) - AFP volume requests: opening and closing volumes, volume parameters.
* [resource.c](resource.c.md) - The .AppleDouble pseudo-files that expose a file's metadata.
* [resource.h](resource.h.md) - The .AppleDouble view: the kinds of its entries and its operations.
* [server.c](server.c.md) - The steps of a connection after the socket: session, version, login.
* [status.c](status.c.md) - The status text of a server, its session, and its attached volumes.
* [transport.c](transport.c.md) - The public transport: one AFP session that library consumers drive.
* [uam_registry.h](uam_registry.h.md) - The UAM bits, their names, and the libgcrypt version five of them need.
* [uams.c](uams.c.md) - The client's UAMs: their registry, names, logins and password changes.
* [uams.h](uams.h.md) - The login methods' entry points and shared vectors, and the registry's login and password change calls.
* [uams_clrtxt.c](uams_clrtxt.c.md) - The Cleartxt Passwrd UAM.
* [uams_def.c](uams_def.c.md) - The names of the UAMs: text to bitmap, bitmap to text, short forms.
* [uams_dhx.c](uams_dhx.c.md) - The DHCAST128 UAM.
* [uams_dhx2.c](uams_dhx2.c.md) - The DHX2 UAM.
* [uams_randnum.c](uams_randnum.c.md) - The Randnum Exchange and 2-Way Randnum Exchange UAMs.
* [uams_srp.c](uams_srp.c.md) - The SRP UAM.
* [unicode.c](unicode.c.md) - UTF-8 and UCS-2 strings: conversion, composition and decomposition.
* [unicode.h](unicode.h.md) - UTF-8 and UCS-2 conversion, composition and decomposition calls.
* [users.c](users.c.md) - How a volume maps the server's user and group IDs to the client's.
* [users.h](users.h.md) - A volume's ID mapping: its detection and its translation of IDs.
* [utils.c](utils.c.md) - String, path and log level helpers.
* [utils.h](utils.h.md) - String, path and log level helpers.
* [xattr.h](xattr.h.md) - Extended attribute names, limits and the record a request fills.
