# src/fuse

* [client.c](client.c.md) - afpc fs and mount_afpfs, the command-line clients of afpfsd
* [commands.c](commands.c.md) - A mount daemon's commands, and the threads of its FUSE mounts.
* [commands.h](commands.h.md) - afpfsd's registration with the library, and its log settings
* [daemon.c](daemon.c.md) - The FUSE manager daemon and a mount's daemon.
* [daemon.h](daemon.h.md) - afpfsd's loop, listener and mounts, as its commands use them
* [fuse_error.c](fuse_error.c.md) - libfuse's error output for a mount's client, and mount error text
* [fuse_error.h](fuse_error.h.md) - libfuse's captured errors and the text of mount errors
* [fuse_fs.c](fuse_fs.c.md) - The FUSE operations of a mounted AFP volume.
* [fuse_fs.h](fuse_fs.h.md) - The entry to a mount's FUSE loop.
* [fuse_ipc.c](fuse_ipc.c.md) - afpfsd's IPC messages: whole reads and writes, and a command's check
* [fuse_ipc.h](fuse_ipc.h.md) - afpfsd's IPC: its socket, commands, requests and response
