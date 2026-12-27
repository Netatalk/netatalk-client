---
type: C Header File
title: "include/netatalk-client/types.h"
description: "The public types: URLs, paths, and server, volume and file records."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/include/netatalk-client/types.h"
tags: ["include/netatalk-client"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [include/netatalk-client](../netatalk-client.md) subsystem. Built from the commit recorded in [build](../../../build.md).

# Includes

* System headers: `stddef.h`, `stdint.h`

# Included by

* [fuse/fuse_ipc.h](../../fuse/fuse_ipc.h.md)
* [include/netatalk-client/afpsl.h](afpsl.h.md)
* [include/netatalk-client/path.h](path.h.md)
* [include/netatalk-client/url.h](url.h.md)
* [lib/afp_internal.h](../../lib/afp_internal.h.md)
* [lib/afp_protocol.h](../../lib/afp_protocol.h.md)

# Types

### struct afpc_file_info

Defined at line 90.
* `char name`
* `int64_t creation_date`
* `int64_t modification_date`
* `struct afpc_unix_privileges unixprivs`
* `unsigned long long size`

### struct afpc_path

Defined at line 39.
* `char * data`
* `size_t len`

### struct afpc_server_info

Defined at line 72.
* `char server_name_printable`
* `char machine_type`
* `char icon`
* `char signature`
* `unsigned char versions`
* `unsigned int supported_uams`
* `unsigned short flags`
* `enum afpc_server_type server_type`

### struct afpc_unix_privileges

Defined at line 83.
* `uint32_t uid`
* `uint32_t gid`
* `uint32_t permissions`
* `uint32_t ua_permissions`

### struct afpc_url

Defined at line 49.
* `enum afpc_network_transport protocol`
* `char username`
* `char uamname`
* `char password`
* `char servername`
* `int port`
* `char volumename`
* `struct afpc_path path`
* `int requested_version`
* `char zone`
* `char volpassword`

### struct afpc_volume_info

Defined at line 98.
* `char volume_name_printable`
* `char flags`

# Typedefs and enums

* `typedef struct afpc_server_handle * afpc_server_t`
* `typedef struct afpc_volume_handle * afpc_volume_t`
* `enum afpc_network_transport`: `AFPC_TRANSPORT_TCPIP`, `AFPC_TRANSPORT_APPLETALK`
* `enum afpc_server_type`: `AFPC_SERVER_TYPE_UNKNOWN`, `AFPC_SERVER_TYPE_NETATALK`, `AFPC_SERVER_TYPE_AIRPORT`, `AFPC_SERVER_TYPE_MACINTOSH`, `AFPC_SERVER_TYPE_TIMECAPSULE`, `AFPC_SERVER_TYPE_WINDOWS`

# Macros

* Undocumented: `AFPC_MACHINE_TYPE_LEN`, `AFPC_MAX_NAME_BYTES`, `AFPC_MAX_PASSWORD_LEN`, `AFPC_MAX_USERNAME_BYTES`, `AFPC_MAX_USERNAME_CHARS`, `AFPC_MAX_USERNAME_LEN`, `AFPC_MAX_UTF8_PATH_BYTES`, `AFPC_MAX_UTF8_PATH_STORAGE`, `AFPC_MAX_VERSIONS`, `AFPC_SERVER_ICON_LEN`, `AFPC_SERVER_NAME_UTF8_LEN`, `AFPC_SIGNATURE_LEN`, `AFPC_VOLUME_NAME_UTF8_LEN`, `AFPC_ZONE_LEN`
