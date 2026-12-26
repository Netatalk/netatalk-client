# src/daemon

* [commands.c](commands.c.md) - The command handlers of afpsld, the stateless daemon.
* [commands.h](commands.h.md) - afpsld's command entry and its attach of a volume
* [daemon.c](daemon.c.md) - afpsld's entry point: its options, its fork, its listener and its log
* [daemon.h](daemon.h.md) - The event loop's and afpsld's calls that the command handlers make.
* [daemon_client.c](daemon_client.c.md) - afpsld's client connections: pool, hand-over, answers and heartbeats
* [daemon_client.h](daemon_client.h.md) - afpsld's record of a client connection, and the pool's calls
* [metadata.c](metadata.c.md) - libafpsl's metadata transfers and the local metadata stores
* [metadata.h](metadata.h.md) - The local metadata stores of libafpsl.
* [stateless.c](stateless.c.md) - libafpsl's calls to afpsld, and its URL, UAM and log helpers
* [stateless_internal.h](stateless_internal.h.md) - libafpsl's reading of an answer from afpsld
* [stateless_ipc.h](stateless_ipc.h.md) - afpsld's IPC protocol: its commands, results, requests and answers
