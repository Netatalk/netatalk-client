---
type: C Source File
title: "lib/proto_replyblock.c"
description: "The parser of the file and directory parameters a reply carries."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/proto_replyblock.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_replies.h](afp_replies.h.md)
* [codepage.h](codepage.h.md)
* [utils.h](utils.h.md)
* System headers: `string.h`

# Functions

### need_bytes

```c
static int need_bytes(const char *p, const char *end, size_t len)
```

Defined at lines 37 to 40.

Whether a block holds len more bytes at p.

Parameters:
* `p`: the read position
* `end`: the block's end
* `len`: bytes wanted

Returns: 1 when they fit, 0 otherwise

Called by: [locate_afpname](proto_replyblock.c.md#locate_afpname), [locate_pascal](proto_replyblock.c.md#locate_pascal), [parse_date](proto_replyblock.c.md#parse_date), [parse_reply_block](proto_replyblock.c.md#parse_reply_block), [parse_u16](proto_replyblock.c.md#parse_u16), [parse_u32](proto_replyblock.c.md#parse_u32), [parse_u64](proto_replyblock.c.md#parse_u64), [skip_bytes](proto_replyblock.c.md#skip_bytes)

### locate_pascal

```c
static int locate_pascal(const char *base, size_t size, unsigned int offset, const char **src, size_t *len)
```

Defined at lines 52 to 69.

Locate a Pascal string in a parameter block.

Parameters:
* `base`: the block
* `size`: bytes of the block
* `offset`: offset of the string's length byte in the block
* `src`: receives the string's first byte
* `len`: receives its length

Returns: 0, or -1 for a string that runs past the block

Calls: [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### locate_afpname

```c
static int locate_afpname(const char *base, size_t size, unsigned int offset, const char **src, size_t *len)
```

Defined at lines 84 to 103.

Locate an AFP name in a parameter block.

The name's block is a four-byte text encoding hint, a two-byte length and the bytes.

Parameters:
* `base`: the block
* `size`: bytes of the block
* `offset`: offset of the name's block in the block
* `src`: receives the name's first byte
* `len`: receives its length

Returns: 0, or -1 for a name that runs past the block

Calls: [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### store_name

```c
static int store_name(char encoding, const char *src, size_t len, char *name, size_t name_len)
```

Defined at lines 116 to 124.

Convert a located name into the caller's buffer.

Parameters:
* `encoding`: kFPLongName or kFPUTF8Name, by the bit that named the name
* `src`: the name's wire bytes
* `len`: bytes of src
* `name`: receives the UNIX form, or NULL to skip the name
* `name_len`: capacity of name

Returns: 0, or -1 for a name the buffer does not hold

Calls: [convert_name_to_unix](codepage.c.md#convert_name_to_unix)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### parse_date

```c
static int parse_date(const struct afp_server *server, const char **p, const char *end, uint32_t bit, int64_t *ns, uint32_t *valid)
```

Defined at lines 137 to 156.

Parse a date parameter.

Parameters:
* `server`: server of the session, for its time offset
* `p`: the parameter, advanced past it
* `end`: end of the block
* `bit`: the date's bitmap bit
* `ns`: receives the date, unless it is the unset sentinel
* `valid`: gets bit for a date that is set

Returns: 0, or -1 for a block too short for the date

Calls: [afp_date_to_unix](proto_server.c.md#afp_date_to_unix), [afp_ns_from_sec](afp_internal.h.md#afp_ns_from_sec), [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### parse_u16

```c
static int parse_u16(const char **p, const char *end, uint32_t bit, uint16_t *value, uint32_t *valid)
```

Defined at lines 168 to 182.

Parse a 16-bit parameter.

Parameters:
* `p`: the parameter, advanced past it
* `end`: end of the block
* `bit`: the parameter's bitmap bit
* `value`: receives the parameter
* `valid`: gets bit

Returns: 0, or -1 for a block too short for the parameter

Calls: [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### parse_u32

```c
static int parse_u32(const char **p, const char *end, uint32_t bit, uint32_t *value, uint32_t *valid)
```

Defined at lines 194 to 208.

Parse a 32-bit parameter.

Parameters:
* `p`: the parameter, advanced past it
* `end`: end of the block
* `bit`: the parameter's bitmap bit
* `value`: receives the parameter
* `valid`: gets bit

Returns: 0, or -1 for a block too short for the parameter

Calls: [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### parse_u64

```c
static int parse_u64(const char **p, const char *end, uint32_t bit, uint64_t *value, uint32_t *valid)
```

Defined at lines 220 to 234.

Parse a 64-bit parameter.

Parameters:
* `p`: the parameter, advanced past it
* `end`: end of the block
* `bit`: the parameter's bitmap bit
* `value`: receives the parameter
* `valid`: gets bit

Returns: 0, or -1 for a block too short for the parameter

Calls: [need_bytes](proto_replyblock.c.md#need_bytes), [ntoh64](utils.h.md#ntoh64)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### skip_bytes

```c
static int skip_bytes(const char **p, const char *end, size_t len)
```

Defined at lines 244 to 252.

Skip a parameter the record does not carry.

Parameters:
* `p`: the parameter, advanced past it
* `end`: end of the block
* `len`: the parameter's bytes

Returns: 0, or -1 for a block too short for the parameter

Calls: [need_bytes](proto_replyblock.c.md#need_bytes)

Called by: [parse_reply_block](proto_replyblock.c.md#parse_reply_block)

### parse_reply_block

```c
int parse_reply_block(struct afp_server *server, const char *buf, size_t size, unsigned char isdir, unsigned int filebitmap, unsigned int dirbitmap, struct afp_dirent *e, char *name, size_t name_len)
```

Defined at lines 274 to 437. Declared in [lib/afp_replies.h](afp_replies.h.md).

Parse a reply's parameter block into a record.

Each stored member sets its bit in valid; a name converts to the UNIX form into the caller's buffer, the UTF-8 name winning over the long name.

Parameters:
* `server`: server of the session, for its time offset
* `buf`: the parameter block
* `size`: bytes of buf
* `isdir`: nonzero for a directory's parameters, as afpd's 0x80, 0 for a file's
* `filebitmap`: the file bitmap of the request
* `dirbitmap`: the directory bitmap of the request
* `e`: receives the parameters, cleared first
* `name`: receives the name, empty when the block carries none, or NULL to skip it
* `name_len`: capacity of name

Returns: 0, or -1 for a block too short for its bitmap or a name the buffer does not hold

Calls: [locate_afpname](proto_replyblock.c.md#locate_afpname), [locate_pascal](proto_replyblock.c.md#locate_pascal), [need_bytes](proto_replyblock.c.md#need_bytes), [parse_date](proto_replyblock.c.md#parse_date), [parse_u16](proto_replyblock.c.md#parse_u16), [parse_u32](proto_replyblock.c.md#parse_u32), [parse_u64](proto_replyblock.c.md#parse_u64), [skip_bytes](proto_replyblock.c.md#skip_bytes), [store_name](proto_replyblock.c.md#store_name)

Called by: [afp_getappl_reply](proto_desktop.c.md#afp_getappl_reply), [afp_getfiledirparms_reply](proto_files.c.md#afp_getfiledirparms_reply), [afp_openfork_reply](proto_fork.c.md#afp_openfork_reply), [enumerate_reply](proto_directory.c.md#enumerate_reply)
