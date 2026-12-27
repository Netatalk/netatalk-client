---
type: Build Record
title: "Build record"
description: "Netatalk Client commit 7bdddf39ab8d rendered by process:okf-from-doxygen/1 from Doxygen 1.15.0."
resource: "https://github.com/Netatalk/netatalk-client/commit/7bdddf39ab8d9af7f33bf75befda17c295b36635"
tags: ["build"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

# Source

* Commit: [7bdddf39ab8d9af7f33bf75befda17c295b36635](https://github.com/Netatalk/netatalk-client/commit/7bdddf39ab8d9af7f33bf75befda17c295b36635), committed 2026-12-27T16:23:31+01:00
* Scanned directories: `cmdline`, `common`, `control`, `daemon`, `discovery`, `fuse`, `include`, `lib`
* Doxygen: 1.15.0, configured from `docs/Doxyfile.in` with XML output and reference relations

# Preprocessor view

Conditional code is included as if these macros were defined, so the graph's definitions reflect a Linux build with every optional feature on and every discovery backend; call and use edges come from every branch of a body:

`"FUSE_MAKE_VERSION(maj,min)=((maj)*100+(min))"`, `"_U_="`, `"__attribute__(x)="`, `AFP_FUSE_COPY_FILE_RANGE=1`, `AFP_READDIRPLUS=1`, `FUSE_NEW_API=1`, `FUSE_USE_VERSION=35`, `FUSE_VERSION=318`, `HAVE_AFPC_FS=1`, `HAVE_DNSSD_GETADDRINFO=1`, `HAVE_EXPLICIT_BZERO=1`, `HAVE_FUSE_COPY_FILE_RANGE=1`, `HAVE_FUSE_INVALIDATE_PATH=1`, `HAVE_LIBBSD=1`, `HAVE_LIBFUSE=1`, `HAVE_LIBGCRYPT=1`, `HAVE_LIBREADLINE=1`, `HAVE_SYS_XATTR_H=1`, `__GLIBC__=2`, `__linux__=1`

# Counts

* Files: 114
* Subsystems: 9
* Functions: 1195
* Documented functions: 655
* Types: 153
* Function tables: 19
* Call edges: 2801
* Variable-use edges: 417
* Table edges: 126
* Dispatch edges: 25
* Fields called through: 11
* Documented-reference edges: 143
* Graph edges: 3888

# Edge kinds

* include: a file includes a project header
* call: a function body references another function
* table: a variable initializer names a function (dispatch and operation tables); for a single structure of a type defined in the scanned sources, the edge carries the field, one edge for each field the function fills
* dispatch: a function body calls through a function-pointer field of a structure; one edge per function a single-structure table assigns to that field
* use: a function body references a file-scope variable
* doc: a Doxygen comment references a function

Doxygen records call edges from function bodies by name. A function whose address is taken inside another body appears as a callee of that body, which is the registration site rather than the eventual caller. A call through a function-pointer field reaches every function any table assigns to the field, so dispatch edges are candidates; a field filled by code, or by an array of structures, has no dispatch edge.
