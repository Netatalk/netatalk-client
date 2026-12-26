---
type: C Source File
title: "lib/codepage.c"
description: "Name conversion between client UTF-8 and the AFP name encodings."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/codepage.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_protocol.h](afp_protocol.h.md)
* [mac_roman.h](mac_roman.h.md)
* [unicode.h](unicode.h.md)
* [utils.h](utils.h.md)
* System headers: `limits.h`, `stdio.h`, `stdlib.h`, `string.h`

# Functions

### contains_supplementary_utf8

```c
static int contains_supplementary_utf8(const char *src, size_t src_len)
```

Defined at lines 48 to 62.

Tell whether a UTF-8 string has a supplementary-plane character.

UCS-2 cannot hold one, so such a path passes verbatim, not decomposed.

Parameters:
* `src`: UTF-8 string
* `src_len`: bytes of src to examine

Returns: 1 when a four-byte sequence is present, else 0

Called by: [convert_path_to_afp](codepage.c.md#convert_path_to_afp), [copy_if_supplementary_utf8](codepage.c.md#copy_if_supplementary_utf8)

### utf8_is_ascii

```c
int utf8_is_ascii(const char *src, size_t src_len)
```

Defined at lines 71 to 80.

Tell whether a string is ASCII, the same in every name encoding.

Parameters:
* `src`: the string
* `src_len`: bytes of src to examine

Returns: 1 when every byte is below 0x80, else 0

Called by: [convert_name_to_unix](codepage.c.md#convert_name_to_unix), [convert_path_to_afp](codepage.c.md#convert_path_to_afp), [next_component](did.c.md#next_component)

### copy_identity

```c
static int copy_identity(const char *src, size_t src_len, char *dest, size_t dest_len)
```

Defined at lines 91 to 105.

Copy a string that converts to itself.

Parameters:
* `src`: the string
* `src_len`: bytes of src to copy
* `dest`: receives the string, or "" when it does not fit
* `dest_len`: capacity of dest

Returns: 0, or -1 when dest cannot hold src and its terminator

Called by: [convert_name_to_unix](codepage.c.md#convert_name_to_unix), [convert_path_to_afp](codepage.c.md#convert_path_to_afp), [copy_if_supplementary_utf8](codepage.c.md#copy_if_supplementary_utf8)

### copy_if_supplementary_utf8

```c
static int copy_if_supplementary_utf8(const char *src, size_t src_len, char *dest, size_t dest_len)
```

Defined at lines 117 to 129.

Copy a path with a supplementary-plane character verbatim.

Parameters:
* `src`: UTF-8 path
* `src_len`: bytes of src to examine
* `dest`: receives the copy
* `dest_len`: capacity of dest

Returns: 1 when copied, 0 when src has no such character, -1 when dest cannot hold it

Calls: [contains_supplementary_utf8](codepage.c.md#contains_supplementary_utf8), [copy_identity](codepage.c.md#copy_identity)

Called by: [convert_name_to_unix](codepage.c.md#convert_name_to_unix), [convert_path_to_afp](codepage.c.md#convert_path_to_afp)

### ucs2_buffer_get

```c
static char16 * ucs2_buffer_get(struct ucs2_buffer *buffer, size_t chars)
```

Defined at lines 147 to 157.

Take a UCS-2 buffer, on the stack when it fits.

Parameters:
* `buffer`: the holder, released with [ucs2_buffer_put()](codepage.c.md#ucs2_buffer_put)
* `chars`: characters to hold

Returns: the buffer, or NULL when the heap refuses it

Called by: [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec), [utf8_decodes_whole](codepage.c.md#utf8_decodes_whole)

Mentioned in the documentation of: [ucs2_buffer_put](codepage.c.md#ucs2_buffer_put)

### ucs2_buffer_put

```c
static void ucs2_buffer_put(struct ucs2_buffer *buffer)
```

Defined at lines 164 to 167.

Release a buffer [ucs2_buffer_get()](codepage.c.md#ucs2_buffer_get) took.

Parameters:
* `buffer`: the holder

Called by: [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec), [utf8_decodes_whole](codepage.c.md#utf8_decodes_whole)

Mentioned in the documentation of: [ucs2_buffer_get](codepage.c.md#ucs2_buffer_get)

### utf8_decodes_whole

```c
static int utf8_decodes_whole(const char *src, int src_len)
```

Defined at lines 176 to 198.

Tell whether a UTF-8 string decodes whole and unchanged.

Parameters:
* `src`: UTF-8 string
* `src_len`: bytes of src to decode

Returns: 1 when every byte decodes with no replacement, else 0

Calls: [UTF8toUCS2](unicode.c.md#utf8toucs2), [ucs2_buffer_get](codepage.c.md#ucs2_buffer_get), [ucs2_buffer_put](codepage.c.md#ucs2_buffer_put)

Called by: [convert_path_to_afp](codepage.c.md#convert_path_to_afp)

### convert_mac_roman_to_utf8

```c
int convert_mac_roman_to_utf8(const char *src, int src_len, char *dest, int dest_len)
```

Defined at lines 209 to 235.

Convert a Mac Roman string to UTF-8.

Parameters:
* `src`: Mac Roman string
* `src_len`: bytes of src to convert, 255 at most
* `dest`: receives the UTF-8 string
* `dest_len`: capacity of dest

Returns: 0, or -1 for an empty argument or a result dest cannot hold

Calls: [UCS2toUTF8](unicode.c.md#ucs2toutf8)

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_volopen_reply](proto_volume.c.md#afp_volopen_reply), [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status), [convert_name_to_unix](codepage.c.md#convert_name_to_unix)

Uses file-scope variables: `mac_roman_2uni` in [lib/mac_roman.h](mac_roman.h.md)

### unicode_to_mac_roman

```c
static unsigned char unicode_to_mac_roman(char16 uc)
```

Defined at lines 243 to 270.

Map a UCS-2 character to its Mac Roman byte.

Parameters:
* `uc`: the character

Returns: the byte, or 0 when Mac Roman has no such character

Called by: [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman)

Uses file-scope variables: `mac_roman_page00` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_page01` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_page02` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_page20` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_page21` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_page22` in [lib/mac_roman.h](mac_roman.h.md), `mac_roman_pagefb` in [lib/mac_roman.h](mac_roman.h.md)

### convert_utf8_to_mac_roman

```c
static int convert_utf8_to_mac_roman(const char *src, int src_len, char *dest, int dest_len)
```

Defined at lines 285 to 337.

Convert a UTF-8 string to Mac Roman.

A result is never longer than its source, so a dest_len above src_len holds it.

Parameters:
* `src`: UTF-8 string
* `src_len`: bytes of src to convert
* `dest`: receives the Mac Roman string, "" on refusal
* `dest_len`: capacity of dest, above src_len

Returns: 0, or -1 for a string that does not decode whole or has a character Mac Roman lacks

Calls: [UTF8toUCS2](unicode.c.md#utf8toucs2), [ucs2_buffer_get](codepage.c.md#ucs2_buffer_get), [ucs2_buffer_put](codepage.c.md#ucs2_buffer_put), [unicode_to_mac_roman](codepage.c.md#unicode_to_mac_roman)

Called by: [convert_path_to_afp](codepage.c.md#convert_path_to_afp)

### convert_name_to_unix

```c
int convert_name_to_unix(char encoding, const char *src, size_t src_len, char *dest, size_t dest_len)
```

Defined at lines 353 to 401.

Convert a name from an AFP encoding to the UNIX form.

The UNIX form is precomposed UTF-8 with each AFP '/' as the ':' it stands for; a name shows as it decodes, a replaced or cut sequence included.

Parameters:
* `encoding`: kFPUTF8Name or kFPLongName
* `src`: the name's bytes, which need no terminator
* `src_len`: bytes of src
* `dest`: receives the NUL-terminated name
* `dest_len`: capacity of dest

Returns: 0, or -1 for a UTF-8 name that does not convert into dest or an encoding that is neither

Calls: [convert_mac_roman_to_utf8](codepage.c.md#convert_mac_roman_to_utf8), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [copy_identity](codepage.c.md#copy_identity), [copy_if_supplementary_utf8](codepage.c.md#copy_if_supplementary_utf8), [utf8_is_ascii](codepage.c.md#utf8_is_ascii)

Called by: [convert_path_to_unix](codepage.c.md#convert_path_to_unix), [next_component](did.c.md#next_component), [store_name](proto_replyblock.c.md#store_name)

Mentioned in the documentation of: [convert_path_to_unix](codepage.c.md#convert_path_to_unix)

### convert_path_to_unix

```c
int convert_path_to_unix(char encoding, char *dest, char *src, int dest_len)
```

Defined at lines 412 to 422.

Convert a NUL-terminated AFP path to the UNIX form.

Parameters:
* `encoding`: kFPUTF8Name or kFPLongName
* `dest`: receives the path
* `src`: the AFP path, read up to dest_len bytes
* `dest_len`: capacity of dest

Returns: [convert_name_to_unix()](codepage.c.md#convert_name_to_unix)'s result

Calls: [convert_name_to_unix](codepage.c.md#convert_name_to_unix)

Called by: [ml_readlink](midlevel.c.md#ml_readlink)

Mentioned in the documentation of: [restore_link_separators](midlevel.c.md#restore_link_separators)

### convert_path_to_afp

```c
int convert_path_to_afp(char encoding, char *dest, const char *src, int dest_len)
```

Defined at lines 437 to 508.

Convert a UTF-8 path to the volume's AFP name encoding.

A path must decode whole and unchanged; on a UTF-8 volume one with a supplementary character passes verbatim instead of decomposed.

Parameters:
* `encoding`: kFPUTF8Name or kFPLongName
* `dest`: receives the AFP path, "" on refusal
* `src`: NUL-terminated UTF-8 path
* `dest_len`: capacity of dest

Returns: 0, or -1 when the path does not convert or fit, or a Mac Roman result exceeds 255 bytes

Calls: [contains_supplementary_utf8](codepage.c.md#contains_supplementary_utf8), [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec), [copy_identity](codepage.c.md#copy_identity), [copy_if_supplementary_utf8](codepage.c.md#copy_if_supplementary_utf8), [utf8_decodes_whole](codepage.c.md#utf8_decodes_whole), [utf8_is_ascii](codepage.c.md#utf8_is_ascii)

Called by: [appledouble_readdir](resource.c.md#appledouble_readdir), [convert_path_to_afp_alloc](midlevel.c.md#convert_path_to_afp_alloc), [ll_wire_name](lowlevel.c.md#ll_wire_name)

### convert_utf8dec_to_utf8pre

```c
int convert_utf8dec_to_utf8pre(const char *src, int src_len, char *dest, int dest_len)
```

Defined at lines 524 to 618.

Precompose a decomposed UTF-8 string, the AFP form, into the form the client shows.

The result holds what decoded; a caller that must not change a name reads the return value.

Parameters:
* `src`: decomposed UTF-8 string
* `src_len`: bytes of src to convert
* `dest`: receives the precomposed string, "" on failure
* `dest_len`: capacity of dest

Returns: 0 for a string that decoded whole, 1 for one with a replaced or cut sequence, or -1 when dest cannot hold the result

Calls: [UCS2precompose](unicode.c.md#ucs2precompose), [UCS2toUTF8](unicode.c.md#ucs2toutf8), [UTF8toUCS2](unicode.c.md#utf8toucs2), [ucs2_buffer_get](codepage.c.md#ucs2_buffer_get), [ucs2_buffer_put](codepage.c.md#ucs2_buffer_put)

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_volopen_reply](proto_volume.c.md#afp_volopen_reply), [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status), [convert_name_to_unix](codepage.c.md#convert_name_to_unix), [find_volume_by_name](afp.c.md#find_volume_by_name)

### decompose_char

```c
static void decompose_char(char16 c, char16 **dest)
```

Defined at lines 626 to 637.

Append the full decomposition of a character.

Parameters:
* `c`: the character
* `dest`: write position, advanced past what was written

Calls: [UCS2decompose](unicode.c.md#ucs2decompose)

Called by: [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec)

### convert_utf8pre_to_utf8dec

```c
int convert_utf8pre_to_utf8dec(const char *src, int src_len, char *dest, int dest_len)
```

Defined at lines 650 to 718.

Decompose a precomposed UTF-8 string, the client's form, into the AFP form.

Parameters:
* `src`: precomposed UTF-8 string
* `src_len`: bytes of src to convert
* `dest`: receives the decomposed string, "" on refusal
* `dest_len`: capacity of dest

Returns: 0, or -1 for a string that does not decode whole or a result dest cannot hold

Calls: [UCS2toUTF8](unicode.c.md#ucs2toutf8), [UTF8toUCS2](unicode.c.md#utf8toucs2), [decompose_char](codepage.c.md#decompose_char), [ucs2_buffer_get](codepage.c.md#ucs2_buffer_get), [ucs2_buffer_put](codepage.c.md#ucs2_buffer_put)

Called by: [convert_path_to_afp](codepage.c.md#convert_path_to_afp)

# Types

### struct ucs2_buffer

Defined at line 135.
* `char16 stack`
* `char16 * heap`

# Macros

* Undocumented: `UCS2_STACK_CHARS`
