/*!
 * @file
 * @brief afpfsd's IPC: its socket, commands, requests and response
 *
 * afpfsd's IPC wire format, and the interface of fuse_ipc.c.
 * Lane: control.
 * Northbound: the command line of client.c.
 * Southbound: afpfsd's manager and mount daemons.
 */

#ifndef NETATALK_CLIENT_FUSE_IPC_H
#define NETATALK_CLIENT_FUSE_IPC_H

#include <sys/types.h>

#include <limits.h>
#include <stddef.h>
#include <string.h>

#include "netatalk-client/types.h"

#define AFPFSD_IPC_SOCKET_PATH "/tmp/afp_server"

#define AFPFSD_IPC_MAX_RESPONSE 16384
#define AFPFSD_IPC_MOUNTPOINT_LEN 255
#define AFPFSD_IPC_FUSE_OPTIONS_LEN 256

/* FUSE manager daemon command codes. */
#define AFPFSD_IPC_COMMAND_MOUNT 1
#define AFPFSD_IPC_COMMAND_STATUS 4
#define AFPFSD_IPC_COMMAND_UNMOUNT 6
#define AFPFSD_IPC_COMMAND_SUSPEND 8
#define AFPFSD_IPC_COMMAND_RESUME 9
#define AFPFSD_IPC_COMMAND_PING 11
#define AFPFSD_IPC_COMMAND_EXIT 12
#define AFPFSD_IPC_COMMAND_SPAWN_MOUNT 100

/* FUSE manager daemon result codes. */
#define AFPFSD_IPC_RESULT_OK 0
#define AFPFSD_IPC_RESULT_ERROR 1
/* Unmounted, with written bytes the server did not acknowledge */
#define AFPFSD_IPC_RESULT_UNMOUNTED_LOST 2

struct afpfsd_ipc_resume_request {
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
};

struct afpfsd_ipc_suspend_request {
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
};

struct afpfsd_ipc_unmount_request {
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
    /* 1 for a foreground stop's, which waits out a start or a suspend */
    unsigned char unrefusable;
};

/* The volume options' bits below the counts carry VOLUME_EXTRA_FLAGS_*, the
 * top bits the counts, each as its count plus one, 0 for one not given */
#define AFPFSD_IPC_COUNTS_SHIFT 10
#define AFPFSD_IPC_FLAGS_MASK ((1U << AFPFSD_IPC_COUNTS_SHIFT) - 1)

/* The mount options that take a count, in afpfsd_ipc_counts[]' order */
enum {
    AFPFSD_IPC_READAHEAD,
    AFPFSD_IPC_WRITEBEHIND,
    AFPFSD_IPC_PREFETCH,
    AFPFSD_IPC_COUNTS
};

/* A count's option: its name and unit, its bits, its bounds, and the count
 * of a mount without it */
struct afpfsd_ipc_count {
    const char *name;
    const char *unit;
    unsigned int shift;
    unsigned int mask;
    unsigned int least;
    unsigned int most;
    unsigned int by_default;
};

extern const struct afpfsd_ipc_count afpfsd_ipc_counts[AFPFSD_IPC_COUNTS];

struct afpfsd_ipc_mount_request {
    /* This is a raw process-to-process message.  url.path is always NULL on
     * the wire: FUSE mounts address a volume, not a URL subdirectory. */
    struct afpc_url url;
    unsigned int uam_mask;
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
    unsigned int volume_options;
    unsigned int map;
    int changeuid;
    char fuse_options[AFPFSD_IPC_FUSE_OPTIONS_LEN];
};

struct afpfsd_ipc_status_request {
    char volumename[AFPC_VOLUME_NAME_UTF8_LEN];
    char servername[AFPC_SERVER_NAME_UTF8_LEN];
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
};

struct afpfsd_ipc_spawn_mount_request {
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
    char socket_id[PATH_MAX];
    char volumename[AFPC_VOLUME_NAME_UTF8_LEN];
};

struct afpfsd_ipc_response {
    char result;
    unsigned int len;
};

/* Read or write an entire IPC message, retrying interrupted syscalls. */
int afpfsd_ipc_write_all(int fd, const void *buffer, size_t length);
int afpfsd_ipc_read_all(int fd, void *buffer, size_t length);

/* The user the listener on a connected socket runs as. */
int afpfsd_ipc_peer_uid(int fd, uid_t *uid);

/* field must be the array itself: its sizeof bounds the search. */
#define AFPFSD_IPC_FIELD_ENDS(field) \
    (memchr((field), '\0', sizeof(field)) != NULL)

int afpfsd_ipc_command_valid(const char *command);

void afpfsd_ipc_set_count(unsigned int *options, unsigned int option,
                          unsigned int count);
unsigned int afpfsd_ipc_count(unsigned int options, unsigned int option);

#endif
