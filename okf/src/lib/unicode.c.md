---
type: C Source File
title: "lib/unicode.c"
description: "UTF-8 and UCS-2 strings: conversion, composition and decomposition."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/unicode.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [unicode.h](unicode.h.md)
* System headers: `pthread.h`, `stdlib.h`

# Functions

### UCS2precompose

```c
int UCS2precompose(char16 first, char16 second)
```

Defined at lines 1067 to 1087.

Combine two UCS-2 characters canonically.

A uniform binary search of table[] with the steps in delta[], after Knuth, TAOCP volume 3.

Parameters:
* `first`: the base character
* `second`: the combining character

Returns: the composition, or -1 when table[] has none

Called by: [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre)

Uses file-scope variables: `delta`, `pattern`, `table`

### mbCharLen

```c
int mbCharLen(const char *str)
```

Defined at lines 1102 to 1127.

Length in bytes of the UTF-8 character str starts.

Parameters:
* `str`: pointer into a UTF-8 string

Returns: the length, or 0 at a byte that leads no sequence or the end

Called by: [UTF8toUCS2](unicode.c.md#utf8toucs2), [mbStrLen](unicode.c.md#mbstrlen)

### mbStrLen

```c
size_t mbStrLen(const char *str, size_t max_bytes)
```

Defined at lines 1137 to 1159.

Count the characters of a UTF-8 string.

Parameters:
* `str`: UTF-8 string, terminated or not
* `max_bytes`: bytes of str to examine

Returns: the characters before the end, a malformed byte or a sequence max_bytes cuts

Calls: [mbCharLen](unicode.c.md#mbcharlen)

Called by: [invalid_filename](utils.c.md#invalid_filename)

### UTF8toUCS2

```c
int UTF8toUCS2(const char *str, size_t max_bytes, char16 *dest, size_t dest_chars, size_t *bytes_consumed, unsigned int *substituted)
```

Defined at lines 1176 to 1280.

Decode UTF-8 into UCS-2, into the caller's buffer.

A malformed sequence decodes to '*' and is counted; a character beyond UCS-2 decodes to '~' uncounted, as every name shown has it. The decode stops at a byte that leads no sequence or a sequence max_bytes cuts.

Parameters:
* `str`: UTF-8 string
* `max_bytes`: bytes of str to read at most
* `dest`: receives the characters and a terminator
* `dest_chars`: capacity of dest in characters
* `bytes_consumed`: bytes of str decoded, or NULL
* `substituted`: malformed sequences replaced, or NULL

Returns: the characters written, or -1 when dest cannot hold them

Calls: [mbCharLen](unicode.c.md#mbcharlen)

Called by: [convert_utf8_to_mac_roman](codepage.c.md#convert_utf8_to_mac_roman), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec), [utf8_decodes_whole](codepage.c.md#utf8_decodes_whole)

### UCS2toUTF8

```c
int UCS2toUTF8(const char16 *str16, size_t max_chars, char *dest, size_t dest_len)
```

Defined at lines 1292 to 1354.

Encode a UCS-2 string as UTF-8.

Parameters:
* `str16`: UCS-2 string, terminated or not
* `max_chars`: characters of str16 to read at most
* `dest`: receives the terminated UTF-8 string, "" on failure
* `dest_len`: capacity of dest

Returns: 0, or -1 for a NULL string or a result dest cannot hold

Called by: [convert_mac_roman_to_utf8](codepage.c.md#convert_mac_roman_to_utf8), [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [convert_utf8pre_to_utf8dec](codepage.c.md#convert_utf8pre_to_utf8dec)

### compare_precomposed

```c
static int compare_precomposed(const void *a, const void *b)
```

Defined at lines 1368 to 1373.

Order two indices into table[] by precomposed character.

Parameters:
* `a`: pointer to an index
* `b`: pointer to another

Returns: negative, zero or positive, as qsort() expects

Called by: [build_decompose_index](unicode.c.md#build_decompose_index)

Uses file-scope variables: `precomposed`, `table`

### build_decompose_index

```c
static void build_decompose_index(void)
```

Defined at lines 1378 to 1387.

Sort the index [UCS2decompose()](unicode.c.md#ucs2decompose) searches.

Calls: [compare_precomposed](unicode.c.md#compare_precomposed)

Called by: [UCS2decompose](unicode.c.md#ucs2decompose)

Uses file-scope variables: `decompose_index`, `table`

### UCS2decompose

```c
int UCS2decompose(char16 c, char16 *first, char16 *second)
```

Defined at lines 1398 to 1420.

Canonically decompose a UCS-2 character into its base and combining character.

Parameters:
* `c`: the character to decompose
* `first`: receives the base character
* `second`: receives the combining character

Returns: 1 when the table decomposes c, 0 otherwise

Calls: [build_decompose_index](unicode.c.md#build_decompose_index)

Called by: [decompose_char](codepage.c.md#decompose_char)

Uses file-scope variables: `decompose_index`, `decompose_index_once`, `precomposed`, `table`

Mentioned in the documentation of: [build_decompose_index](unicode.c.md#build_decompose_index)

# File-scope variables

`decompose_index`, `decompose_index_once`, `delta`, `pattern`, `precomposed`, `table`
