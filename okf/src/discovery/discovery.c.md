---
type: C Source File
title: "discovery/discovery.c"
description: "Discovery of AFP services: a session's events, snapshot and resolve."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/discovery/discovery.c"
tags: ["discovery"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [discovery](../discovery.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [backend.h](backend.h.md)
* System headers: `arpa/inet.h`, `errno.h`, `net/if.h`, `netinet/in.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/time.h`

# Functions

### now_ms

```c
static long long now_ms(void)
```

Defined at lines 50 to 59.

Called by: [afpc_discovery_next](discovery.c.md#afpc_discovery_next), [afpc_discovery_snapshot](discovery.c.md#afpc_discovery_snapshot)

### copy_network_text

```c
static int copy_network_text(char *destination, size_t destination_size, const char *source)
```

Defined at lines 61 to 83.

Called by: [afpc_discovery_endpoint_host](discovery.c.md#afpc_discovery_endpoint_host), [copy_service](discovery.c.md#copy_service), [queue_event](discovery.c.md#queue_event)

### copy_service

```c
static int copy_service(struct afpc_discovery_service *destination, const struct afpc_discovery_service *source)
```

Defined at lines 85 to 119.

Calls: [copy_network_text](discovery.c.md#copy_network_text)

Called by: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit), [queue_event](discovery.c.md#queue_event)

### service_equal

```c
static int service_equal(const struct afpc_discovery_service *left, const struct afpc_discovery_service *right)
```

Defined at lines 121 to 128.

Called by: [find_entry](discovery.c.md#find_entry)

### find_entry

```c
static int find_entry(const struct afpc_discovery *discovery, const struct afpc_discovery_service *service)
```

Defined at lines 130 to 140.

Calls: [service_equal](discovery.c.md#service_equal)

Called by: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit)

### reserve_entry

```c
static int reserve_entry(struct afpc_discovery *discovery)
```

Defined at lines 142 to 162.

Called by: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit)

### queue_event

```c
static int queue_event(struct afpc_discovery *discovery, enum afpc_discovery_event_type type, const struct afpc_discovery_service *service, int error, const char *message)
```

Defined at lines 164 to 206.

Calls: [copy_network_text](discovery.c.md#copy_network_text), [copy_service](discovery.c.md#copy_service)

Called by: [afpc_discovery_backend_emit](discovery.c.md#afpc_discovery_backend_emit)

### pop_event

```c
static int pop_event(struct afpc_discovery *discovery, struct afpc_discovery_event *event)
```

Defined at lines 208 to 226.

Called by: [afpc_discovery_next](discovery.c.md#afpc_discovery_next)

### afpc_discovery_backend_emit

```c
int afpc_discovery_backend_emit(struct afpc_discovery *discovery, const struct afpc_discovery_backend_event *event)
```

Defined at lines 228 to 306. Declared in [discovery/backend.h](backend.h.md).

Calls: [copy_service](discovery.c.md#copy_service), [find_entry](discovery.c.md#find_entry), [queue_event](discovery.c.md#queue_event), [reserve_entry](discovery.c.md#reserve_entry)

Called by: [browse_reply](backend_dnssd.c.md#browse_reply), [browser_callback](backend_avahi.c.md#browser_callback), [emit_error](backend_avahi.c.md#emit_error)

### afpc_discovery_open

```c
int afpc_discovery_open(struct afpc_discovery **discovery, const struct afpc_discovery_options *options)
```

Defined at lines 308 to 344.

Called by: [afpc_discover_command](client/discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service), [cmdline_discover_url](../cmdline/discover.c.md#cmdline_discover_url)

Uses file-scope variables: `afpc_discovery_backend` in [discovery/backend_avahi.c](backend_avahi.c.md)

### afpc_discovery_next

```c
int afpc_discovery_next(struct afpc_discovery *discovery, struct afpc_discovery_event *event, int timeout_ms)
```

Defined at lines 346 to 392.

Calls: [now_ms](discovery.c.md#now_ms), [pop_event](discovery.c.md#pop_event)

Called by: [afpc_discovery_snapshot](discovery.c.md#afpc_discovery_snapshot), [drain_events](../cmdline/discover.c.md#drain_events)

Uses file-scope variables: `afpc_discovery_backend` in [discovery/backend_avahi.c](backend_avahi.c.md)

### afpc_discovery_resolve

```c
int afpc_discovery_resolve(struct afpc_discovery *discovery, const struct afpc_discovery_service *service, struct afpc_discovery_endpoint **endpoints, size_t *endpoint_count, int timeout_ms)
```

Defined at lines 394 to 409.

Called by: [afpc_discover_command](client/discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service), [make_service_url](../cmdline/discover.c.md#make_service_url)

Uses file-scope variables: `afpc_discovery_backend` in [discovery/backend_avahi.c](backend_avahi.c.md)

### afpc_discovery_snapshot

```c
int afpc_discovery_snapshot(struct afpc_discovery *discovery, struct afpc_discovery_service **services, size_t *service_count, int timeout_ms)
```

Defined at lines 411 to 462.

Calls: [afpc_discovery_next](discovery.c.md#afpc_discovery_next), [now_ms](discovery.c.md#now_ms)

Called by: [afpc_discover_command](client/discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service)

### afpc_discovery_free_services

```c
void afpc_discovery_free_services(struct afpc_discovery_service **services)
```

Defined at lines 464 to 472.

Called by: [afpc_discover_command](client/discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service)

### afpc_discovery_free_endpoints

```c
void afpc_discovery_free_endpoints(struct afpc_discovery_endpoint **endpoints, size_t endpoint_count)
```

Defined at lines 474 to 487.

Called by: [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service), [build_endpoints](backend_dnssd.c.md#build_endpoints), [build_scoped_endpoints](backend_dnssd.c.md#build_scoped_endpoints), [free_resolved_services](client/discover.c.md#free_resolved_services), [make_service_url](../cmdline/discover.c.md#make_service_url)

### afpc_discovery_endpoint_host

```c
int afpc_discovery_endpoint_host(const struct afpc_discovery_endpoint *endpoint, char *host, size_t host_size)
```

Defined at lines 489 to 550.

Calls: [copy_network_text](discovery.c.md#copy_network_text)

Called by: [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service), [make_service_url](../cmdline/discover.c.md#make_service_url), [print_human](client/discover.c.md#print_human), [print_json](client/discover.c.md#print_json)

### afpc_discovery_close

```c
void afpc_discovery_close(struct afpc_discovery **discovery)
```

Defined at lines 552 to 569.

Called by: [afpc_discover_command](client/discover.c.md#afpc_discover_command), [afpc_discover_resolve_service](client/discover.c.md#afpc_discover_resolve_service), [cmdline_discover_url](../cmdline/discover.c.md#cmdline_discover_url)

Uses file-scope variables: `afpc_discovery_backend` in [discovery/backend_avahi.c](backend_avahi.c.md)

### afpc_discovery_backend_name

```c
const char * afpc_discovery_backend_name(void)
```

Defined at lines 571 to 574.

Called by: [print_json](client/discover.c.md#print_json)

Uses file-scope variables: `afpc_discovery_backend` in [discovery/backend_avahi.c](backend_avahi.c.md)

# Types

### struct afpc_discovery

Defined at line 41.
* `void * backend_context`
* `struct discovery_entry * entries`
* `size_t entry_count`
* `size_t entry_capacity`
* `struct discovery_event_node * events_head`
* `struct discovery_event_node * events_tail`

### struct discovery_entry

Defined at line 31.
* `struct afpc_discovery_service service`
* `unsigned int sources`

### struct discovery_event_node

Defined at line 36.
* `struct afpc_discovery_event event`
* `struct discovery_event_node * next`
