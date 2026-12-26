---
type: C Source File
title: "discovery/client/discover.c"
description: "afpc's discover command, and the resolving of a service name"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/client/discover.c"
tags: ["discovery/client"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery/client](../client.md) subsystem. Built from the commit recorded in [build](../../../build.md).

# Includes

* [discovery/client/discover.h](discover.h.md)
* [discovery/discovery.h](../discovery.h.md)
* System headers: `arpa/inet.h`, `ctype.h`, `errno.h`, `net/if.h`, `netinet/in.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h`

# Functions

### discover_usage

```c
static void discover_usage(FILE *stream)
```

Defined at lines 46 to 51.

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### service_compare

```c
static int service_compare(const void *left_ptr, const void *right_ptr)
```

Defined at lines 53 to 72.

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### print_json_string

```c
static void print_json_string(FILE *stream, const char *text)
```

Defined at lines 74 to 123.

Called by: [print_json](discover.c.md#print_json)

### print_hex

```c
static void print_hex(FILE *stream, const unsigned char *data, size_t size)
```

Defined at lines 125 to 133.

Called by: [print_human](discover.c.md#print_human), [print_json](discover.c.md#print_json)

### interface_text

```c
static const char * interface_text(unsigned int interface_index, char *buffer, size_t buffer_size)
```

Defined at lines 135 to 145.

Called by: [print_human](discover.c.md#print_human)

### service_has_type

```c
static int service_has_type(const struct afpc_discovery_service *service, const char *type)
```

Defined at lines 147 to 151.

Called by: [corresponding_service_records](discover.c.md#corresponding_service_records), [is_afp_service](discover.c.md#is_afp_service), [is_device_info_service](discover.c.md#is_device_info_service)

### is_afp_service

```c
static int is_afp_service(const struct afpc_discovery_service *service)
```

Defined at lines 153 to 156.

Calls: [service_has_type](discover.c.md#service_has_type)

Called by: [afp_service_count](discover.c.md#afp_service_count), [afpc_discover_command](discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](discover.c.md#afpc_discover_resolve_service), [corresponding_service_records](discover.c.md#corresponding_service_records), [normalize_device_types](discover.c.md#normalize_device_types), [print_human](discover.c.md#print_human), [print_json](discover.c.md#print_json), [verbose_service_count](discover.c.md#verbose_service_count)

### is_device_info_service

```c
static int is_device_info_service(const struct afpc_discovery_service *service)
```

Defined at lines 158 to 163.

Calls: [service_has_type](discover.c.md#service_has_type)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command), [normalize_device_types](discover.c.md#normalize_device_types), [print_human](discover.c.md#print_human), [verbose_service_count](discover.c.md#verbose_service_count)

### txt_key_equal

```c
static int txt_key_equal(const unsigned char *item, size_t item_len, const char *key)
```

Defined at lines 165 to 181.

Called by: [extract_device_type](discover.c.md#extract_device_type)

### extract_device_type

```c
static void extract_device_type(const unsigned char *txt, size_t txt_len, char *device_type, size_t device_type_size)
```

Defined at lines 183 to 222.

Calls: [txt_key_equal](discover.c.md#txt_key_equal)

Called by: [normalize_device_types](discover.c.md#normalize_device_types)

### corresponding_service_records

```c
static int corresponding_service_records(const struct afpc_discovery_service *afp, const struct afpc_discovery_service *device_info)
```

Defined at lines 224 to 234.

Calls: [is_afp_service](discover.c.md#is_afp_service), [service_has_type](discover.c.md#service_has_type)

Called by: [corresponding_device_info](discover.c.md#corresponding_device_info), [has_corresponding_afp](discover.c.md#has_corresponding_afp)

### corresponding_device_info

```c
static int corresponding_device_info(const struct resolved_service *afp, const struct resolved_service *device_info)
```

Defined at lines 236 to 242.

Calls: [corresponding_service_records](discover.c.md#corresponding_service_records)

Called by: [normalize_device_types](discover.c.md#normalize_device_types)

### has_corresponding_afp

```c
static int has_corresponding_afp(const struct afpc_discovery_service *services, size_t count, const struct afpc_discovery_service *device_info)
```

Defined at lines 244 to 255.

Calls: [corresponding_service_records](discover.c.md#corresponding_service_records)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### same_service_identity

```c
static int same_service_identity(const struct resolved_service *left, const struct resolved_service *right)
```

Defined at lines 257 to 263.

Called by: [print_human](discover.c.md#print_human), [same_logical_service](discover.c.md#same_logical_service)

### same_logical_service

```c
static int same_logical_service(const struct resolved_service *left, const struct resolved_service *right)
```

Defined at lines 265 to 277.

Calls: [same_service_identity](discover.c.md#same_service_identity)

Called by: [normalize_device_types](discover.c.md#normalize_device_types), [print_human](discover.c.md#print_human)

### normalize_device_types

```c
static void normalize_device_types(struct resolved_service *services, size_t count)
```

Defined at lines 279 to 327.

Calls: [corresponding_device_info](discover.c.md#corresponding_device_info), [extract_device_type](discover.c.md#extract_device_type), [is_afp_service](discover.c.md#is_afp_service), [is_device_info_service](discover.c.md#is_device_info_service), [same_logical_service](discover.c.md#same_logical_service)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### afp_service_count

```c
static size_t afp_service_count(const struct resolved_service *services, size_t count)
```

Defined at lines 329 to 339.

Calls: [is_afp_service](discover.c.md#is_afp_service)

Called by: [print_human](discover.c.md#print_human)

### verbose_service_count

```c
static size_t verbose_service_count(const struct resolved_service *services, size_t count)
```

Defined at lines 341 to 352.

Calls: [is_afp_service](discover.c.md#is_afp_service), [is_device_info_service](discover.c.md#is_device_info_service)

Called by: [print_human](discover.c.md#print_human)

### print_human_target

```c
static void print_human_target(const char *target)
```

Defined at lines 354 to 363.

Called by: [print_human](discover.c.md#print_human)

### print_human

```c
static void print_human(const struct resolved_service *services, size_t count, int verbose)
```

Defined at lines 365 to 497.

Calls: [afp_service_count](discover.c.md#afp_service_count), [afpc_discovery_endpoint_host](../discovery.c.md#afpc_discovery_endpoint_host), [interface_text](discover.c.md#interface_text), [is_afp_service](discover.c.md#is_afp_service), [is_device_info_service](discover.c.md#is_device_info_service), [print_hex](discover.c.md#print_hex), [print_human_target](discover.c.md#print_human_target), [same_logical_service](discover.c.md#same_logical_service), [same_service_identity](discover.c.md#same_service_identity), [verbose_service_count](discover.c.md#verbose_service_count)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### print_json

```c
static void print_json(const struct resolved_service *services, size_t count)
```

Defined at lines 499 to 569.

Calls: [afpc_discovery_backend_name](../discovery.c.md#afpc_discovery_backend_name), [afpc_discovery_endpoint_host](../discovery.c.md#afpc_discovery_endpoint_host), [is_afp_service](discover.c.md#is_afp_service), [print_hex](discover.c.md#print_hex), [print_json_string](discover.c.md#print_json_string)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### free_resolved_services

```c
static void free_resolved_services(struct resolved_service *services, size_t count)
```

Defined at lines 571 to 584.

Calls: [afpc_discovery_free_endpoints](../discovery.c.md#afpc_discovery_free_endpoints)

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### parse_timeout

```c
static int parse_timeout(const char *text, int *timeout_ms)
```

Defined at lines 586 to 600.

Called by: [afpc_discover_command](discover.c.md#afpc_discover_command)

### endpoint_score

```c
static int endpoint_score(const struct afpc_discovery_endpoint *endpoint)
```

Defined at lines 602 to 622.

Called by: [afpc_discover_resolve_service](discover.c.md#afpc_discover_resolve_service)

### afpc_discover_resolve_service

```c
int afpc_discover_resolve_service(const char *name, char *host, size_t host_size, uint16_t *port, int timeout_ms)
```

Defined at lines 624 to 747.

Calls: [afpc_discovery_close](../discovery.c.md#afpc_discovery_close), [afpc_discovery_endpoint_host](../discovery.c.md#afpc_discovery_endpoint_host), [afpc_discovery_free_endpoints](../discovery.c.md#afpc_discovery_free_endpoints), [afpc_discovery_free_services](../discovery.c.md#afpc_discovery_free_services), [afpc_discovery_open](../discovery.c.md#afpc_discovery_open), [afpc_discovery_resolve](../discovery.c.md#afpc_discovery_resolve), [afpc_discovery_snapshot](../discovery.c.md#afpc_discovery_snapshot), [endpoint_score](discover.c.md#endpoint_score), [is_afp_service](discover.c.md#is_afp_service)

Called by: [do_mount](../../fuse/client.c.md#do_mount)

### afpc_discover_command

```c
int afpc_discover_command(int argc, char **argv)
```

Defined at lines 749 to 854.

Calls: [afpc_discovery_close](../discovery.c.md#afpc_discovery_close), [afpc_discovery_free_services](../discovery.c.md#afpc_discovery_free_services), [afpc_discovery_open](../discovery.c.md#afpc_discovery_open), [afpc_discovery_resolve](../discovery.c.md#afpc_discovery_resolve), [afpc_discovery_snapshot](../discovery.c.md#afpc_discovery_snapshot), [discover_usage](discover.c.md#discover_usage), [free_resolved_services](discover.c.md#free_resolved_services), [has_corresponding_afp](discover.c.md#has_corresponding_afp), [is_afp_service](discover.c.md#is_afp_service), [is_device_info_service](discover.c.md#is_device_info_service), [normalize_device_types](discover.c.md#normalize_device_types), [parse_timeout](discover.c.md#parse_timeout), [print_human](discover.c.md#print_human), [print_json](discover.c.md#print_json), [service_compare](discover.c.md#service_compare)

Called by: [main](../../control/afpc.c.md#main)

# Types

### struct resolved_service

Defined at line 38.
* `struct afpc_discovery_service service`
* `struct afpc_discovery_endpoint * endpoints`
* `size_t endpoint_count`
* `int resolve_error`
* `char device_type`

# Macros

* Undocumented: `DISCOVERY_DEFAULT_TIMEOUT_MS`, `DISCOVERY_DEVICE_TYPE_LEN`, `DISCOVERY_RESOLVE_TIMEOUT_MS`
