---
type: C Header File
title: "lib/xattr.h"
description: "Extended attribute names, limits and the record a request fills."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/xattr.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* System headers: `errno.h`, `string.h`

# Included by

* [daemon/metadata.c](../daemon/metadata.c.md)
* [fuse/fuse_fs.c](../fuse/fuse_fs.c.md)
* [lib/afp_internal.h](afp_internal.h.md)
* [lib/midlevel.c](midlevel.c.md)

# Functions

### afp_xattr_strip_user_prefix

```c
static const char * afp_xattr_strip_user_prefix(const char *name)
```

Defined at lines 44 to 63.

Called by: [metadata_name_filtered](../daemon/metadata.c.md#metadata_name_filtered), [normalize_xattr_name](midlevel.c.md#normalize_xattr_name), [normalized_xattr_name_for_compare](midlevel.c.md#normalized_xattr_name_for_compare), [sys_get](../daemon/metadata.c.md#sys_get), [sys_remove](../daemon/metadata.c.md#sys_remove), [sys_set](../daemon/metadata.c.md#sys_set), [transfer_name_special](../daemon/metadata.c.md#transfer_name_special)

# Types

### struct afp_extattr_info

Defined at line 65.
* `unsigned int maxsize`
* `unsigned int size`
* `unsigned int copied`
* `char data`

# Macros

* Undocumented: `AFP_EXTATTR_DATA_MAX`, `AFP_EXTATTR_LIST_MAX`, `AFP_XATTR_FINDERINFO`, `AFP_XATTR_NAME_MAX`, `AFP_XATTR_RESOURCEFORK`, `AFP_XATTR_USER_PREFIX`, `AFP_XATTR_USER_PREFIX_LEN`, `ENOATTR`, `ENODATA`, `IS_INTERNAL_SERVER_XATTR`, `NETATALK_XATTR_META`, `NETATALK_XATTR_META_LEN`
