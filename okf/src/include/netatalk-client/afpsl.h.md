---
type: C Header File
title: "include/netatalk-client/afpsl.h"
description: "libafpsl's public API: its calls to afpsld and its local helpers"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/include/netatalk-client/afpsl.h"
tags: ["include/netatalk-client"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [include/netatalk-client](../netatalk-client.md) subsystem. Built from the commit recorded in [build](../../../build.md).

# Includes

* [types.h](types.h.md)
* [url.h](url.h.md)
* System headers: `errno.h`, `stddef.h`, `sys/stat.h`, `sys/statvfs.h`, `sys/types.h`, `syslog.h`, `utime.h`

# Included by

* [cmdline/cmdline_afp.c](../../cmdline/cmdline_afp.c.md)
* [control/afpc.c](../../control/afpc.c.md)
* [control/controller_sl.c](../../control/controller_sl.c.md)
* [daemon/metadata.c](../../daemon/metadata.c.md)
* [daemon/metadata.h](../../daemon/metadata.h.md)
* [daemon/stateless.c](../../daemon/stateless.c.md)
* [daemon/stateless_ipc.h](../../daemon/stateless_ipc.h.md)

# Types

### struct afp_sl_desktop_appl

Defined at line 54.
* `uint16_t file_bitmap`
* `uint32_t tag`
* `uint32_t directory_id`
* `uint32_t file_id`
* `int64_t creation_date`
* `int64_t modification_date`
* `uint64_t data_fork_size`
* `uint64_t resource_fork_size`
* `char pathname`

### struct afp_sl_desktop_icon_info

Defined at line 47.
* `uint32_t tag`
* `uint32_t type`
* `uint16_t size`
* `uint8_t icon_type`

# Typedefs and enums

* `typedef void(* afp_sl_log_callback`
* `enum afp_metadata_mode`: `AFP_METADATA_AUTO`, `AFP_METADATA_NETATALK`, `AFP_METADATA_XATTR`, `AFP_METADATA_MACOS`, `AFP_METADATA_NONE`
* `enum afp_metadata_warning`: `AFP_METADATA_WARNING_NONE`, `AFP_METADATA_WARNING_UNSUPPORTED`, `AFP_METADATA_WARNING_VALUE_TOO_LARGE`, `AFP_METADATA_WARNING_LIST_TOO_LARGE`
* `enum afp_sl_attach_status`: `AFP_SL_ATTACH_STATUS_NONE`, `AFP_SL_ATTACH_STATUS_PASSWORD_REQUIRED`
* `enum afp_sl_copy_flag`: `AFP_SL_COPY_NEW_TARGET`
* `enum afp_sl_password_change_status`: `AFP_SL_PASSWORD_CHANGE_STATUS_NONE`, `AFP_SL_PASSWORD_CHANGE_STATUS_ACCESS_DENIED`, `AFP_SL_PASSWORD_CHANGE_STATUS_INCORRECT_OLD_PASSWORD`, `AFP_SL_PASSWORD_CHANGE_STATUS_UNSUPPORTED_AUTHENTICATION`, `AFP_SL_PASSWORD_CHANGE_STATUS_UNCHANGED`, `AFP_SL_PASSWORD_CHANGE_STATUS_TOO_SHORT`, `AFP_SL_PASSWORD_CHANGE_STATUS_EXPIRED`, `AFP_SL_PASSWORD_CHANGE_STATUS_POLICY_VIOLATION`, `AFP_SL_PASSWORD_CHANGE_STATUS_INVALID_PARAMETER`
* `enum afp_sl_recovery_action`: `AFP_SL_RECOVERY_NONE`, `AFP_SL_RECOVERY_RECONNECT`, `AFP_SL_RECOVERY_REATTACH`
* `enum afp_sl_uam`: `AFP_SL_UAM_NO_USER_AUTH`, `AFP_SL_UAM_CLEARTEXT`, `AFP_SL_UAM_RANDNUM`, `AFP_SL_UAM_TWO_WAY_RANDNUM`, `AFP_SL_UAM_DHCAST128`, `AFP_SL_UAM_KERBEROS`, `AFP_SL_UAM_DHX2`, `AFP_SL_UAM_RECONNECT`, `AFP_SL_UAM_SRP`
* `enum afp_sl_volume_option`: `AFP_SL_VOLUME_NO_LOCKING`, `AFP_SL_VOLUME_DENY_WRITE`
* `enum afp_sl_xattr_flags`: `AFP_SL_XATTR_CREATE`, `AFP_SL_XATTR_REPLACE`

# Macros

* Undocumented: `AFP_SL_DESKTOP_COMMENT_AFP2_MAX`, `AFP_SL_DESKTOP_COMMENT_MAX`, `AFP_SL_DESKTOP_COMMENT_MISSING`, `AFP_SL_DESKTOP_ICON_MAX`, `AFP_SL_METADATA_CHUNK`, `AFP_SL_XATTR_LIST_MAX`
