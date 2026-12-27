---
type: C Source File
title: "lib/transport.c"
description: "The public transport: one AFP session that library consumers drive."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/transport.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [client.h](client.h.md)
* [dsi.h](dsi.h.md)
* [dsi_protocol.h](dsi_protocol.h.md)
* [netatalk-client/transport.h](../include/netatalk-client/transport.h.md)
* [uam_registry.h](uam_registry.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `limits.h`, `pthread.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`

# Function tables

### transport_client

Initialized at line 80 as `struct libafpclient`. Assigns:

* `log_for_client`: [transport_log](transport.c.md#transport_log)

# Functions

### transport_log

```c
static void transport_log(void *priv, enum logtypes logtype, int loglevel, const char *message)
```

Defined at lines 63 to 78.

Called through [`libafpclient::log_for_client`](client.h.md#struct-libafpclient) by: [log_for_clientf](log.c.md#log_for_clientf)

Uses file-scope variables: `log_mutex`, `transport_log_callback`, `transport_log_context`

Dispatched via: [transport_client](transport.c.md#transport_client)

### ensure_transport_initialized

```c
static int ensure_transport_initialized(void)
```

Defined at lines 88 to 107.

Calls: [afp_main_quick_startup](loop.c.md#afp_main_quick_startup), [init_uams](uams.c.md#init_uams), [libafpclient_register](client.c.md#libafpclient_register)

Called by: [afpc_transport_connect](transport.c.md#afpc_transport_connect), [afpc_transport_default_uams](transport.c.md#afpc_transport_default_uams), [afpc_transport_init](transport.c.md#afpc_transport_init), [afpc_transport_uam_mask](transport.c.md#afpc_transport_uam_mask), [afpc_transport_uam_name](transport.c.md#afpc_transport_uam_name)

Uses file-scope variables: `init_mutex`, `transport_client`, `transport_initialized`, `transport_loop_thread`

### afpc_transport_init

```c
int afpc_transport_init(afpc_transport_log_callback callback, void *context)
```

Defined at lines 109 to 116.

Calls: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized)

Uses file-scope variables: `log_mutex`, `transport_log_callback`, `transport_log_context`

### afpc_transport_default_uams

```c
unsigned int afpc_transport_default_uams(void)
```

Defined at lines 118 to 125.

Calls: [default_uams_mask](uams.c.md#default_uams_mask), [ensure_transport_initialized](transport.c.md#ensure_transport_initialized)

### afpc_transport_uam_mask

```c
unsigned int afpc_transport_uam_mask(const char *name)
```

Defined at lines 127 to 134.

Calls: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [find_uam_by_name](uams.c.md#find_uam_by_name)

### afpc_transport_uam_name

```c
const char * afpc_transport_uam_name(unsigned int mask)
```

Defined at lines 136 to 143.

Calls: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [uam_bitmap_to_string](uams_def.c.md#uam_bitmap_to_string)

### copy_option

```c
static int copy_option(char *destination, size_t capacity, const char *source)
```

Defined at lines 145 to 160.

Called by: [afpc_transport_connect](transport.c.md#afpc_transport_connect)

### afpc_transport_connect

```c
int afpc_transport_connect(const struct afpc_transport_options *options, struct afpc_transport **transport)
```

Defined at lines 162 to 234.

Calls: [afp_default_url](afp_url.c.md#afp_default_url), [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_logout](afp.c.md#afp_server_logout), [afp_validate_username](utils.c.md#afp_validate_username), [copy_option](transport.c.md#copy_option), [default_uams_mask](uams.c.md#default_uams_mask), [ensure_transport_initialized](transport.c.md#ensure_transport_initialized)

### afpc_transport_close

```c
void afpc_transport_close(struct afpc_transport **transport)
```

Defined at lines 236 to 252.

Calls: [afp_server_logout](afp.c.md#afp_server_logout)

### afpc_transport_supported_uams

```c
unsigned int afpc_transport_supported_uams(const struct afpc_transport *transport)
```

Defined at lines 254 to 259.

### afpc_transport_using_uam

```c
unsigned int afpc_transport_using_uam(const struct afpc_transport *transport)
```

Defined at lines 261 to 265.

### afpc_transport_using_version

```c
int afpc_transport_using_version(const struct afpc_transport *transport)
```

Defined at lines 267 to 271.

### afpc_transport_socket

```c
int afpc_transport_socket(const struct afpc_transport *transport)
```

Defined at lines 273 to 276.

### afpc_transport_tx_quantum

```c
unsigned int afpc_transport_tx_quantum(const struct afpc_transport *transport)
```

Defined at lines 284 to 288.

Report the largest write one request may carry.

Parameters:
* `transport`: the transport

Returns: the session's quantum, 0 without a session

### afpc_transport_rx_quantum

```c
unsigned int afpc_transport_rx_quantum(const struct afpc_transport *transport)
```

Defined at lines 296 to 300.

Report the largest read one request may ask for.

Parameters:
* `transport`: the transport

Returns: the session's quantum, 0 without a session

### afpc_transport_attention_quantum

```c
unsigned int afpc_transport_attention_quantum(const struct afpc_transport *transport)
```

Defined at lines 302 to 307.

### afpc_transport_get_server_parameters

```c
int afpc_transport_get_server_parameters(struct afpc_transport *transport)
```

Defined at lines 309 to 319.

Calls: [afp_getsrvrparms](proto_server.c.md#afp_getsrvrparms)

### raw_reply

```c
static int raw_reply(struct afp_server *server, char *buffer, unsigned int size, void *context)
```

Defined at lines 321 to 341.

Called by: [afpc_transport_raw_command](transport.c.md#afpc_transport_raw_command)

### raw_read_size

```c
static size_t raw_read_size(const void *payload, size_t payload_len, unsigned char subcommand)
```

Defined at lines 343 to 373.

Called by: [afpc_transport_raw_command](transport.c.md#afpc_transport_raw_command)

### raw_wait

```c
static int raw_wait(int timeout)
```

Defined at lines 385 to 392.

Turn a raw command's timeout into the send's wait.

A negative timeout has no limit, DSI_DEFAULT_TIMEOUT's value included, which the send would otherwise take for the server's default.

Parameters:
* `timeout`: seconds to wait, 0 for AFPC_DEFAULT_RAW_TIMEOUT, below 0 for no limit

Returns: the wait [afpc_dsi_send_with_reply()](dsi.c.md#afpc_dsi_send_with_reply) takes

Called by: [afpc_transport_raw_command](transport.c.md#afpc_transport_raw_command)

### afpc_transport_raw_command

```c
int afpc_transport_raw_command(struct afpc_transport *transport, const void *payload, size_t payload_len, unsigned char dsi_command, uint32_t data_offset, int timeout, int *afp_result, void *reply, size_t reply_capacity, size_t *reply_len)
```

Defined at lines 415 to 533.

Send an AFP command the caller built and take its reply.

A read's reply lands in a buffer of up to a quantum, or of reply_capacity when that is larger. Any other reply's payload fills reply up to reply_capacity.

Parameters:
* `transport`: the transport
* `payload`: the AFP request, command byte first
* `payload_len`: bytes of payload
* `dsi_command`: DSI command to frame it in
* `data_offset`: the DSI header's data offset, for a write
* `timeout`: seconds to wait, 0 for AFPC_DEFAULT_RAW_TIMEOUT, below 0 for no limit
* `afp_result`: the server's AFP result, or NULL
* `reply`: receives the reply's payload
* `reply_capacity`: capacity of reply
* `reply_len`: bytes of reply filled, or NULL

Returns: 0 when the server answered, whatever its AFP result, -EIO when the session fails, or another negative errno

Calls: [afpc_dsi_send_with_reply](dsi.c.md#afpc_dsi_send_with_reply), [afpc_dsi_setup_header](dsi.c.md#afpc_dsi_setup_header), [raw_read_size](transport.c.md#raw_read_size), [raw_reply](transport.c.md#raw_reply), [raw_wait](transport.c.md#raw_wait)

# Types

### struct afpc_transport

Defined at line 46.
* `struct afp_server * server`

### struct raw_reply_context

Defined at line 50.
* `void * data`
* `size_t capacity`
* `size_t size`

# Macros

* Undocumented: `AFPC_AFP_ERROR_BASE`, `AFPC_DEFAULT_RAW_TIMEOUT`

# File-scope variables

`init_mutex`, `log_mutex`, `transport_initialized`, `transport_log_callback`, `transport_log_context`, `transport_loop_thread`
