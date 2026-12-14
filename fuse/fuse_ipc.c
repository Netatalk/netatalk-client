/*
 *  fuse_ipc.c - FUSE manager IPC helpers
 *
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief afpfsd's IPC messages: whole reads and writes, a command's check, a
 *        mount's counts, and the user a socket's listener runs as
 *
 * Common to the FUSE front end, and outside AFP: IPC messages and their check.
 * Lane: control.
 * Northbound: afpfsd's processes and their command line.
 * Southbound: the kernel's UNIX sockets.
 */

#ifdef HAVE_GETPEERUCRED
#include <ucred.h>
#endif

#include <sys/socket.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "lib/afp_internal.h"
#include "lib/mapping.h"

#include "fuse_ipc.h"

/* Each count's place in the volume options, the prefetch's the lowest */
#define AFPFSD_IPC_READAHEAD_SHIFT 25
#define AFPFSD_IPC_WRITEBEHIND_SHIFT 18
#define AFPFSD_IPC_PREFETCH_SHIFT AFPFSD_IPC_COUNTS_SHIFT
#define AFPFSD_IPC_REQUESTS_MASK 0x7FU
#define AFPFSD_IPC_PREFETCH_MASK 0xFFU

const struct afpfsd_ipc_count afpfsd_ipc_counts[AFPFSD_IPC_COUNTS] = {
    [AFPFSD_IPC_READAHEAD] = {
        "readahead", "requests", AFPFSD_IPC_READAHEAD_SHIFT,
        AFPFSD_IPC_REQUESTS_MASK, 0, AFP_READAHEAD_MAX, AFP_READAHEAD_DEFAULT
    },
    [AFPFSD_IPC_WRITEBEHIND] = {
        "writebehind", "requests", AFPFSD_IPC_WRITEBEHIND_SHIFT,
        AFPFSD_IPC_REQUESTS_MASK, 0, AFP_WRITEBEHIND_MAX,
        AFP_WRITEBEHIND_DEFAULT
    },
    [AFPFSD_IPC_PREFETCH] = {
        "prefetch", "quanta", AFPFSD_IPC_PREFETCH_SHIFT,
        AFPFSD_IPC_PREFETCH_MASK, 1, AFP_PREFETCH_MAX, AFP_PREFETCH_DEFAULT
    },
};

/*!
 * @brief Write a whole IPC message, retrying interrupted writes
 *
 * @param[in] fd      the connection
 * @param[in] buffer  the message
 * @param[in] length  its bytes
 * @returns 0, or -1 when a write fails or writes nothing
 */
int afpfsd_ipc_write_all(int fd, const void *buffer, size_t length)
{
    const char *cursor = buffer;

    while (length != 0) {
        ssize_t written = write(fd, cursor, length);

        if (written < 0 && errno == EINTR) {
            continue;
        }

        if (written <= 0) {
            return -1;
        }

        cursor += written;
        length -= (size_t)written;
    }

    return 0;
}

/*!
 * @brief Read a whole IPC message, retrying interrupted reads
 *
 * @param[in]  fd      the connection
 * @param[out] buffer  receives the message
 * @param[in]  length  its bytes
 * @returns 0, or -1 when a read fails or the connection ends first
 */
int afpfsd_ipc_read_all(int fd, void *buffer, size_t length)
{
    char *cursor = buffer;

    while (length != 0) {
        ssize_t received = read(fd, cursor, length);

        if (received < 0 && errno == EINTR) {
            continue;
        }

        if (received <= 0) {
            return -1;
        }

        cursor += received;
        length -= (size_t)received;
    }

    return 0;
}

/*!
 * @brief Find the user the listener on a connected socket runs as
 *
 * The kernel keeps the listener's effective user from its listen(), so it
 * tells a daemon from a socket another user put at the daemon's path.
 *
 * @param[in]  fd   the connected socket
 * @param[out] uid  receives the listener's effective user
 * @returns 0, or -1 when the kernel does not say
 */
int afpfsd_ipc_peer_uid(int fd, uid_t *uid)
{
#if defined(HAVE_GETPEEREID)
    gid_t egid;
    return getpeereid(fd, uid, &egid) == 0 ? 0 : -1;
#elif defined(HAVE_GETPEERUCRED)
    ucred_t *cred = NULL;

    if (getpeerucred(fd, &cred) != 0) {
        return -1;
    }

    *uid = ucred_geteuid(cred);
    ucred_free(cred);
    return 0;
#else
    struct ucred cred;
    socklen_t length = sizeof(cred);

    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &length) != 0) {
        return -1;
    }

    *uid = cred.uid;
    return 0;
#endif
}

/*!
 * @brief Test whether a mount daemon's whole command holds values it can use
 *
 * Each text field of the request ends within its size, and a mount's
 * mapping is one of AFP_MAPPING_*.
 *
 * @param[in] command  the command byte, then the whole request
 * @returns 1 for a command the daemon can use, 0 otherwise
 */
int afpfsd_ipc_command_valid(const char *command)
{
    switch ((unsigned char) command[0]) {
    case AFPFSD_IPC_COMMAND_MOUNT: {
        struct afpfsd_ipc_mount_request r;
        memcpy(&r, command + 1, sizeof(r));
        return r.map <= AFP_MAPPING_NAME
               && AFPFSD_IPC_FIELD_ENDS(r.mountpoint)
               && AFPFSD_IPC_FIELD_ENDS(r.fuse_options)
               && AFPFSD_IPC_FIELD_ENDS(r.url.username)
               && AFPFSD_IPC_FIELD_ENDS(r.url.uamname)
               && AFPFSD_IPC_FIELD_ENDS(r.url.password)
               && AFPFSD_IPC_FIELD_ENDS(r.url.servername)
               && AFPFSD_IPC_FIELD_ENDS(r.url.volumename)
               && AFPFSD_IPC_FIELD_ENDS(r.url.zone)
               && AFPFSD_IPC_FIELD_ENDS(r.url.volpassword);
    }

    case AFPFSD_IPC_COMMAND_STATUS: {
        struct afpfsd_ipc_status_request r;
        memcpy(&r, command + 1, sizeof(r));
        return AFPFSD_IPC_FIELD_ENDS(r.volumename)
               && AFPFSD_IPC_FIELD_ENDS(r.servername)
               && AFPFSD_IPC_FIELD_ENDS(r.mountpoint);
    }

    case AFPFSD_IPC_COMMAND_UNMOUNT: {
        struct afpfsd_ipc_unmount_request r;
        memcpy(&r, command + 1, sizeof(r));
        return AFPFSD_IPC_FIELD_ENDS(r.mountpoint);
    }

    case AFPFSD_IPC_COMMAND_SUSPEND: {
        struct afpfsd_ipc_suspend_request r;
        memcpy(&r, command + 1, sizeof(r));
        return AFPFSD_IPC_FIELD_ENDS(r.mountpoint);
    }

    case AFPFSD_IPC_COMMAND_RESUME: {
        struct afpfsd_ipc_resume_request r;
        memcpy(&r, command + 1, sizeof(r));
        return AFPFSD_IPC_FIELD_ENDS(r.mountpoint);
    }

    default:
        return 1;
    }
}

/*!
 * @brief Put a mount option's count into a request's volume options, over
 *        any count of it given before
 *
 * @param[in,out] options  the volume options
 * @param[in]     option   the option, below AFPFSD_IPC_COUNTS
 * @param[in]     count    the count, within the option's bounds
 */
void afpfsd_ipc_set_count(unsigned int *options, unsigned int option,
                          unsigned int count)
{
    const struct afpfsd_ipc_count *c = &afpfsd_ipc_counts[option];
    *options = (*options & ~(c->mask << c->shift))
               | ((count + 1) << c->shift);
}

/*!
 * @brief Take a mount option's count from a request's volume options
 *
 * @param[in] options  the volume options
 * @param[in] option   the option, below AFPFSD_IPC_COUNTS
 * @returns the count given, or the option's default for none and for one out
 *          of its bounds
 */
unsigned int afpfsd_ipc_count(unsigned int options, unsigned int option)
{
    const struct afpfsd_ipc_count *c = &afpfsd_ipc_counts[option];
    unsigned int field = options >> c->shift & c->mask;
    return field != 0 && field - 1 >= c->least && field - 1 <= c->most
           ? field - 1 : c->by_default;
}
