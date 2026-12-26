---
type: C Source File
title: "cmdline/discover.c"
description: "afpcmd's choice of a discovered server, returned as an AFP URL"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/cmdline/discover.c"
tags: ["cmdline"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [cmdline](../cmdline.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [discover.h](discover.h.md)
* [discovery/discovery.h](../discovery/discovery.h.md)
* System headers: `errno.h`, `net/if.h`, `netinet/in.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h`, `sys/select.h`, `unistd.h`

# Functions

### service_group_equal

```c
static int service_group_equal(const struct afpc_discovery_service *left, const struct afpc_discovery_service *right)
```

Defined at lines 57 to 63.

Called by: [find_group](discover.c.md#find_group)

### picker_entry_active

```c
static int picker_entry_active(const struct picker_entry *entry)
```

Defined at lines 65 to 74.

Called by: [find_slot](discover.c.md#find_slot), [has_duplicate_name](discover.c.md#has_duplicate_name), [render_picker](discover.c.md#render_picker)

### find_group

```c
static struct picker_entry * find_group(struct picker *picker, const struct afpc_discovery_service *service)
```

Defined at lines 76 to 86.

Calls: [service_group_equal](discover.c.md#service_group_equal)

Called by: [update_picker](discover.c.md#update_picker)

### find_slot

```c
static struct picker_entry * find_slot(struct picker *picker, unsigned long slot)
```

Defined at lines 88 to 99.

Calls: [picker_entry_active](discover.c.md#picker_entry_active)

Called by: [cmdline_discover_url](discover.c.md#cmdline_discover_url)

### find_member

```c
static struct picker_member * find_member(struct picker_entry *entry, const struct afpc_discovery_service *service)
```

Defined at lines 101 to 113.

Called by: [update_picker](discover.c.md#update_picker)

### add_member

```c
static int add_member(struct picker_entry *entry, const struct afpc_discovery_service *service)
```

Defined at lines 115 to 138.

Called by: [update_picker](discover.c.md#update_picker)

### update_picker

```c
static int update_picker(struct picker *picker, const struct afpc_discovery_event *event)
```

Defined at lines 140 to 195.

Calls: [add_member](discover.c.md#add_member), [find_group](discover.c.md#find_group), [find_member](discover.c.md#find_member)

Called by: [drain_events](discover.c.md#drain_events)

### has_duplicate_name

```c
static int has_duplicate_name(const struct picker *picker, size_t index)
```

Defined at lines 197 to 208.

Calls: [picker_entry_active](discover.c.md#picker_entry_active)

Called by: [render_picker](discover.c.md#render_picker)

### render_picker

```c
static void render_picker(const struct picker *picker)
```

Defined at lines 210 to 233.

Calls: [has_duplicate_name](discover.c.md#has_duplicate_name), [picker_entry_active](discover.c.md#picker_entry_active)

Called by: [cmdline_discover_url](discover.c.md#cmdline_discover_url)

### drain_events

```c
static int drain_events(struct afpc_discovery *discovery, struct picker *picker, int *changed)
```

Defined at lines 235 to 269.

Calls: [afpc_discovery_next](../discovery/discovery.c.md#afpc_discovery_next), [update_picker](discover.c.md#update_picker)

Called by: [cmdline_discover_url](discover.c.md#cmdline_discover_url)

### endpoint_score

```c
static int endpoint_score(const struct afpc_discovery_endpoint *endpoint)
```

Defined at lines 271 to 291.

Called by: [make_service_url](discover.c.md#make_service_url)

### make_service_url

```c
static int make_service_url(struct afpc_discovery *discovery, const struct picker_entry *entry, char **url)
```

Defined at lines 293 to 387.

Calls: [afpc_discovery_endpoint_host](../discovery/discovery.c.md#afpc_discovery_endpoint_host), [afpc_discovery_free_endpoints](../discovery/discovery.c.md#afpc_discovery_free_endpoints), [afpc_discovery_resolve](../discovery/discovery.c.md#afpc_discovery_resolve), [endpoint_score](discover.c.md#endpoint_score)

Called by: [cmdline_discover_url](discover.c.md#cmdline_discover_url)

### parse_slot

```c
static int parse_slot(char *line, unsigned long *slot)
```

Defined at lines 389 to 406.

Called by: [cmdline_discover_url](discover.c.md#cmdline_discover_url)

### cmdline_discover_url

```c
int cmdline_discover_url(char **url)
```

Defined at lines 408 to 503.

Calls: [afpc_discovery_close](../discovery/discovery.c.md#afpc_discovery_close), [afpc_discovery_open](../discovery/discovery.c.md#afpc_discovery_open), [drain_events](discover.c.md#drain_events), [find_slot](discover.c.md#find_slot), [make_service_url](discover.c.md#make_service_url), [parse_slot](discover.c.md#parse_slot), [render_picker](discover.c.md#render_picker)

Called by: [main](cmdline_main.c.md#main)

# Types

### struct picker

Defined at line 50.
* `struct picker_entry * entries`
* `size_t count`
* `size_t capacity`
* `unsigned int next_slot`

### struct picker_entry

Defined at line 42.
* `struct afpc_discovery_service service`
* `struct picker_member * members`
* `size_t member_count`
* `size_t member_capacity`
* `unsigned int slot`

### struct picker_member

Defined at line 37.
* `struct afpc_discovery_service service`
* `int active`

# Macros

* Undocumented: `PICKER_INTERVAL_MS`, `PICKER_RESOLVE_TIMEOUT_MS`
