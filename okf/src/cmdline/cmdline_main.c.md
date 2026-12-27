---
type: C Source File
title: "cmdline/cmdline_main.c"
description: "afpcmd's entry point, its options and its interactive command loop"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/cmdline/cmdline_main.c"
tags: ["cmdline"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [cmdline](../cmdline.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [cmdline_afp.h](cmdline_afp.h.md)
* [discover.h](discover.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [netatalk-client/url.h](../include/netatalk-client/url.h.md)
* System headers: `bsd/string.h`, `ctype.h`, `getopt.h`, `readline/history.h`, `readline/readline.h`, `signal.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h`, `syslog.h`, `termios.h`, `unistd.h`

# Function tables

### commands

Initialized at line 268. Dispatches to: [com_appl](cmdline_afp.c.md#com_appl), [com_cd](cmdline_afp.c.md#com_cd), [com_chmod](cmdline_afp.c.md#com_chmod), [com_close](cmdline_main.c.md#com_close), [com_comment](cmdline_afp.c.md#com_comment), [com_copy](cmdline_afp.c.md#com_copy), [com_delete](cmdline_afp.c.md#com_delete), [com_dir](cmdline_afp.c.md#com_dir), [com_exit](cmdline_afp.c.md#com_exit), [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_get](cmdline_afp.c.md#com_get), [com_help](cmdline_main.c.md#com_help), [com_icon](cmdline_afp.c.md#com_icon), [com_lcd](cmdline_afp.c.md#com_lcd), [com_lpwd](cmdline_afp.c.md#com_lpwd), [com_mkdir](cmdline_afp.c.md#com_mkdir), [com_pass](cmdline_afp.c.md#com_pass), [com_put](cmdline_afp.c.md#com_put), [com_pwd](cmdline_afp.c.md#com_pwd), [com_quit](cmdline_main.c.md#com_quit), [com_rename](cmdline_afp.c.md#com_rename), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_rmdir](cmdline_afp.c.md#com_rmdir), [com_status](cmdline_afp.c.md#com_status), [com_statvfs](cmdline_afp.c.md#com_statvfs), [com_touch](cmdline_afp.c.md#com_touch), [com_view](cmdline_afp.c.md#com_view), [com_xattr](cmdline_afp.c.md#com_xattr)

# Functions

### com_testafp

```c
int com_testafp(char *arg)
```

Declared at cmdline/cmdline_main.c line 74; no definition in the scanned sources.

### cmdline_parse_log_level

```c
static int cmdline_parse_log_level(const char *text, int *loglevel)
```

Defined at lines 92 to 120.

Called by: [main](cmdline_main.c.md#main)

### tty_reset

```c
static int tty_reset(int fd)
```

Defined at lines 122 to 129.

Called by: [earlyexit_handler](cmdline_main.c.md#earlyexit_handler), [ending](cmdline_main.c.md#ending), [main](cmdline_main.c.md#main)

Uses file-scope variables: `save_termios`

### stripwhite

```c
static char * stripwhite(char *string)
```

Defined at lines 134 to 152.

Called by: [cmdline_ui](cmdline_main.c.md#cmdline_ui)

### char_is_quoted

```c
static int char_is_quoted(char *string, int eindex)
```

Defined at lines 166 to 177.

Called by: [initialize_readline](cmdline_main.c.md#initialize_readline)

### filename_completion

```c
static char ** filename_completion(const char *text, int start, int end)
```

Defined at lines 185 to 228.

Calls: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator), [command_generator](cmdline_main.c.md#command_generator)

Called by: [initialize_readline](cmdline_main.c.md#initialize_readline)

### initialize_readline

```c
static void initialize_readline(void)
```

Defined at lines 233 to 246.

Calls: [char_is_quoted](cmdline_main.c.md#char_is_quoted), [filename_completion](cmdline_main.c.md#filename_completion)

Called by: [main](cmdline_main.c.md#main)

### com_quit

```c
static int com_quit(char *arg)
```

Defined at lines 249 to 255.

Calls: [cmdline_afp_exit](cmdline_afp.c.md#cmdline_afp_exit)

Uses file-scope variables: `running`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_close

```c
static int com_close(char *arg)
```

Defined at lines 258 to 264.

Calls: [com_disconnect](cmdline_afp.c.md#com_disconnect)

Uses file-scope variables: `running`

Dispatched via: [commands](cmdline_main.c.md#commands)

### command_generator

```c
static char * command_generator(const char *, int)
```

Defined at lines 304 to 333.

Called by: [filename_completion](cmdline_main.c.md#filename_completion)

Uses file-scope variables: `commands`

### com_help

```c
static int com_help(char *arg)
```

Defined at lines 337 to 369.

Uses file-scope variables: `commands`

Dispatched via: [commands](cmdline_main.c.md#commands)

### find_command

```c
static COMMAND * find_command(char *name)
```

Defined at lines 373 to 383.

Called by: [execute_line](cmdline_main.c.md#execute_line)

Uses file-scope variables: `commands`

### execute_line

```c
static int execute_line(char *line)
```

Defined at lines 386 to 424.

Calls: [find_command](cmdline_main.c.md#find_command)

Called by: [cmdline_ui](cmdline_main.c.md#cmdline_ui)

Calls through [`COMMAND::func`](cmdline_main.c.md#struct-command): no table assigns this field

### cmdline_ui

```c
void * cmdline_ui(void *other)
```

Defined at lines 426 to 453.

Calls: [cmdline_afp_quit_requested](cmdline_afp.c.md#cmdline_afp_quit_requested), [execute_line](cmdline_main.c.md#execute_line), [stripwhite](cmdline_main.c.md#stripwhite)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `running`

### ending

```c
static void ending(void)
```

Defined at lines 455 to 464.

Calls: [cmdline_afp_exit](cmdline_afp.c.md#cmdline_afp_exit), [tty_reset](cmdline_main.c.md#tty_reset)

Called by: [earlyexit_handler](cmdline_main.c.md#earlyexit_handler)

Uses file-scope variables: `full_url` in [cmdline/cmdline_afp.c](cmdline_afp.c.md)

### earlyexit_handler

```c
void earlyexit_handler(int signum)
```

Defined at lines 468 to 487.

Calls: [ending](cmdline_main.c.md#ending), [tty_reset](cmdline_main.c.md#tty_reset)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `interrupt_count`

### usage

```c
static void usage(void)
```

Defined at lines 492 to 519.

Print afpcmd's usage text.

Called by: [main](cmdline_main.c.md#main)

### main

```c
int main(int argc, char *argv[])
```

Defined at lines 529 to 763.

Run afpcmd: read the options, then transfer files or take commands.

Parameters:
* `argc`: argument count
* `argv`: the arguments

Returns: the exit status

Calls: [afp_parse_version](../lib/utils.c.md#afp_parse_version), [afp_sl_url_clear](../daemon/stateless.c.md#afp_sl_url_clear), [afp_sl_url_init](../daemon/stateless.c.md#afp_sl_url_init), [afp_sl_url_parse](../daemon/stateless.c.md#afp_sl_url_parse), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [cmdline_afp_exit](cmdline_afp.c.md#cmdline_afp_exit), [cmdline_afp_setup](cmdline_afp.c.md#cmdline_afp_setup), [cmdline_afp_setup_logging](cmdline_afp.c.md#cmdline_afp_setup_logging), [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [cmdline_discover_url](discover.c.md#cmdline_discover_url), [cmdline_log_metadata_mode](cmdline_afp.c.md#cmdline_log_metadata_mode), [cmdline_parse_log_level](cmdline_main.c.md#cmdline_parse_log_level), [cmdline_set_locking](cmdline_afp.c.md#cmdline_set_locking), [cmdline_set_log_level](cmdline_afp.c.md#cmdline_set_log_level), [cmdline_set_metadata_mode](cmdline_afp.c.md#cmdline_set_metadata_mode), [cmdline_set_verbose](cmdline_afp.c.md#cmdline_set_verbose), [cmdline_ui](cmdline_main.c.md#cmdline_ui), [earlyexit_handler](cmdline_main.c.md#earlyexit_handler), [initialize_readline](cmdline_main.c.md#initialize_readline), [tty_reset](cmdline_main.c.md#tty_reset), [usage](cmdline_main.c.md#usage)

Uses file-scope variables: `save_termios`

# Types

### struct COMMAND

Defined at line 85.
* `char * name`
* `int(* func`: Called through by [execute_line](cmdline_main.c.md#execute_line).
* `char * doc`
* `int thread`

# Macros

* Undocumented: `whitespace`

# File-scope variables

`interrupt_count`, `running`, `save_termios`
