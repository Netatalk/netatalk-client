---
type: C Source File
title: "discovery/backend_avahi.c"
description: "The Avahi backend of discovery."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/backend_avahi.c"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [backend.h](backend.h.md)
* System headers: `arpa/inet.h`, `avahi-client/client.h`, `avahi-client/lookup.h`, `avahi-common/error.h`, `avahi-common/simple-watch.h`, `avahi-common/strlst.h`, `errno.h`, `netinet/in.h`, `stdint.h`, `stdlib.h`, `string.h`, `sys/time.h`

# Function tables

### afpc_discovery_backend

Initialized at line 43 as `struct afpc_discovery_backend_ops`. Assigns:

* `iterate`: [avahi_iterate](backend_avahi.c.md#avahi_iterate)
* `resolve`: [avahi_resolve](backend_avahi.c.md#avahi_resolve)
* `start`: [avahi_start](backend_avahi.c.md#avahi_start)
* `stop`: [avahi_stop](backend_avahi.c.md#avahi_stop)

# Functions

### free_service_types

```c
static void free_service_types(struct avahi_context *context)
```

Defined at lines 55 to 60.

Called by: [avahi_start](backend_avahi.c.md#avahi_start), [avahi_stop](backend_avahi.c.md#avahi_stop)

### now_ms

```c
static long long now_ms(void)
```

Defined at lines 62 to 71.

Called by: [avahi_resolve](backend_avahi.c.md#avahi_resolve)

### copy_string

```c
static int copy_string(char *destination, size_t destination_size, const char *source)
```

Defined at lines 73 to 90.

Called by: [browser_callback](backend_avahi.c.md#browser_callback), [resolver_callback](backend_avahi.c.md#resolver_callback)

### source_for_protocol

```c
static unsigned int source_for_protocol(AvahiProtocol protocol)
```

Defined at lines 92 to 103.

Called by: [browser_callback](backend_avahi.c.md#browser_callback)

### interface_index_from_avahi

```c
static unsigned int interface_index_from_avahi(AvahiIfIndex interface)
```

Defined at lines 105 to 108.

Called by: [browser_callback](backend_avahi.c.md#browser_callback), [resolver_callback](backend_avahi.c.md#resolver_callback)

### emit_error

```c
static void emit_error(struct avahi_context *context, int error, const char *message)
```

Defined at lines 110 to 124.

Calls: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit)

Called by: [browser_callback](backend_avahi.c.md#browser_callback), [client_callback](backend_avahi.c.md#client_callback)

### browser_callback

```c
static void browser_callback(AvahiServiceBrowser *browser, AvahiIfIndex interface, AvahiProtocol protocol, AvahiBrowserEvent browser_event, const char *name, const char *type, const char *domain, AvahiLookupResultFlags flags, void *userdata)
```

Defined at lines 126 to 171.

Calls: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit), [copy_string](backend_avahi.c.md#copy_string), [emit_error](backend_avahi.c.md#emit_error), [interface_index_from_avahi](backend_avahi.c.md#interface_index_from_avahi), [source_for_protocol](backend_avahi.c.md#source_for_protocol)

Called by: [create_browser](backend_avahi.c.md#create_browser)

### create_browser

```c
static int create_browser(struct avahi_context *context, AvahiClient *client)
```

Defined at lines 173 to 206.

Calls: [browser_callback](backend_avahi.c.md#browser_callback)

Called by: [client_callback](backend_avahi.c.md#client_callback)

### client_callback

```c
static void client_callback(AvahiClient *client, AvahiClientState state, void *userdata)
```

Defined at lines 208 to 222.

Calls: [create_browser](backend_avahi.c.md#create_browser), [emit_error](backend_avahi.c.md#emit_error)

Called by: [avahi_start](backend_avahi.c.md#avahi_start)

### avahi_start

```c
static int avahi_start(void **context_ptr, struct afpc_discovery *discovery, const struct afpc_discovery_options *options)
```

Defined at lines 224 to 291.

Calls: [client_callback](backend_avahi.c.md#client_callback), [free_service_types](backend_avahi.c.md#free_service_types)

Dispatched via: [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend)

### avahi_iterate

```c
static int avahi_iterate(void *context_ptr, struct afpc_discovery *discovery, int timeout_ms)
```

Defined at lines 293 to 312.

Dispatched via: [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend)

### resolver_callback

```c
static void resolver_callback(AvahiServiceResolver *resolver, AvahiIfIndex interface, AvahiProtocol protocol, AvahiResolverEvent resolver_event, const char *name, const char *type, const char *domain, const char *host_name, const AvahiAddress *address, uint16_t port, AvahiStringList *txt, AvahiLookupResultFlags flags, void *userdata)
```

Defined at lines 314 to 396.

Calls: [copy_string](backend_avahi.c.md#copy_string), [interface_index_from_avahi](backend_avahi.c.md#interface_index_from_avahi)

Called by: [avahi_resolve](backend_avahi.c.md#avahi_resolve)

### avahi_resolve

```c
static int avahi_resolve(void *context_ptr, struct afpc_discovery *discovery, const struct afpc_discovery_service *service, struct afpc_discovery_endpoint **endpoints, size_t *endpoint_count, int timeout_ms)
```

Defined at lines 398 to 462.

Calls: [now_ms](backend_avahi.c.md#now_ms), [resolver_callback](backend_avahi.c.md#resolver_callback)

Dispatched via: [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend)

### avahi_stop

```c
static void avahi_stop(void *context_ptr)
```

Defined at lines 464 to 487.

Calls: [free_service_types](backend_avahi.c.md#free_service_types)

Dispatched via: [afpc_discovery_backend](backend_avahi.c.md#afpc_discovery_backend)

# Types

### struct avahi_context

Defined at line 36.
* `AvahiSimplePoll * simple_poll`
* `AvahiClient * client`
* `AvahiServiceBrowser * browsers`
* `size_t browser_count`
* `struct afpc_discovery * discovery`
* `char * service_types`
* `size_t service_type_count`
* `char * domain`
* `unsigned int interface_index`
* `int callback_error`

### struct avahi_resolve_result

Defined at line 49.
* `int done`
* `int error`
* `struct afpc_discovery_endpoint endpoint`
