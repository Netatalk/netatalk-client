---
type: C Source File
title: "discovery/backend_dnssd.c"
description: "The DNS-SD backend of discovery."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/backend_dnssd.c"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [backend.h](backend.h.md)
* System headers: `arpa/inet.h`, `dns_sd.h`, `errno.h`, `netdb.h`, `netinet/in.h`, `poll.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/time.h`

# Function tables

### afpc_discovery_backend

Initialized at line 725 as `struct afpc_discovery_backend_ops`. Assigns:

* `iterate`: [dnssd_iterate](backend_dnssd.c.md#dnssd_iterate)
* `resolve`: [dnssd_resolve](backend_dnssd.c.md#dnssd_resolve)
* `start`: [dnssd_start](backend_dnssd.c.md#dnssd_start)
* `stop`: [dnssd_stop](backend_dnssd.c.md#dnssd_stop)

# Functions

### now_ms

```c
static long long now_ms(void)
```

Defined at lines 61 to 70.

Called by: [build_scoped_endpoints](backend_dnssd.c.md#build_scoped_endpoints)

### copy_string

```c
static int copy_string(char *destination, size_t destination_size, const char *source)
```

Defined at lines 73 to 90.

Called by: [append_address](backend_dnssd.c.md#append_address), [browse_reply](backend_dnssd.c.md#browse_reply), [build_endpoints](backend_dnssd.c.md#build_endpoints), [resolve_reply](backend_dnssd.c.md#resolve_reply)

### browse_reply

```c
static void browse_reply(DNSServiceRef service_ref, DNSServiceFlags flags, uint32_t interface_index, DNSServiceErrorType error_code, const char *service_name, const char *regtype, const char *reply_domain, void *context_ptr)
```

Defined at lines 92 to 137.

Calls: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit), [copy_string](backend_dnssd.c.md#copy_string)

Called by: [dnssd_start](backend_dnssd.c.md#dnssd_start)

### resolve_reply

```c
static void resolve_reply(DNSServiceRef service_ref, DNSServiceFlags flags, uint32_t interface_index, DNSServiceErrorType error_code, const char *full_name, const char *host_target, uint16_t port, uint16_t txt_len, const unsigned char *txt_record, void *context_ptr)
```

Defined at lines 139 to 179.

Calls: [copy_string](backend_dnssd.c.md#copy_string)

Called by: [dnssd_resolve](backend_dnssd.c.md#dnssd_resolve)

### dnssd_start

```c
static int dnssd_start(void **context_ptr, struct afpc_discovery *discovery, const struct afpc_discovery_options *options)
```

Defined at lines 181 to 231.

Calls: [browse_reply](backend_dnssd.c.md#browse_reply)

Dispatched via: [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend)

### process_ref

```c
static int process_ref(DNSServiceRef service_ref, int timeout_ms)
```

Defined at lines 233 to 268.

Called by: [build_scoped_endpoints](backend_dnssd.c.md#build_scoped_endpoints), [dnssd_resolve](backend_dnssd.c.md#dnssd_resolve)

### dnssd_iterate

```c
static int dnssd_iterate(void *context_ptr, struct afpc_discovery *discovery, int timeout_ms)
```

Defined at lines 270 to 332.

Dispatched via: [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend)

### duplicate_txt

```c
static int duplicate_txt(struct afpc_discovery_endpoint *endpoint, const struct dnssd_resolve_result *result)
```

Defined at lines 334 to 350.

Called by: [append_address](backend_dnssd.c.md#append_address), [build_endpoints](backend_dnssd.c.md#build_endpoints)

### same_address

```c
static int same_address(const struct afpc_discovery_endpoint *endpoint, const struct sockaddr *address, socklen_t address_len, unsigned int interface_index)
```

Defined at lines 353 to 382.

Called by: [append_address](backend_dnssd.c.md#append_address)

### append_address

```c
static int append_address(struct dnssd_address_result *result, const struct sockaddr *address, unsigned int interface_index)
```

Defined at lines 384 to 460.

Calls: [copy_string](backend_dnssd.c.md#copy_string), [duplicate_txt](backend_dnssd.c.md#duplicate_txt), [same_address](backend_dnssd.c.md#same_address)

Called by: [address_reply](backend_dnssd.c.md#address_reply)

### address_reply

```c
static void address_reply(DNSServiceRef service_ref, DNSServiceFlags flags, uint32_t interface_index, DNSServiceErrorType error_code, const char *hostname, const struct sockaddr *address, uint32_t ttl, void *context_ptr)
```

Defined at lines 462 to 492.

Calls: [append_address](backend_dnssd.c.md#append_address)

Called by: [build_scoped_endpoints](backend_dnssd.c.md#build_scoped_endpoints)

### build_scoped_endpoints

```c
static int build_scoped_endpoints(const struct dnssd_resolve_result *resolved, struct afpc_discovery_endpoint **endpoints, size_t *endpoint_count, int timeout_ms)
```

Defined at lines 494 to 548.

Calls: [address_reply](backend_dnssd.c.md#address_reply), [afpc_discovery_free_endpoints](discovery.c.md#afpc_discovery_free_endpoints), [now_ms](backend_dnssd.c.md#now_ms), [process_ref](backend_dnssd.c.md#process_ref)

Called by: [dnssd_resolve](backend_dnssd.c.md#dnssd_resolve)

### build_endpoints

```c
static int build_endpoints(const struct dnssd_resolve_result *result, struct afpc_discovery_endpoint **endpoints_ptr, size_t *endpoint_count)
```

Defined at lines 551 to 654.

Calls: [afpc_discovery_free_endpoints](discovery.c.md#afpc_discovery_free_endpoints), [copy_string](backend_dnssd.c.md#copy_string), [duplicate_txt](backend_dnssd.c.md#duplicate_txt)

Called by: [dnssd_resolve](backend_dnssd.c.md#dnssd_resolve)

### dnssd_resolve

```c
static int dnssd_resolve(void *context_ptr, struct afpc_discovery *discovery, const struct afpc_discovery_service *service, struct afpc_discovery_endpoint **endpoints, size_t *endpoint_count, int timeout_ms)
```

Defined at lines 656 to 708.

Calls: [build_endpoints](backend_dnssd.c.md#build_endpoints), [build_scoped_endpoints](backend_dnssd.c.md#build_scoped_endpoints), [process_ref](backend_dnssd.c.md#process_ref), [resolve_reply](backend_dnssd.c.md#resolve_reply)

Dispatched via: [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend)

### dnssd_stop

```c
static void dnssd_stop(void *context_ptr)
```

Defined at lines 710 to 723.

Dispatched via: [afpc_discovery_backend](backend_dnssd.c.md#afpc_discovery_backend)

# Types

### struct dnssd_address_result

Defined at line 52.
* `const struct dnssd_resolve_result * resolved`
* `struct afpc_discovery_endpoint * endpoints`
* `size_t count`
* `size_t capacity`
* `int done`
* `int error`

### struct dnssd_context

Defined at line 34.
* `DNSServiceRef browsers`
* `size_t browser_count`
* `struct afpc_discovery * discovery`
* `int callback_error`

### struct dnssd_resolve_result

Defined at line 41.
* `int done`
* `int error`
* `char target`
* `uint16_t port`
* `unsigned int interface_index`
* `unsigned char * txt`
* `size_t txt_len`
