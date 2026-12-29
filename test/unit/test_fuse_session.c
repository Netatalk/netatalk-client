/*
 * test_fuse_session.c: the FUSE front end's answers over a session on a
 * socket, served as /dev/fd/N
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the FUSE front end on the fake server, through a socket
 *        as the kernel's side, each session ending with no counted work left
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "afp_fake_server.h"
#include "fuse/fuse_error.h"
#include "fuse/fuse_fs.h"
#include "fuse/fuse_ino.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/forklist.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "lib/rings.h"
#include "lib/testpoint.h"
#include "lib/xattr.h"
#include "path_forms.h"
#include "points.h"
#include "tap.h"

#ifndef __APPLE__

/* The file the requests ask about, in the root */
#define FILE_NODE 40

/* A file named "café", which the kernel may send decomposed, and the
 * spelling a listing gives */
#define NAMED_NODE 41
#define NAME_DECOMPOSED "cafe\xcc\x81"
#define NAME_PRECOMPOSED "caf\xc3\xa9"

#define ROOT_INODE 1

/* The kernel protocol's operations the cases send */
#define OP_LOOKUP 1
#define OP_GETATTR 3
#define OP_SETATTR 4
#define OP_READLINK 5
#define OP_SYMLINK 6
#define OP_MKNOD 8
#define OP_MKDIR 9
#define OP_UNLINK 10
#define OP_RMDIR 11
#define OP_RENAME 12
#define OP_OPEN 14
#define OP_READ 15
#define OP_STATFS 17
#define OP_RELEASE 18
#define OP_SETXATTR 21
#define OP_GETXATTR 22
#define OP_LISTXATTR 23
#define OP_REMOVEXATTR 24
#define OP_INIT 26
#define OP_OPENDIR 27
#define OP_RELEASEDIR 29
#define OP_CREATE 35
#define OP_DESTROY 38
#define OP_READDIRPLUS 44
#define OP_RENAME2 45

/* renameat2(2)'s exchange of two names */
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif

/* The read cases' quantum, and the largest read answer the harness takes */
#define READ_QUANTUM (64U * 1024U)

/*! @brief A request's header, the kernel protocol's fuse_in_header */
struct wire_in {
    uint32_t len;
    uint32_t opcode;
    uint64_t unique;
    uint64_t nodeid;
    uint32_t uid;
    uint32_t gid;
    uint32_t pid;
    uint16_t total_extlen;
    uint16_t padding;
};

/*! @brief An answer's header, fuse_out_header */
struct wire_out {
    uint32_t len;
    int32_t error;
    uint64_t unique;
};

/*! @brief FUSE_INIT's argument, fuse_init_in */
struct wire_init {
    uint32_t major;
    uint32_t minor;
    uint32_t max_readahead;
    uint32_t flags;
    uint32_t flags2;
    uint32_t unused[11];
};

/*! @brief FUSE_GETATTR's argument, fuse_getattr_in */
struct wire_getattr {
    uint32_t getattr_flags;
    uint32_t dummy;
    uint64_t fh;
};

/*! @brief FUSE_MKNOD's argument, fuse_mknod_in, before the name */
struct wire_mknod {
    uint32_t mode;
    uint32_t rdev;
    uint32_t umask;
    uint32_t padding;
};

/*! @brief FUSE_RENAME2's argument, fuse_rename2_in, before the two names;
 *         FUSE_RENAME's is its first member alone */
struct wire_rename {
    uint64_t newdir;
    uint32_t flags;
    uint32_t padding;
};

/*! @brief FUSE_MKDIR's argument, fuse_mkdir_in, before the name */
struct wire_mkdir {
    uint32_t mode;
    uint32_t umask;
};

/*! @brief FUSE_CREATE's argument, fuse_create_in, before the name */
struct wire_create {
    uint32_t flags;
    uint32_t mode;
    uint32_t umask;
    uint32_t open_flags;
};

/*! @brief FUSE_GETXATTR's and FUSE_LISTXATTR's argument and answer */
struct wire_xattr {
    uint32_t size;
    uint32_t padding;
};

/*! @brief FUSE_OPEN's and FUSE_OPENDIR's argument, fuse_open_in */
struct wire_open {
    uint32_t flags;
    uint32_t open_flags;
};

/*! @brief FUSE_READ's and FUSE_READDIRPLUS's argument, fuse_read_in */
struct wire_read {
    uint64_t fh;
    uint64_t offset;
    uint32_t size;
    uint32_t read_flags;
    uint64_t lock_owner;
    uint32_t flags;
    uint32_t padding;
};

/*! @brief FUSE_RELEASE's and FUSE_RELEASEDIR's argument, fuse_release_in */
struct wire_release {
    uint64_t fh;
    uint32_t flags;
    uint32_t release_flags;
    uint64_t lock_owner;
};

/* fuse_open_out's flags: FOPEN_DIRECT_IO, whose reads and writes pass the
 * page cache, and FOPEN_KEEP_CACHE, which keeps the file's pages */
#define OPEN_DIRECT_IO (1U << 0)
#define OPEN_KEEP_CACHE (1U << 1)

/*! @brief FUSE_SETATTR's argument, fuse_setattr_in */
struct wire_setattr {
    uint32_t valid;
    uint32_t padding;
    uint64_t fh;
    uint64_t size;
    uint64_t lock_owner;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t atimensec;
    uint32_t mtimensec;
    uint32_t ctimensec;
    uint32_t mode;
    uint32_t unused4;
    uint32_t uid;
    uint32_t gid;
    uint32_t unused5;
};

/* fuse_setattr_in's valid bits FATTR_ATIME and FATTR_MTIME */
#define SET_ATIME (1U << 4)
#define SET_MTIME (1U << 5)

/* Offsets in a READDIRPLUS entry, which starts with fuse_entry_out's node ID:
 * fuse_dirent's ino (d_ino), name length and name */
#define DIRENTPLUS_INO_AT 128U
#define DIRENTPLUS_NAMELEN_AT 144U
#define DIRENTPLUS_NAME_AT 152U

/* Offsets past an answer's header: fuse_attr's ino, after fuse_attr_out's
 * valid times, and fuse_kstatfs's blocks, its first member */
#define ATTR_INO_AT 16U
#define STATFS_BLOCKS_AT 0U

/*! @brief A session of the front end, served on a thread of its own */
struct session {
    struct afp_volume *volume;
    int single;             /*!< whether the loop runs under -s */
    char mountpoint[32];    /*!< /dev/fd/N of the session's end */
    int kernel;             /*!< the test's end, the kernel's side */
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t ended;
    int done;               /*!< whether afp_fuse_main() returned */
    int result;             /*!< afp_fuse_main()'s answer */
    uint64_t unique;        /*!< the last request's number */
    uint32_t readahead;     /*!< FUSE_INIT's answer's max_readahead */
};

/* The read-ahead the test's FUSE_INIT offers, as the kernel's */
static uint32_t init_offer = 128U * 1024U;

/* The mount's -o option, or NULL */
static char *mount_o;
static int mount_locks;

#if defined(__linux__) || defined(__FreeBSD__)
/* The kernel the front end finds, which a case sets: Linux's release, and
 * FreeBSD's number */
static const char *kernel_release = "7.0.0";
static int kernel_number = 1501000;
#endif

#ifdef __linux__
/*!
 * @brief The front end's uname(2)
 *
 * @param[out] name  receives kernel_release
 * @returns 0
 */
int uname(struct utsname *name)
{
    memset(name, 0, sizeof(*name));
    snprintf(name->release, sizeof(name->release), "%s", kernel_release);
    return 0;
}
#endif

#ifdef __FreeBSD__
/*!
 * @brief The front end's getosreldate(3)
 *
 * @returns kernel_number
 */
int getosreldate(void)
{
    return kernel_number;
}
#endif

/* The cache's clock, which a case moves past a record's life */
static time_t case_now = 1000;

/*!
 * @brief The cases' clock
 *
 * @returns case_now
 */
static time_t case_clock(void)
{
    return __atomic_load_n(&case_now, __ATOMIC_RELAXED);
}

static pthread_mutex_t loop_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t loop_cond = PTHREAD_COND_INITIALIZER;
static int loop_returned;

/*!
 * @brief Note the line the FUSE thread logs as its loop returns, and swallow
 *        the library's log lines, which would land in the TAP stream
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   the line
 */
static void quiet_log(void *priv, enum logtypes logtype, int loglevel,
                      const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;

    if (strncmp(message, "*** fuse loop returned",
                sizeof("*** fuse loop returned") - 1U) == 0) {
        pthread_mutex_lock(&loop_lock);
        loop_returned = 1;
        pthread_cond_broadcast(&loop_cond);
        pthread_mutex_unlock(&loop_lock);
    }
}

/*!
 * @brief Wait for the FUSE loop's return, at most the fake server's dead wait
 *
 * @returns 1 once it returned, else 0
 */
static int await_loop_return(void)
{
    struct timespec until;
    int returned;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&loop_lock);

    while (!loop_returned && waited == 0) {
        waited = pthread_cond_timedwait(&loop_cond, &loop_lock, &until);
    }

    returned = loop_returned;
    pthread_mutex_unlock(&loop_lock);
    return returned;
}

static struct libafpclient quiet_client = {
    .log_for_client = quiet_log,
};

/*!
 * @brief Serve the session's mount until its end
 *
 * @param[in,out] arg  the struct session
 * @returns NULL
 */
static void *serve_session(void *arg)
{
    struct session *s = arg;
    char a0[] = "afpfs";
    char a1[] = "-f";
    char a2[] = "-s";
    char a3[] = "-o";
    char *argv[7] = { a0, a1 };
    int argc = 2;
    int ret;

    if (s->single) {
        argv[argc++] = a2;
    }

    if (mount_o) {
        argv[argc++] = a3;
        argv[argc++] = mount_o;
    }

    argv[argc++] = s->mountpoint;
    ret = afp_fuse_main(argc, argv, s->volume);
    pthread_mutex_lock(&s->lock);
    s->result = ret;
    s->done = 1;
    pthread_cond_broadcast(&s->ended);
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

/*!
 * @brief Send a request on the kernel's side
 *
 * @param[in,out] s       the session
 * @param[in]     opcode  the operation
 * @param[in]     nodeid  its inode
 * @param[in]     arg     its argument, or NULL
 * @param[in]     len     bytes of arg
 * @returns 0, or -1 for a send that failed
 */
static int send_request(struct session *s, uint32_t opcode, uint64_t nodeid,
                        const void *arg, size_t len)
{
    unsigned char frame[256];
    struct wire_in in;

    if (sizeof(in) + len > sizeof(frame)) {
        return -1;
    }

    memset(&in, 0, sizeof(in));
    in.len = (uint32_t)(sizeof(in) + len);
    in.opcode = opcode;
    in.unique = ++s->unique;
    in.nodeid = nodeid;
    in.uid = (uint32_t) getuid();
    in.gid = (uint32_t) getgid();
    in.pid = (uint32_t) getpid();
    memcpy(frame, &in, sizeof(in));

    if (len) {
        memcpy(frame + sizeof(in), arg, len);
    }

    return send(s->kernel, frame, in.len, 0) == (ssize_t) in.len ? 0 : -1;
}

/*!
 * @brief Read a request's answer, at most the fake server's dead wait
 *
 * @param[in,out] s       the session
 * @param[in]     unique  the request's number, s->unique for the last one
 * @param[out]    body    receives the answer past its header
 * @param[in]     size    bytes of body
 * @returns the answer's error, 0 or a negative errno, or 1 for no answer or
 *          another request's
 */
static int read_answer(struct session *s, uint64_t unique, void *body,
                       size_t size)
{
    /* A read's answer and its header; the cases read from one thread */
    static unsigned char frame[READ_QUANTUM + 4096];
    struct wire_out out;
    struct pollfd p = { .fd = s->kernel, .events = POLLIN };
    ssize_t got;

    if (poll(&p, 1, AFP_FAKE_SERVER_DEAD_WAIT * 1000) != 1) {
        return 1;
    }

    got = recv(s->kernel, frame, sizeof(frame), 0);

    if (got < (ssize_t) sizeof(out)) {
        return 1;
    }

    memcpy(&out, frame, sizeof(out));

    if (out.unique != unique || out.len != (uint32_t) got) {
        return 1;
    }

    memset(body, 0, size);
    memcpy(body, frame + sizeof(out),
           (size_t) got - sizeof(out) < size ? (size_t) got - sizeof(out)
           : size);
    return out.error;
}

/*!
 * @brief Start the front end on a socketpair's end, and send it FUSE_INIT
 *
 * @param[out]    s       the session
 * @param[in,out] volume  the volume
 * @param[in]     single  1 for the loop under -s, 0 for libfuse's threads
 * @returns 0, or -1 when the session does not start
 */
static int session_start(struct session *s, struct afp_volume *volume,
                         int single)
{
    struct wire_init init;
    unsigned char body[64];
    int room = 1 << 20;
    int pair[2];
    memset(s, 0, sizeof(*s));
    s->volume = volume;
    s->single = single;
    pthread_mutex_lock(&loop_lock);
    loop_returned = 0;
    pthread_mutex_unlock(&loop_lock);
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->ended, NULL);

    /* A packet a read, as the FUSE device's */
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
        return -1;
    }

    /* A read's answer and its header in one packet: FreeBSD's largest by
     * default is 64 KiB (net.local.seqpacket.maxseqpacket). */
    for (int i = 0; i < 2; i++) {
        if (setsockopt(pair[i], SOL_SOCKET, SO_SNDBUF, &room, sizeof(room))
                != 0
                || setsockopt(pair[i], SOL_SOCKET, SO_RCVBUF, &room,
                              sizeof(room)) != 0) {
            close(pair[0]);
            close(pair[1]);
            return -1;
        }
    }

    s->kernel = pair[1];
    snprintf(s->mountpoint, sizeof(s->mountpoint), "/dev/fd/%d", pair[0]);

    if (pthread_create(&s->thread, NULL, serve_session, s) != 0) {
        close(pair[0]);
        close(pair[1]);
        return -1;
    }

    memset(&init, 0, sizeof(init));
    init.major = 7;
    init.minor = 31;
    init.max_readahead = init_offer;

    if (send_request(s, OP_INIT, 0, &init, sizeof(init)) != 0
            || read_answer(s, s->unique, body, sizeof(body)) != 0) {
        return -1;
    }

    /* fuse_init_out: major, minor, then max_readahead */
    memcpy(&s->readahead, body + 8, sizeof(s->readahead));
    return 0;
}

/*!
 * @brief Stop the session as an unmount does, leaving its answers to read
 *
 * @param[in,out] s  the session
 */
static void session_stop(struct session *s)
{
    /* As the daemon's unmount: the handle stays valid under the lock. */
    pthread_mutex_lock(&s->volume->startup_mutex);

    if (s->volume->priv) {
        afp_fuse_stop(s->volume->priv);
    }

    pthread_mutex_unlock(&s->volume->startup_mutex);
    /* The session's read then ends the loop, as the device's close does. */
    shutdown(s->kernel, SHUT_WR);
}

/*!
 * @brief Whether the front end has returned
 *
 * @param[in,out] s  the session
 * @returns 1 once afp_fuse_main() returned
 */
static int session_done(struct session *s)
{
    int done;
    pthread_mutex_lock(&s->lock);
    done = s->done;
    pthread_mutex_unlock(&s->lock);
    return done;
}

/*!
 * @brief Wait for the front end's return, at most the fake server's dead wait
 *
 * @param[in,out] s  the session, stopped
 * @returns afp_fuse_main()'s answer, or -1 where it did not return: counted
 *          work left
 */
static int session_wait(struct session *s)
{
    struct timespec until;
    int ret;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&s->lock);

    while (!s->done && waited == 0) {
        waited = pthread_cond_timedwait(&s->ended, &s->lock, &until);
    }

    ret = s->done ? s->result : -1;
    pthread_mutex_unlock(&s->lock);

    if (ret != -1) {
        pthread_join(s->thread, NULL);
        report_fuse_errors(NULL, 1);
        close(s->kernel);
    }

    return ret;
}

/*!
 * @brief Stop the session and wait for the front end's return
 *
 * @param[in,out] s  the session
 * @returns as session_wait()
 */
static int session_end(struct session *s)
{
    session_stop(s);
    return session_wait(s);
}

/*!
 * @brief Read an inode's attributes through the session
 *
 * @param[in,out] s     the session
 * @param[in]     node  the inode
 * @returns the answer's inode, or 0 for an error
 */
static uint64_t getattr_ino(struct session *s, uint64_t node)
{
    struct wire_getattr arg;
    unsigned char body[128];
    uint64_t ino;
    memset(&arg, 0, sizeof(arg));

    if (send_request(s, OP_GETATTR, node, &arg, sizeof(arg)) != 0
            || read_answer(s, s->unique, body, sizeof(body)) != 0) {
        return 0;
    }

    memcpy(&ino, body + ATTR_INO_AT, sizeof(ino));
    return ino;
}

/*!
 * @brief Look a name in the root up through the session
 *
 * @param[in,out] s     the session
 * @param[in]     name  the name, in the kernel's form
 * @returns the entry's inode, the first member of fuse_entry_out, or 0 for
 *          an error
 */
static uint64_t lookup_ino(struct session *s, const char *name)
{
    unsigned char body[160];
    uint64_t ino;

    if (send_request(s, OP_LOOKUP, ROOT_INODE, name, strlen(name) + 1U) != 0
            || read_answer(s, s->unique, body, sizeof(body)) != 0) {
        return 0;
    }

    memcpy(&ino, body, sizeof(ino));
    return ino;
}

/*!
 * @brief Rename a name in the root to another through the session
 *
 * @param[in,out] s       the session
 * @param[in]     opcode  OP_RENAME, or OP_RENAME2 with renameat2(2)'s flags
 * @param[in]     flags   the flags of OP_RENAME2
 * @param[in]     from    the source's name
 * @param[in]     to      the destination's name
 * @returns the answer's error, 0 or a negative errno, or 1 for no answer
 */
static int rename_in_root(struct session *s, uint32_t opcode, uint32_t flags,
                          const char *from, const char *to)
{
    unsigned char arg[128];
    unsigned char body[16];
    struct wire_rename in;
    size_t head = opcode == OP_RENAME2 ? sizeof(in) : sizeof(in.newdir);
    size_t a = strlen(from) + 1U;
    size_t b = strlen(to) + 1U;

    if (head + a + b > sizeof(arg)) {
        return 1;
    }

    memset(&in, 0, sizeof(in));
    in.newdir = ROOT_INODE;
    in.flags = flags;
    memcpy(arg, &in, head);
    memcpy(arg + head, from, a);
    memcpy(arg + head + a, to, b);
    return send_request(s, opcode, ROOT_INODE, arg, head + a + b) != 0 ? 1
           : read_answer(s, s->unique, body, sizeof(body));
}

/*!
 * @brief Send a request in a folder, its fixed argument then its names, and
 *        read its answer
 *
 * @param[in,out] s          the session
 * @param[in]     opcode     the operation
 * @param[in]     parent     the folder's inode
 * @param[in]     head       the fixed argument, or NULL
 * @param[in]     head_len   bytes of head
 * @param[in]     names      the names, each with its NUL
 * @param[in]     names_len  bytes of names
 * @returns the answer's error, 0 or a negative errno, or 1 for no answer
 */
static int named_call(struct session *s, uint32_t opcode, uint64_t parent,
                      const void *head, size_t head_len, const char *names,
                      size_t names_len)
{
    unsigned char arg[128];
    unsigned char body[160];

    if (head_len + names_len > sizeof(arg)) {
        return 1;
    }

    if (head_len) {
        memcpy(arg, head, head_len);
    }

    memcpy(arg + head_len, names, names_len);
    return send_request(s, opcode, parent, arg, head_len + names_len) != 0
           ? 1 : read_answer(s, s->unique, body, sizeof(body));
}

/*!
 * @brief Count the requests the fake server has logged
 *
 * @param[in,out] fake  the fake server
 * @returns how many it logged, at most the log's room
 */
static unsigned int requests_seen(struct afp_fake_server *fake)
{
    unsigned int n;
    pthread_mutex_lock(&fake->lock);
    n = fake->ncommands;
    pthread_mutex_unlock(&fake->lock);
    return n;
}

/*!
 * @brief Read the node IDs and d_ino of a name's READDIRPLUS entries
 *
 * @param[in]  page   the page, zeroed past its end
 * @param[in]  size   bytes of page
 * @param[in]  name   the name
 * @param[out] nodes  receives the first two entries' node IDs
 * @param[out] inos   receives their d_ino
 * @returns how many entries the name has
 */
static unsigned int page_entries(const unsigned char *page, size_t size,
                                 const char *name, uint64_t nodes[2],
                                 uint64_t inos[2])
{
    unsigned int found = 0;

    for (size_t at = 0; at + DIRENTPLUS_NAME_AT <= size;) {
        uint32_t len;
        memcpy(&len, page + at + DIRENTPLUS_NAMELEN_AT, sizeof(len));

        if (len == 0 || at + DIRENTPLUS_NAME_AT + len > size) {
            break;
        }

        if (len == strlen(name)
                && memcmp(page + at + DIRENTPLUS_NAME_AT, name, len) == 0) {
            if (found < 2) {
                memcpy(&nodes[found], page + at, sizeof(nodes[found]));
                memcpy(&inos[found], page + at + DIRENTPLUS_INO_AT,
                       sizeof(inos[found]));
            }

            found++;
        }

        at += DIRENTPLUS_NAME_AT + ((len + 7U) & ~7U);
    }

    return found;
}

/*!
 * @brief Ask an attribute call's length through the session
 *
 * @param[in,out] s       the session
 * @param[in]     opcode  OP_GETXATTR or OP_LISTXATTR
 * @param[in]     name    the attribute's name, or NULL for a list
 * @returns the length, or -1 for an error
 */
static int xattr_length(struct session *s, uint32_t opcode, const char *name)
{
    unsigned char arg[64];
    struct wire_xattr x;
    size_t len = sizeof(x);
    memset(&x, 0, sizeof(x));
    memcpy(arg, &x, sizeof(x));

    if (name) {
        memcpy(arg + len, name, strlen(name) + 1U);
        len += strlen(name) + 1U;
    }

    if (send_request(s, opcode, FILE_NODE, arg, len) != 0
            || read_answer(s, s->unique, &x, sizeof(x)) != 0) {
        return -1;
    }

    return (int) x.size;
}

/*!
 * @brief Shape a fake server of the table: its root holds the file "x" with
 *        an attribute "k", on a volume of 8 GiB with 3 free
 *
 * @param[in,out] fake  the fake server, zeroed with the case's knobs set
 */
static void shape_answers(struct afp_fake_server *fake)
{
    fake->file_params = 1;
    fake->table = 1;
    fake->objects[0].did = AFP_ROOT_DID;
    snprintf(fake->objects[0].name, sizeof(fake->objects[0].name), "x");
    fake->objects[0].cnid = FILE_NODE;
    fake->xattr_value = "value";
    fake->volume_free = 3ULL << 30;
    fake->volume_total = 8ULL << 30;
}

/*!
 * @brief Shape the server and its volume, and read the file's record
 *
 * @param[in,out] server  the server
 * @param[in,out] volume  its volume
 * @returns 0, or -1 when the read fails
 */
static int shape_volume(struct afp_server *server, struct afp_volume *volume)
{
    struct stat st;
    server->server_type = AFPC_SERVER_TYPE_NETATALK;
    volume->attributes |= kSupportsUTF8Names | kSupportsFileIDs
                          | kSupportsExtAttrs;
    volume->mapping = AFP_MAPPING_COMMON;
    return getattr_path(volume, "/x", &st) != 0 ? -1 : 0;
}

/*!
 * @brief Start the fake server on a socket pair, its cache on the cases' clock
 *
 * @param[in,out] fake  the fake server, zeroed with the case's knobs set
 * @returns 0, or -1 when the server or the read fails
 */
static int fake_start(struct afp_fake_server *fake)
{
    shape_answers(fake);

    if (afp_fake_server_start(fake) != 0) {
        return -1;
    }

    fake->volume.cache.clock = case_clock;
    fake->volume.cache.wall = case_clock;

    if (shape_volume(fake->server, &fake->volume) != 0) {
        afp_fake_server_stop(fake);
        return -1;
    }

    return 0;
}

/*!
 * @brief Read a file's bytes through the session and compare them with the
 *        fake server's
 *
 * @param[in,out] s       the session
 * @param[in]     fh      the file's handle
 * @param[in]     offset  where the read starts
 * @param[in]     size    its bytes, at most READ_QUANTUM
 * @returns 0, or -1 where the answer fails or a byte differs
 */
static int read_compared(struct session *s, uint64_t fh, uint64_t offset,
                         uint32_t size)
{
    static unsigned char bytes[READ_QUANTUM];
    struct wire_read in;
    memset(&in, 0, sizeof(in));
    in.fh = fh;
    in.offset = offset;
    in.size = size;

    if (send_request(s, OP_READ, FILE_NODE, &in, sizeof(in)) != 0
            || read_answer(s, s->unique, bytes, size) != 0) {
        return -1;
    }

    for (uint32_t i = 0; i < size; i++) {
        if (bytes[i] != afp_fake_server_byte(offset + i)) {
            return -1;
        }
    }

    return 0;
}

/*!
 * @brief Reads through a window are answered with the file's bytes, and one
 *        held in its release keeps the mount's FUSE_DESTROY waiting
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_destroy_waits_for_a_read_in_its_release(void)
{
    struct afp_fake_server fake;
    struct session s;
    struct wire_open open_in;
    struct wire_release release_in;
    struct pollfd p;
    unsigned char body[64];
    void *handle = NULL;
    unsigned int detached;
    uint64_t fh;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.data_length = 2 * READ_QUANTUM;
    /* The open's node ID and date, the stamp a window opens on */
    fake.params_cnid = FILE_NODE;
    fake.params_date = htonl(1000);
    /* A file with contents, whose length the open answers */
    fake.objects[0].data = 1;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = READ_QUANTUM;

    /* A prefetch of the file's two quanta: a first read at 0 of any size
     * opens the window. */
    if (ml_start_deferred_sender(&fake.volume, 16, 0, 2) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    memset(&open_in, 0, sizeof(open_in));
    open_in.flags = O_RDONLY;

    if (session_start(&s, &fake.volume, 0) != 0) {
        ret = 3;
    } else if (send_request(&s, OP_OPEN, FILE_NODE, &open_in,
                            sizeof(open_in)) != 0
               || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 4;
    } else {
        /* fuse_open_out: the handle first */
        memcpy(&fh, body, sizeof(fh));
        memset(&release_in, 0, sizeof(release_in));
        release_in.fh = fh;
        pthread_mutex_lock(&fake.volume.startup_mutex);
        handle = fake.volume.priv;
        pthread_mutex_unlock(&fake.volume.startup_mutex);
        /* Only a read that closes its window reaches the detach. */
        detached = point_count(AFPC_POINT_AHEAD_DETACH);
        point_hold(AFPC_POINT_AHEAD_DETACH);

        /* The second read spans both quanta; the third, of the file's last
         * bytes, closes the window and is held in its release. */
        if (read_compared(&s, fh, 0, READ_QUANTUM / 2) != 0) {
            ret = 5;
        } else if (rings_windows_taken(fake.server) != 1) {
            ret = 6;
        } else if (read_compared(&s, fh, READ_QUANTUM / 2, READ_QUANTUM) != 0) {
            ret = 7;
        } else if (read_compared(&s, fh, 3 * READ_QUANTUM / 2,
                                 READ_QUANTUM / 2) != 0) {
            ret = 8;
        } else if (afp_fake_server_count(&fake, afpReadExt) != 2) {
            /* The window's two places, and no read sent as asked */
            ret = 9;
        } else if (point_await(AFPC_POINT_AHEAD_DETACH, detached) != 0) {
            ret = 10;
        } else if (send_request(&s, OP_RELEASE, FILE_NODE, &release_in,
                                sizeof(release_in)) != 0
                   || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
            /* The program closes the file, its read still held */
            ret = 11;
        } else if (send_request(&s, OP_DESTROY, FILE_NODE, NULL, 0) != 0) {
            ret = 12;
        } else {
            p.fd = s.kernel;
            p.events = POLLIN;
            p.revents = 0;

            if (poll(&p, 1, 300) != 0) {
                ret = 13;
            }

            /* FUSE_DESTROY clears the handle session_stop() reads, so the
             * loop is stopped here, while the destroy waits. */
            if (handle) {
                afp_fuse_stop(handle);
            }

            point_hold(-1);

            if (ret == 0
                    && read_answer(&s, s.unique, body, sizeof(body)) != 0) {
                ret = 14;
            }
        }

        point_hold(-1);
    }

    if (ret != 3 && session_end(&s) != 0 && ret == 0) {
        ret = 15;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read as asked at its file's end is answered with no error, and
 *        one the server refuses with the refusal's error
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_at_the_end_or_refused(void)
{
    struct afp_fake_server fake;
    struct session s;
    struct wire_open open_in;
    struct wire_read read_in;
    struct wire_release release_in;
    unsigned char body[64];
    uint64_t fh;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.data_length = READ_QUANTUM;
    fake.params_cnid = FILE_NODE;
    fake.objects[0].data = 1;

    /* The mount has no window, so both reads go as asked. */
    if (fake_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = READ_QUANTUM;
    memset(&open_in, 0, sizeof(open_in));
    open_in.flags = O_RDONLY;

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (send_request(&s, OP_OPEN, FILE_NODE, &open_in, sizeof(open_in)) != 0
            || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 3;
    } else {
        /* fuse_open_out: the handle first */
        memcpy(&fh, body, sizeof(fh));
        memset(&read_in, 0, sizeof(read_in));
        read_in.fh = fh;
        read_in.offset = READ_QUANTUM;
        read_in.size = 4096;

        if (send_request(&s, OP_READ, FILE_NODE, &read_in,
                         sizeof(read_in)) != 0
                || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
            ret = 4;
        } else {
            afp_fake_server_refuse(&fake, afpReadExt);
            read_in.offset = 0;

            if (send_request(&s, OP_READ, FILE_NODE, &read_in,
                             sizeof(read_in)) != 0
                    || read_answer(&s, s.unique, body, sizeof(body))
                    != -EACCES) {
                ret = 5;
            }
        }

        memset(&release_in, 0, sizeof(release_in));
        release_in.fh = fh;

        if ((send_request(&s, OP_RELEASE, FILE_NODE, &release_in,
                          sizeof(release_in)) != 0
                || read_answer(&s, s.unique, body, sizeof(body)) != 0)
                && ret == 0) {
            ret = 6;
        }
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A read as asked that fails after some bytes is answered with its
 *        error, not the bytes, which the kernel would take for the end
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_read_failing_after_bytes_answers_its_error(void)
{
    struct afp_fake_server fake;
    struct session s;
    struct wire_open open_in;
    struct wire_read read_in;
    struct wire_release release_in;
    unsigned char body[64];
    uint64_t fh;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.data_length = 4 * READ_QUANTUM;
    fake.params_cnid = FILE_NODE;
    fake.objects[0].data = 1;
    /* The second FPReadExt answers nothing and the third is refused. */
    fake.read_empty = 1;
    fake.read_empty_skip = 1;
    fake.refuse = afpReadExt;
    fake.refuse_skip = 2;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    fake.server->quantum = READ_QUANTUM;
    memset(&open_in, 0, sizeof(open_in));
    open_in.flags = O_RDONLY;

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (send_request(&s, OP_OPEN, FILE_NODE, &open_in, sizeof(open_in)) != 0
            || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 3;
    } else {
        /* fuse_open_out: the handle first */
        memcpy(&fh, body, sizeof(fh));
        memset(&read_in, 0, sizeof(read_in));
        read_in.fh = fh;
        read_in.size = 2 * READ_QUANTUM;

        if (send_request(&s, OP_READ, FILE_NODE, &read_in,
                         sizeof(read_in)) != 0
                || read_answer(&s, s.unique, body, sizeof(body))
                != -EACCES) {
            ret = 4;
        }

        memset(&release_in, 0, sizeof(release_in));
        release_in.fh = fh;

        if ((send_request(&s, OP_RELEASE, FILE_NODE, &release_in,
                          sizeof(release_in)) != 0
                || read_answer(&s, s.unique, body, sizeof(body)) != 0)
                && ret == 0) {
            ret = 5;
        }
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Start a fake server of the table on a listener, whose session a
 *        reconnect finds again, and attach its volume as a guest's
 *
 * @param[in,out] fake    the fake server, zeroed with the case's knobs set
 * @param[out]    volume  receives the volume
 * @returns the connected server, held for the case, or NULL
 */
static struct afp_server *listening_start(struct afp_fake_server *fake,
                                          struct afp_volume **volume)
{
    struct afp_server *server;
    struct afp_file_info *fp;
    shape_answers(fake);
    /* A reconnect compares the server's signature. */
    fake->status_flags = kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName;

    if (afp_fake_server_listen(fake) != 0) {
        return NULL;
    }

    server = afp_fake_server_mount(fake, 0, 0, 0, "/x", volume, &fp);

    if (server == NULL) {
        afp_fake_server_stop_listening(fake);
        return NULL;
    }

    ml_close(*volume, fp);
    fork_record_put(fp);
    afp_server_hold(server);

    if (shape_volume(server, *volume) != 0) {
        (void) afp_server_remove(server);
        afp_server_release(server);
        afp_fake_server_stop_listening(fake);
        return NULL;
    }

    return server;
}

/*!
 * @brief FreeBSD's read-ahead at FUSE_INIT with a window makes a cluster the
 *        cap's whole blocks; with none, or elsewhere, the offer comes back
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_readahead_at_init(void)
{
    static const struct {
        unsigned int quantum;
        uint32_t freebsd;
    } cases[] = {
        { 4194304, 983040 }, { 1077248, 983040 }, { 1048576, 983040 },
        { 528384, 462848 }, { 73728, 65536 }, { 32768, 65536 },
    };
    struct afp_fake_server fake;
    struct session s;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (fake_start(&fake) != 0) {
        return 1;
    }

    init_offer = 64U * 1024U;
    fake.volume.readahead = 16;

    for (size_t i = 0; ret == 0 && i < sizeof(cases) / sizeof(cases[0]);
            i++) {
#ifdef __FreeBSD__
        uint32_t want = cases[i].freebsd;
#else
        uint32_t want = init_offer;
#endif
        fake.server->quantum = cases[i].quantum;

        if (session_start(&s, &fake.volume, 0) != 0) {
            ret = 2;
        } else {
            if (s.readahead != want) {
                printf("# quantum %u: max_readahead %u, not %u\n",
                       cases[i].quantum, s.readahead, want);
                ret = 3;
            }

            if (session_end(&s) != 0 && ret == 0) {
                ret = 4;
            }
        }
    }

    /* With no window the offer comes back on every platform. */
    fake.volume.readahead = 0;
    fake.server->quantum = 1077248;

    if (ret == 0) {
        if (session_start(&s, &fake.volume, 0) != 0) {
            ret = 5;
        } else {
            if (s.readahead != init_offer) {
                printf("# no window: max_readahead %u, not %u\n", s.readahead,
                       init_offer);
                ret = 6;
            }

            if (session_end(&s) != 0 && ret == 0) {
                ret = 7;
            }
        }
    }

    init_offer = 128U * 1024U;
    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Each request is answered, at its reply or on its worker, and the
 *        session then ends with no counted work left
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_requests_answered_and_counted_off(void)
{
    struct afp_fake_server fake;
    struct session s;
    unsigned char body[96];
    uint64_t blocks;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        ret = 3;
    } else {
        /* A live record without parameters: the ask's finish answers. */
        dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);

        if (getattr_ino(&s, FILE_NODE) != FILE_NODE) {
            ret = 4;
        }

        /* A lapsed record: the worker answers, at its address. */
        __atomic_add_fetch(&case_now, DIR_CACHE_DID_TTL + 1, __ATOMIC_RELAXED);

        if (ret == 0 && getattr_ino(&s, FILE_NODE) != FILE_NODE) {
            ret = 5;
        } else if (ret == 0 && xattr_length(&s, OP_GETXATTR, "user.k") != 5) {
            ret = 6;
        } else if (ret == 0 && xattr_length(&s, OP_LISTXATTR, NULL)
                   != (int) sizeof("user.k")) {
            ret = 7;
        } else if (ret == 0 && (send_request(&s, OP_STATFS, FILE_NODE, NULL,
                                             0) != 0
                                || read_answer(&s, s.unique, body,
                                               sizeof(body)) != 0)) {
            ret = 8;
        } else if (ret == 0) {
            memcpy(&blocks, body + STATFS_BLOCKS_AT, sizeof(blocks));
            ret = blocks == (8ULL << 30) / 4096 ? 0 : 9;
        }

        if (session_end(&s) != 0 && ret == 0) {
            ret = 10;
        }
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A name looked up decomposed keys its record as a listing spells it,
 *        which the precomposed spelling's lookup answers from
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_lookup_keys_the_listing_spelling(void)
{
    struct afp_fake_server fake;
    struct session s;
    unsigned int reads;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The wire form of both spellings */
    fake.objects[1].did = AFP_ROOT_DID;
    snprintf(fake.objects[1].name, sizeof(fake.objects[1].name), "%s",
             NAME_DECOMPOSED);
    fake.objects[1].cnid = NAMED_NODE;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (lookup_ino(&s, NAME_DECOMPOSED) != NAMED_NODE) {
        ret = 3;
    } else {
        reads = afp_fake_server_count(&fake, afpGetFileDirParms);

        if (lookup_ino(&s, NAME_PRECOMPOSED) != NAMED_NODE) {
            ret = 4;
        } else if (afp_fake_server_count(&fake, afpGetFileDirParms) != reads) {
            ret = 5;
        }
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 6;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief On a volume that folds case, two spellings of a name look up to one
 *        inode, the file's node ID
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_two_spellings_are_one_inode(void)
{
    struct afp_fake_server fake;
    struct session s;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.table_folds_case = 1;
    fake.objects[1].did = AFP_ROOT_DID;
    snprintf(fake.objects[1].name, sizeof(fake.objects[1].name), "g");
    fake.objects[1].cnid = NAMED_NODE;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (lookup_ino(&s, "g") != NAMED_NODE) {
        ret = 3;
    } else if (lookup_ino(&s, "G") != NAMED_NODE) {
        ret = 4;
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 5;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A READDIRPLUS page gives a name listed twice no attributes, and one
 *        listed once its attributes; each d_ino is its object's node ID
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_name_listed_twice_has_no_attributes(void)
{
    struct afp_fake_server fake;
    struct session s;
    struct wire_open open_arg;
    struct wire_read read_arg;
    struct wire_release release_arg;
    unsigned char page[4096];
    uint64_t twice[2] = { 1, 1 };
    uint64_t once[2] = { 0, 0 };
    uint64_t twice_inos[2] = { 0, 0 };
    uint64_t once_inos[2] = { 0, 0 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* e00001 at 1001, e00001 again at 1002, e00003 at 1003 */
    fake.listing_entries = 3;
    fake.listing_page = 3;
    fake.listing_same = 2;
    memset(&open_arg, 0, sizeof(open_arg));
    memset(&read_arg, 0, sizeof(read_arg));
    memset(&release_arg, 0, sizeof(release_arg));

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (send_request(&s, OP_OPENDIR, ROOT_INODE, &open_arg,
                     sizeof(open_arg)) != 0
            || read_answer(&s, s.unique, page, sizeof(page)) != 0) {
        ret = 3;
    } else {
        memcpy(&read_arg.fh, page, sizeof(read_arg.fh));
        release_arg.fh = read_arg.fh;
        read_arg.size = sizeof(page);

        if (send_request(&s, OP_READDIRPLUS, ROOT_INODE, &read_arg,
                         sizeof(read_arg)) != 0
                || read_answer(&s, s.unique, page, sizeof(page)) != 0) {
            ret = 4;
        } else if (page_entries(page, sizeof(page), "e00001", twice,
                                twice_inos) != 2) {
            ret = 5;
        } else if (twice[0] != 0 || twice[1] != 0) {
            ret = 6;
        } else if (page_entries(page, sizeof(page), "e00003", once,
                                once_inos) != 1 || once[0] != 1003) {
            ret = 7;
        } else if (twice_inos[0] != 1001 || twice_inos[1] != 1002
                   || once_inos[0] != 1003) {
            ret = 8;
        }

        if ((send_request(&s, OP_RELEASEDIR, ROOT_INODE, &release_arg,
                          sizeof(release_arg)) != 0
                || read_answer(&s, s.unique, page, sizeof(page)) != 0)
                && ret == 0) {
            ret = 9;
        }
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 10;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A READDIRPLUS page gives no attributes to a name this mount changed
 *        after the folder's open took the listing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_name_changed_after_the_listing_has_no_attributes(void)
{
    struct afp_fake_server fake;
    struct session s;
    struct wire_open open_arg;
    struct wire_read read_arg;
    struct wire_release release_arg;
    unsigned char page[4096];
    uint64_t nodes[2] = { 1, 1 };
    uint64_t inos[2] = { 0, 0 };
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* e00001 at 1001, e00002 at 1002, e00003 at 1003 */
    fake.listing_entries = 3;
    fake.listing_page = 3;
    memset(&open_arg, 0, sizeof(open_arg));
    memset(&read_arg, 0, sizeof(read_arg));
    memset(&release_arg, 0, sizeof(release_arg));

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    if (send_request(&s, OP_OPENDIR, ROOT_INODE, &open_arg,
                     sizeof(open_arg)) != 0
            || read_answer(&s, s.unique, page, sizeof(page)) != 0) {
        ret = 3;
    } else {
        memcpy(&read_arg.fh, page, sizeof(read_arg.fh));
        release_arg.fh = read_arg.fh;
        read_arg.size = sizeof(page);

        /* The table holds no e00002: the unlink finds the name empty. */
        if (named_call(&s, OP_UNLINK, ROOT_INODE, NULL, 0, "e00002",
                       sizeof("e00002")) == 1) {
            ret = 4;
        } else if (send_request(&s, OP_READDIRPLUS, ROOT_INODE, &read_arg,
                                sizeof(read_arg)) != 0
                   || read_answer(&s, s.unique, page, sizeof(page)) != 0) {
            ret = 5;
        } else if (page_entries(page, sizeof(page), "e00002", nodes, inos)
                   != 1 || inos[0] != 1002) {
            ret = 6;
        } else if (nodes[0] != 0) {
            ret = 7;
        }

        if ((send_request(&s, OP_RELEASEDIR, ROOT_INODE, &release_arg,
                          sizeof(release_arg)) != 0
                || read_answer(&s, s.unique, page, sizeof(page)) != 0)
                && ret == 0) {
            ret = 8;
        }
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 9;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Renames onto the server icon or a .AppleDouble name, an exchange, a
 *        nested .AppleDouble lookup and a kernel attribute's read send nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_refusals_send_nothing(void)
{
    static const char kernel_name[] = "security.selinux";
    const uint64_t fork_ino = afp_ino(FILE_NODE, AFP_META_RESOURCE);
    struct afp_fake_server fake;
    struct wire_xattr x;
    struct session s;
    unsigned char xattr_arg[sizeof(x) + sizeof(kernel_name)];
    unsigned char body[160];
    unsigned int before;
    uint64_t view;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* A length query of a kernel name */
    memset(&x, 0, sizeof(x));
    memcpy(xattr_arg, &x, sizeof(x));
    memcpy(xattr_arg + sizeof(x), kernel_name, sizeof(kernel_name));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    view = lookup_ino(&s, ".AppleDouble");
    before = requests_seen(&fake);

    if (view == 0 || before >= sizeof(fake.commands)) {
        ret = 3;
    } else if (rename_in_root(&s, OP_RENAME, 0, "x", ".servericon")
               != -ENOENT) {
        ret = 4;
    } else if (rename_in_root(&s, OP_RENAME, 0, "x", ".AppleDouble")
               != -ENOENT) {
        ret = 5;
    } else if (rename_in_root(&s, OP_RENAME2, RENAME_EXCHANGE, "x", "y")
               != -EINVAL) {
        ret = 6;
    } else if (send_request(&s, OP_LOOKUP, view, ".AppleDouble",
                            sizeof(".AppleDouble")) != 0
               || read_answer(&s, s.unique, body, sizeof(body)) != -ENOENT) {
        ret = 7;
    } else if (send_request(&s, OP_GETXATTR, fork_ino, xattr_arg,
                            sizeof(xattr_arg)) != 0
               || read_answer(&s, s.unique, body, sizeof(body)) != -ENOATTR) {
        /* A kernel name answers as on any inode, as ls -l asks it. */
        ret = 8;
    } else if (requests_seen(&fake) != before) {
        ret = 9;
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 10;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief The AppleDouble view takes no unlink, rmdir, mkdir, symlink, create
 *        or mknod, with nothing sent
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_view_refuses_changes(void)
{
    const struct wire_mkdir mkdir_in = { 0755, 0 };
    const struct wire_create create_in = { O_WRONLY | O_CREAT, 0100644, 0, 0 };
    const struct wire_mknod mknod_in = { 0100644, 0, 0, 0 };
    struct afp_fake_server fake;
    struct session s;
    unsigned int before;
    uint64_t view;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    fake.volume.extra_flags = VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    view = lookup_ino(&s, ".AppleDouble");
    before = requests_seen(&fake);

    if (view == 0 || before >= sizeof(fake.commands)) {
        ret = 3;
    } else if (named_call(&s, OP_UNLINK, view, NULL, 0, "x", sizeof("x"))
               != -EPERM) {
        /* The view's node ID is the root's. */
        ret = 4;
    } else if (named_call(&s, OP_RMDIR, ROOT_INODE, NULL, 0, ".AppleDouble",
                          sizeof(".AppleDouble")) != -EPERM) {
        ret = 5;
    } else if (named_call(&s, OP_MKDIR, view, &mkdir_in, sizeof(mkdir_in),
                          "d", sizeof("d")) != -EPERM) {
        ret = 6;
    } else if (named_call(&s, OP_SYMLINK, view, NULL, 0, "l\0t",
                          sizeof("l\0t")) != -EPERM) {
        ret = 7;
    } else if (named_call(&s, OP_CREATE, view, &create_in, sizeof(create_in),
                          "c", sizeof("c")) != -EPERM) {
        ret = 8;
    } else if (named_call(&s, OP_MKNOD, view, &mknod_in, sizeof(mknod_in),
                          "n", sizeof("n")) != -EPERM) {
        ret = 9;
    } else if (requests_seen(&fake) != before) {
        ret = 10;
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 11;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief A mknod of a taken name answers EEXIST, deletes nothing and leaves
 *        no fork open
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_mknod_of_a_taken_name(void)
{
    struct afp_fake_server fake;
    struct wire_mknod in;
    struct session s;
    unsigned char arg[sizeof(in) + sizeof("x")];
    unsigned char body[160];
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, 0) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    memset(&in, 0, sizeof(in));
    in.mode = S_IFREG | 0644;
    memcpy(arg, &in, sizeof(in));
    memcpy(arg + sizeof(in), "x", sizeof("x"));

    if (send_request(&s, OP_MKNOD, ROOT_INODE, arg, sizeof(arg)) != 0
            || read_answer(&s, s.unique, body, sizeof(body)) != -EEXIST) {
        ret = 3;
    }

    if (session_end(&s) != 0 && ret == 0) {
        ret = 4;
    }

    afp_fake_server_stop(&fake);

    if (ret == 0 && (afp_fake_server_received(&fake, afpCreateFile) != 1
                     || afp_fake_server_received(&fake, afpDelete) != 0
                     || afp_fake_server_received(&fake, afpOpenFork)
                     != afp_fake_server_received(&fake, afpCloseFork))) {
        ret = 5;
    }

    return ret;
}

/*!
 * @brief Reconnect a server, on a thread of its own
 *
 * @param[in,out] arg  the server
 * @returns NULL
 */
static void *reconnect_server(void *arg)
{
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    (void) afp_server_reconnect(arg, mesg, &len, sizeof(mesg));
    return NULL;
}

/*!
 * @brief A FUSE_DESTROY on another worker, as FreeBSD sends it, waits for a
 *        getattr whose start waits out a reconnect, the volume mounted
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_destroy_waits_for_a_start_in_its_reconnect_wait(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct wire_getattr arg;
    struct session s;
    struct pollfd p;
    pthread_t reconnecter;
    unsigned char body[128];
    uint64_t asked = 0;
    uint64_t ino;
    void *handle;
    unsigned int begun = point_count(AFPC_POINT_RECONNECT_BEGUN);
    unsigned int woke = point_count(AFPC_POINT_END_WOKE);
    unsigned int waits;
    int reconnecting = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&arg, 0, sizeof(arg));

    if ((server = listening_start(&fake, &volume)) == NULL) {
        return 1;
    }

    if (session_start(&s, volume, 0) != 0) {
        ret = 2;
        goto end;
    }

    /* The destroy clears the handle, which the session's stop takes. */
    pthread_mutex_lock(&volume->startup_mutex);
    handle = volume->priv;
    pthread_mutex_unlock(&volume->startup_mutex);
    /* A live record without parameters: the getattr's start asks. */
    dir_cache_invalidate(volume, AFP_ROOT_DID, "x", 0);
    point_hold(AFPC_POINT_RECONNECT_BEGUN);
    afp_fake_server_drop(&fake);

    if (point_await(AFPC_POINT_END_WOKE, woke) != 0) {
        ret = 3;
    } else if (pthread_create(&reconnecter, NULL, reconnect_server, server)
               != 0) {
        ret = 4;
    } else {
        reconnecting = 1;
        ret = point_await(AFPC_POINT_RECONNECT_BEGUN, begun) != 0 ? 5 : 0;
    }

    if (ret == 0) {
        /* The getattr's worker waits out the reconnect, its count risen. */
        waits = point_count(AFPC_POINT_AWAIT_WAIT);

        if (send_request(&s, OP_GETATTR, FILE_NODE, &arg, sizeof(arg)) != 0
                || point_await(AFPC_POINT_AWAIT_WAIT, waits) != 0) {
            ret = 6;
        } else {
            asked = s.unique;
            ret = send_request(&s, OP_DESTROY, 0, NULL, 0) != 0 ? 7 : 0;
        }
    }

    p.fd = s.kernel;
    p.events = POLLIN;
    p.revents = 0;

    if (ret == 0 && (poll(&p, 1, 300) != 0
                     || __atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
                     != AFP_VOLUME_MOUNTED)) {
        ret = 8;
    }

    afp_fuse_stop(handle);
    point_hold(-1);

    if (reconnecting) {
        pthread_join(reconnecter, NULL);
    }

    if (ret == 0 && read_answer(&s, asked, body, sizeof(body)) != 0) {
        ret = 9;
    } else if (ret == 0) {
        memcpy(&ino, body + ATTR_INO_AT, sizeof(ino));
        ret = ino == FILE_NODE ? 0 : 10;
    }

    if (ret == 0 && read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 11;
    }

    /* The end of the kernel's requests ends the loop. */
    shutdown(s.kernel, SHUT_WR);

    if (session_wait(&s) != 0 && ret == 0) {
        ret = 12;
    }

end:
    (void) afp_server_remove(server);
    afp_server_release(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief A FUSE_DESTROY on another worker, as FreeBSD sends it, waits, the
 *        volume mounted, for a request whose AFP request is held aside
 *
 * @param[in] opcode  the request's operation; a release closes an open's
 *                    handle, answered first
 * @param[in] nodeid  its inode
 * @param[in] arg     its argument, or NULL
 * @param[in] len     bytes of arg
 * @param[in] hold    the AFP command held, past the mount's
 * @returns 0, or the number of the step that failed
 */
static int destroy_waits_for(uint32_t opcode, uint64_t nodeid,
                             const void *arg, size_t len, uint8_t hold)
{
    const struct wire_open open_arg = { O_RDONLY, 0 };
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct wire_release release;
    struct session s;
    struct pollfd p;
    unsigned char body[16];
    uint64_t asked = 0;
    void *handle;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    memset(&release, 0, sizeof(release));
    /* The mount's request is answered; the case's waits aside. */
    fake.hold = hold;
    fake.hold_skip = 1;
    fake.hold_aside = 1;
    /* A link's target, and x's resource fork to read and remove: a table's
     * object with contents has forks of the knobs' lengths */
    fake.read_data = "t";
    fake.objects[0].data = 1;
    fake.resource_length = 16;

    if ((server = listening_start(&fake, &volume)) == NULL) {
        return 1;
    }

    if (session_start(&s, volume, 0) != 0) {
        ret = 2;
        goto end;
    }

    /* The destroy clears the handle, which the session's stop takes. */
    pthread_mutex_lock(&volume->startup_mutex);
    handle = volume->priv;
    pthread_mutex_unlock(&volume->startup_mutex);

    /* fuse_open_out's first member is the handle a release closes. */
    if (opcode == OP_RELEASE) {
        arg = &release;
        len = sizeof(release);
        ret = send_request(&s, OP_OPEN, FILE_NODE, &open_arg,
                           sizeof(open_arg)) != 0
              || read_answer(&s, s.unique, &release.fh, sizeof(release.fh))
              != 0 ? 3 : 0;
    }

    if (ret == 0 && (send_request(&s, opcode, nodeid, arg, len) != 0
                     || afp_fake_server_wait_held(&fake) != 0)) {
        ret = 3;
    } else if (ret == 0) {
        asked = s.unique;
        ret = send_request(&s, OP_DESTROY, 0, NULL, 0) != 0 ? 4 : 0;
    }

    p.fd = s.kernel;
    p.events = POLLIN;
    p.revents = 0;

    if (ret == 0 && (poll(&p, 1, 300) != 0
                     || __atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
                     != AFP_VOLUME_MOUNTED)) {
        ret = 5;
    }

    afp_fuse_stop(handle);
    afp_fake_server_release(&fake);

    if (ret == 0 && read_answer(&s, asked, body, sizeof(body)) != 0) {
        ret = 6;
    }

    if (ret == 0 && read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 7;
    }

    /* The end of the kernel's requests ends the loop. */
    shutdown(s.kernel, SHUT_WR);

    if (session_wait(&s) != 0 && ret == 0) {
        ret = 8;
    }

end:
    (void) afp_server_remove(server);
    afp_server_release(server);
    afp_fake_server_stop_listening(&fake);
    return ret;
}

/*!
 * @brief A FUSE_DESTROY waits for an open by node ID whose FPOpenFork is out
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_destroy_waits_for_an_open_in_flight(void)
{
    const struct wire_open arg = { O_RDONLY, 0 };
    return destroy_waits_for(OP_OPEN, FILE_NODE, &arg, sizeof(arg),
                             afpOpenFork);
}

/*!
 * @brief A FUSE_DESTROY waits for a readlink, a symlink, a resource fork's
 *        read, write and removal, and a release, while each FPCloseFork is out
 *
 * @returns 0, or ten times the failed case's place plus its failed step
 */
static int utest_destroy_waits_for_a_listed_record(void)
{
    static const char fork_name[] = "user.com.apple.ResourceFork";
    /* fuse_getxattr_in, and fuse_setxattr_in's form without SETXATTR_EXT:
     * the size, then padding or flags */
    const uint32_t get[2] = { 64, 0 };
    const uint32_t set[2] = { 4, 0 };
    unsigned char get_arg[sizeof(get) + sizeof(fork_name)];
    unsigned char set_arg[sizeof(set) + sizeof(fork_name) + 4];
    const struct {
        uint32_t opcode;
        uint64_t nodeid;
        const void *arg;
        size_t len;
    } cases[6] = {
        { OP_READLINK, FILE_NODE, NULL, 0 },
        { OP_SYMLINK, ROOT_INODE, "l\0t", sizeof("l\0t") },
        { OP_GETXATTR, FILE_NODE, get_arg, sizeof(get_arg) },
        { OP_SETXATTR, FILE_NODE, set_arg, sizeof(set_arg) },
        { OP_REMOVEXATTR, FILE_NODE, fork_name, sizeof(fork_name) },
        { OP_RELEASE, FILE_NODE, NULL, 0 },
    };
    int ret = 0;
    memcpy(get_arg, get, sizeof(get));
    memcpy(get_arg + sizeof(get), fork_name, sizeof(fork_name));
    memcpy(set_arg, set, sizeof(set));
    memcpy(set_arg + sizeof(set), fork_name, sizeof(fork_name));
    memcpy(set_arg + sizeof(set) + sizeof(fork_name), "vvvv", 4);

    for (int i = 0; i < 6; i++) {
        int step = destroy_waits_for(cases[i].opcode, cases[i].nodeid,
                                     cases[i].arg, cases[i].len,
                                     afpCloseFork);

        if (step != 0) {
            printf("# opcode %u: step %d\n", cases[i].opcode, step);
            ret = ret ? ret : 10 * i + step;
        }
    }

    return ret;
}

/*!
 * @brief A getattr out when the session stops holds the session after its
 *        loop returns, is answered at its reply, and the session then ends
 *
 * @param[in] single  1 for the loop under -s, 0 for libfuse's threads
 * @returns 0, or the number of the step that failed
 */
static int session_with_a_getattr_out(int single)
{
    struct afp_fake_server fake;
    struct wire_getattr arg;
    struct session s;
    unsigned char body[128];
    uint64_t ino;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The record's read is answered; the getattr's is held. */
    fake.hold = afpGetFileDirParms;
    fake.hold_skip = 1;

    if (fake_start(&fake) != 0) {
        return 1;
    }

    if (session_start(&s, &fake.volume, single) != 0) {
        afp_fake_server_stop(&fake);
        return 2;
    }

    dir_cache_invalidate(&fake.volume, AFP_ROOT_DID, "x", 0);
    memset(&arg, 0, sizeof(arg));

    if (send_request(&s, OP_GETATTR, FILE_NODE, &arg, sizeof(arg)) != 0
            || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    }

    session_stop(&s);

    if (ret == 0 && (!await_loop_return() || session_done(&s))) {
        ret = 4;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 5;
    } else if (ret == 0) {
        memcpy(&ino, body + ATTR_INO_AT, sizeof(ino));
        ret = ino == FILE_NODE ? 0 : 6;
    }

    if (session_wait(&s) != 0 && ret == 0) {
        ret = 7;
    }

    afp_fake_server_stop(&fake);
    return ret;
}

/*!
 * @brief Open a file through the session
 *
 * @param[in,out] s      the session
 * @param[in]     node   the file's inode
 * @param[in]     flags  the open's flags
 * @param[out]    fh     receives the handle
 * @returns the answer's flags, or -1 where the open fails
 */
static int open_answer(struct session *s, uint64_t node, uint32_t flags,
                       uint64_t *fh)
{
    const struct wire_open in = { flags, 0 };
    unsigned char body[16];
    uint32_t open_flags;

    if (send_request(s, OP_OPEN, node, &in, sizeof(in)) != 0
            || read_answer(s, s->unique, body, sizeof(body)) != 0) {
        return -1;
    }

    /* fuse_open_out: the handle, then its flags */
    memcpy(fh, body, sizeof(*fh));
    memcpy(&open_flags, body + 8, sizeof(open_flags));
    return (int) open_flags;
}

/*!
 * @brief Open a file, and say whether its pages stay
 *
 * @param[in,out] s      the session
 * @param[in]     node   the file's inode
 * @param[in]     flags  the open's flags
 * @param[out]    fh     receives the handle
 * @returns 1 where the answer keeps the file's pages, 0 where not, or -1
 *          where the open fails
 */
static int opens_kept(struct session *s, uint64_t node, uint32_t flags,
                      uint64_t *fh)
{
    int answer = open_answer(s, node, flags, fh);
    return answer < 0 ? -1 : (answer & OPEN_KEEP_CACHE) != 0;
}

/*!
 * @brief Send a handle's release, its answer left to read
 *
 * @param[in,out] s     the session
 * @param[in]     node  the file's inode
 * @param[in]     fh    the handle
 * @returns 0, or -1 for a send that failed
 */
static int send_release(struct session *s, uint64_t node, uint64_t fh)
{
    struct wire_release in;
    memset(&in, 0, sizeof(in));
    in.fh = fh;
    return send_request(s, OP_RELEASE, node, &in, sizeof(in));
}

/*!
 * @brief Release a handle and read the answer
 *
 * @param[in,out] s     the session
 * @param[in]     node  the file's inode
 * @param[in]     fh    the handle
 * @returns 0, or -1 where the release fails
 */
static int release_handle(struct session *s, uint64_t node, uint64_t fh)
{
    unsigned char body[16];
    return send_release(s, node, fh) != 0
           || read_answer(s, s->unique, body, sizeof(body)) != 0 ? -1 : 0;
}

/*!
 * @brief Create the file "new" in the root folder
 *
 * @param[in,out] s      the session
 * @param[in]     flags  the open's access mode
 * @param[out]    node   the file's inode
 * @param[out]    fh     the create's handle
 * @returns the answer's open flags, or -1 where the create fails
 */
static int create_answer(struct session *s, uint32_t flags, uint64_t *node,
                         uint64_t *fh)
{
    struct wire_create in;
    unsigned char arg[sizeof(in) + sizeof("new")];
    /* fuse_entry_out, its node ID first, then fuse_open_out */
    unsigned char body[144];
    uint32_t open_flags;
    memset(&in, 0, sizeof(in));
    in.flags = flags | O_CREAT;
    in.mode = 0100644;
    memcpy(arg, &in, sizeof(in));
    memcpy(arg + sizeof(in), "new", sizeof("new"));

    if (send_request(s, OP_CREATE, ROOT_INODE, arg, sizeof(arg)) != 0
            || read_answer(s, s->unique, body, sizeof(body)) != 0) {
        return -1;
    }

    memcpy(node, body, sizeof(*node));
    memcpy(fh, body + 128, sizeof(*fh));
    memcpy(&open_flags, body + 136, sizeof(open_flags));
    return (int) open_flags;
}

/*!
 * @brief Start a session on a listening fake server whose time, taken at
 *        the mount's login, is past its file's date
 *
 * @param[in,out] fake    the fake server, zeroed with the case's knobs set
 * @param[out]    s       the session
 * @param[in]     keep    1 for a mount that keeps pages, 0 for keepcache=0
 * @returns the connected server, held for the case, or NULL
 */
static struct afp_server *kept_start(struct afp_fake_server *fake,
                                     struct session *s, int keep)
{
    struct afp_server *server;
    struct afp_volume *volume;
    /* AFP dates: the file changed 2 s before the server's time */
    fake->params_date = htonl(1000);
    fake->server_time = htonl(1002);
    fake->objects[0].data = 1;
    fake->data_length = 4096;

    if ((server = listening_start(fake, &volume)) == NULL) {
        return NULL;
    }

    if (keep) {
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_KEEPCACHE;
    }

    if (mount_locks) {
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_DENY_WRITE;
    }

    if (session_start(s, volume, 0) != 0) {
        (void) afp_server_remove(server);
        afp_server_release(server);
        afp_fake_server_stop_listening(fake);
        return NULL;
    }

    return server;
}

/*!
 * @brief End a session that kept_start() started, and its server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the server, which the call releases
 * @param[in,out] s       the session
 * @returns as session_end()
 */
static int kept_end(struct afp_fake_server *fake, struct afp_server *server,
                    struct session *s)
{
    int ret = session_end(s);
    (void) afp_server_remove(server);
    afp_server_release(server);
    afp_fake_server_stop_listening(fake);
    return ret;
}

/*!
 * @brief A reader's release records before its close leaves: an open while
 *        that close is out keeps the file's pages
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_beside_a_readers_close_keeps_the_pages(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct session s;
    unsigned char body[16];
    uint64_t first;
    uint64_t second = 0;
    uint64_t released = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The mount's close is answered; the reader's waits aside. */
    fake.hold = afpCloseFork;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if ((server = kept_start(&fake, &s, 1)) == NULL) {
        return 1;
    }

    if (opens_kept(&s, FILE_NODE, O_RDONLY, &first) != 0) {
        ret = 2;
    } else if (send_release(&s, FILE_NODE, first) != 0
               || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        released = s.unique;
        ret = opens_kept(&s, FILE_NODE, O_RDONLY, &second) == 1 ? 0 : 4;
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (read_answer(&s, released, body, sizeof(body)) != 0
                     || release_handle(&s, FILE_NODE, second) != 0)) {
        ret = 5;
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief With keepcache=0 an open and a create count in no slot, and an open
 *        after a lone reader's release keeps no page
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_keepcache_off_opens_keep_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct session s;
    uint64_t first;
    uint64_t second = 0;
    uint64_t node = 0;
    uint64_t created = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if ((server = kept_start(&fake, &s, 0)) == NULL) {
        return 1;
    }

    if (opens_kept(&s, FILE_NODE, O_RDONLY, &first) != 0) {
        ret = 2;
    } else {
        /* The handle is the open's fork record */
        const struct afp_file_info *fp =
            (const struct afp_file_info *)(uintptr_t) first;

        if (fp->kept.counted) {
            ret = 3;
        } else if (release_handle(&s, FILE_NODE, first) != 0) {
            ret = 4;
        } else if (opens_kept(&s, FILE_NODE, O_RDONLY, &second) != 0) {
            ret = 5;
        } else if (release_handle(&s, FILE_NODE, second) != 0) {
            ret = 6;
        } else if (create_answer(&s, O_RDWR, &node, &created) < 0) {
            ret = 7;
        } else {
            fp = (const struct afp_file_info *)(uintptr_t) created;
            ret = fp->kept.counted ? 8 : 0;

            if (release_handle(&s, node, created) != 0 && ret == 0) {
                ret = 9;
            }
        }
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 10;
    }

    return ret;
}

/*!
 * @brief A reader opened while a writer's close is out records nothing, as
 *        the writer counts until its close has sent what it held
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reader_beside_a_writers_close_records_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct session s;
    unsigned char body[16];
    uint64_t writer;
    uint64_t reader = 0;
    uint64_t released = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));
    /* The mount's close is answered; the writer's waits aside. */
    fake.hold = afpCloseFork;
    fake.hold_skip = 1;
    fake.hold_aside = 1;

    if ((server = kept_start(&fake, &s, 1)) == NULL) {
        return 1;
    }

    if (opens_kept(&s, FILE_NODE, O_RDWR, &writer) != 0) {
        ret = 2;
    } else if (send_release(&s, FILE_NODE, writer) != 0
               || afp_fake_server_wait_held(&fake) != 0) {
        ret = 3;
    } else {
        released = s.unique;

        if (opens_kept(&s, FILE_NODE, O_RDONLY, &reader) != 0
                || release_handle(&s, FILE_NODE, reader) != 0) {
            ret = 4;
        } else if (opens_kept(&s, FILE_NODE, O_RDONLY, &reader) != 0) {
            ret = 5;
        }
    }

    afp_fake_server_release(&fake);

    if (ret == 0 && (read_answer(&s, released, body, sizeof(body)) != 0
                     || release_handle(&s, FILE_NODE, reader) != 0)) {
        ret = 6;
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 7;
    }

    return ret;
}

/*!
 * @brief A reader opened while a create's handle is open records nothing, as
 *        the create's open counts
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reader_beside_a_create_records_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct session s;
    uint64_t node = 0;
    uint64_t created = 0;
    uint64_t reader = 0;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if ((server = kept_start(&fake, &s, 1)) == NULL) {
        return 1;
    }

    if (create_answer(&s, O_RDWR, &node, &created) < 0) {
        ret = 2;
    } else if (opens_kept(&s, node, O_RDONLY, &reader) != 0
               || release_handle(&s, node, reader) != 0) {
        ret = 3;
    } else if (opens_kept(&s, node, O_RDONLY, &reader) != 0
               || release_handle(&s, node, reader) != 0) {
        ret = 4;
    } else if (release_handle(&s, node, created) != 0) {
        ret = 5;
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A SETATTR of the date forgets the file's record: the next open keeps
 *        no page, where the open before it kept them
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_date_set_forgets_the_kept_pages(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct wire_setattr set;
    struct session s;
    unsigned char body[128];
    uint64_t fh;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if ((server = kept_start(&fake, &s, 1)) == NULL) {
        return 1;
    }

    memset(&set, 0, sizeof(set));
    set.valid = SET_MTIME;
    set.mtime = 1700000000;

    if (opens_kept(&s, FILE_NODE, O_RDONLY, &fh) != 0
            || release_handle(&s, FILE_NODE, fh) != 0) {
        ret = 2;
    } else if (opens_kept(&s, FILE_NODE, O_RDONLY, &fh) != 1
               || release_handle(&s, FILE_NODE, fh) != 0) {
        ret = 3;
    } else if (send_request(&s, OP_SETATTR, FILE_NODE, &set, sizeof(set)) != 0
               || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 4;
    } else if (opens_kept(&s, FILE_NODE, O_RDONLY, &fh) != 0
               || release_handle(&s, FILE_NODE, fh) != 0) {
        ret = 5;
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

/*!
 * @brief A SETATTR of the access time alone, as FreeBSD sends at a read's
 *        close, keeps the record: the open after the release keeps the pages
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_access_time_set_keeps_the_pages(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct wire_setattr set;
    struct session s;
    unsigned char body[128];
    uint64_t fh;
    int ret = 0;
    memset(&fake, 0, sizeof(fake));

    if ((server = kept_start(&fake, &s, 1)) == NULL) {
        return 1;
    }

    memset(&set, 0, sizeof(set));
    set.valid = SET_ATIME;
    set.atime = 1700000000;

    if (opens_kept(&s, FILE_NODE, O_RDONLY, &fh) != 0) {
        ret = 2;
    } else if (send_request(&s, OP_SETATTR, FILE_NODE, &set, sizeof(set)) != 0
               || read_answer(&s, s.unique, body, sizeof(body)) != 0) {
        ret = 3;
    } else if (release_handle(&s, FILE_NODE, fh) != 0) {
        ret = 4;
    } else if (opens_kept(&s, FILE_NODE, O_RDONLY, &fh) != 1
               || release_handle(&s, FILE_NODE, fh) != 0) {
        ret = 5;
    }

    if (kept_end(&fake, server, &s) != 0 && ret == 0) {
        ret = 6;
    }

    return ret;
}

#if defined(__linux__) || defined(__FreeBSD__)
/*!
 * @brief Open and release a file on a mount of its own, and say how it writes
 *
 * @param[in] flags   the open's flags
 * @param[in] create  1 to create the file, 0 to open one that exists
 * @returns 1 where its writes pass the page cache, 0 where not, or -1 where
 *          a step fails
 */
static int writes_direct(uint32_t flags, int create)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct session s;
    uint64_t node = FILE_NODE;
    uint64_t fh = 0;
    int answer;
    memset(&fake, 0, sizeof(fake));

    if ((server = kept_start(&fake, &s, 0)) == NULL) {
        return -1;
    }

    answer = create ? create_answer(&s, flags, &node, &fh)
             : open_answer(&s, FILE_NODE, flags, &fh);

    if (answer >= 0 && release_handle(&s, node, fh) != 0) {
        answer = -1;
    }

    if (kept_end(&fake, server, &s) != 0) {
        answer = -1;
    }

    return answer < 0 ? -1 : (answer & OPEN_DIRECT_IO) != 0;
}

/*!
 * @brief Whether a write-only open writes past the page cache on a kernel
 *
 * @param[in] release  Linux's release
 * @param[in] number   FreeBSD's number
 * @returns as writes_direct()
 */
static int direct_on(const char *release, int number)
{
    const char *was = kernel_release;
    int was_number = kernel_number;
    int ret;
    kernel_release = release;
    kernel_number = number;
    ret = writes_direct(O_WRONLY, 0);
    kernel_release = was;
    kernel_number = was_number;
    return ret;
}
#endif
#endif

/*!
 * @brief Run the session's cases as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
#ifdef __APPLE__
    test_tap_skip("the FUSE front end's answers over a socket",
                  "macFUSE serves no socket as the device");
#else
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    afpc_set_test_point(test_points);
    TEST_int(init_uams(), 0, "the login methods are registered");
    TEST_int(afp_main_quick_startup(NULL), 0, "the event loop starts");
    TEST_int(utest_requests_answered_and_counted_off(), 0,
             "getattrs at a record without parameters and at a lapsed one, "
             "an attribute's length, a list and a statfs are answered, and "
             "the session ends with no counted work left");
    TEST_int(session_with_a_getattr_out(0), 0,
             "a getattr out when the session stops is answered at its reply "
             "after the loop returns, and the session then ends");
    TEST_int(session_with_a_getattr_out(1), 0,
             "and so under -s");
    TEST_int(utest_a_lookup_keys_the_listing_spelling(), 0,
             "a name looked up decomposed keys its record as a listing "
             "spells it, which the precomposed spelling's lookup answers "
             "from");
    TEST_int(utest_two_spellings_are_one_inode(), 0,
             "two spellings of a name on a volume that folds case look up to "
             "one inode, the file's node ID");
    TEST_int(utest_a_name_listed_twice_has_no_attributes(), 0,
             "a READDIRPLUS page gives a name listed twice no attributes, "
             "and a name listed once its attributes; each d_ino is its "
             "object's node ID");
    TEST_int(utest_a_name_changed_after_the_listing_has_no_attributes(), 0,
             "a READDIRPLUS page gives no attributes to a name the mount "
             "changed after the folder's open took the listing");
    TEST_int(utest_refusals_send_nothing(), 0,
             "a rename onto the server icon or onto a .AppleDouble name, an "
             "exchange of two names, and a lookup of .AppleDouble in a "
             ".AppleDouble folder are refused with nothing sent, and a "
             "pseudo-file's kernel name answers ENOATTR");
    TEST_int(utest_view_refuses_changes(), 0,
             "the AppleDouble view takes no unlink, rmdir, mkdir, symlink, "
             "create or mknod, with nothing sent");
    TEST_int(utest_mknod_of_a_taken_name(), 0,
             "a mknod of a taken name answers EEXIST, deletes nothing and "
             "leaves no fork open");
    TEST_int(utest_destroy_waits_for_a_start_in_its_reconnect_wait(), 0,
             "a FUSE_DESTROY waits, the volume mounted, for a getattr whose "
             "start waits out another thread's reconnect, which then "
             "answers");
    TEST_int(utest_destroy_waits_for_an_open_in_flight(), 0,
             "a FUSE_DESTROY waits, the volume mounted, for an open by node "
             "ID whose FPOpenFork is out, which then answers first");
    TEST_int(utest_destroy_waits_for_a_listed_record(), 0,
             "and so for a readlink, a symlink, a resource fork's read, write "
             "and removal by attribute name, and a release, each while its "
             "fork's FPCloseFork is out");
    TEST_int(utest_readahead_at_init(), 0,
             "on FreeBSD a mount with a window answers FUSE_INIT with a "
             "read-ahead that makes a cluster the whole blocks within the "
             "request cap, at least the offer; with no window, or "
             "elsewhere, the offer comes back as it went");
    TEST_int(utest_destroy_waits_for_a_read_in_its_release(), 0,
             "reads through a window, one across a quantum's edge, are "
             "answered with the file's bytes, and one held in its release "
             "past its file's close keeps FUSE_DESTROY waiting until it "
             "ends");
    TEST_int(utest_a_read_at_the_end_or_refused(), 0,
             "a read as asked at its file's end is answered with no error, "
             "and one the server refuses with the refusal's error");
    TEST_int(utest_a_read_failing_after_bytes_answers_its_error(), 0,
             "a read as asked that fails after some bytes is answered with "
             "its error, not a short reply");
    TEST_int(utest_an_open_beside_a_readers_close_keeps_the_pages(), 0,
             "an open while a lone reader's close is out answers with "
             "FOPEN_KEEP_CACHE, the reader's release recorded first");
    TEST_int(utest_keepcache_off_opens_keep_nothing(), 0,
             "with keepcache=0 an open and a create count in no slot, and an "
             "open after a lone reader's release keeps no page");
    TEST_int(utest_a_reader_beside_a_writers_close_records_nothing(), 0,
             "a reader opened while a writer's close is out records nothing: "
             "the open after its release keeps no page");
    TEST_int(utest_a_reader_beside_a_create_records_nothing(), 0,
             "a reader opened while a create's handle is open records "
             "nothing: the open after its release keeps no page");
    TEST_int(utest_a_date_set_forgets_the_kept_pages(), 0,
             "a SETATTR of the date forgets the record: the open after it "
             "keeps no page, where the open before it kept them");
    TEST_int(utest_an_access_time_set_keeps_the_pages(), 0,
             "a SETATTR of the access time alone, as FreeBSD sends at a "
             "read's close, keeps the record: the open after the release "
             "keeps the pages");
#if defined(__linux__) || defined(__FreeBSD__)
    TEST_int(writes_direct(O_WRONLY, 0), 1,
             "a write-only open's writes pass the page cache");
    TEST_int(writes_direct(O_WRONLY, 1), 1, "and a write-only create's");
    TEST_int(writes_direct(O_RDWR, 0), 0, "a read-write open's do not");
    TEST_int(writes_direct(O_RDWR, 1), 0, "nor a read-write create's");
    TEST_int(writes_direct(O_RDONLY, 0), 0, "nor a read-only open's reads");
    TEST_int(writes_direct(O_WRONLY | O_APPEND, 0), 0,
             "nor an append's writes");
    TEST_int(writes_direct(O_WRONLY | O_SYNC, 0), 0, "nor O_SYNC's");
    TEST_int(writes_direct(O_WRONLY | O_DSYNC, 0), 0, "nor O_DSYNC's");
    TEST_int(writes_direct(O_WRONLY | O_DIRECT, 0), 0, "nor O_DIRECT's");
    mount_o = "directwrite=0";
    TEST_int(writes_direct(O_WRONLY, 0), 0,
             "nor a write-only open's with directwrite=0");
    mount_o = NULL;
    mount_locks = 1;
    TEST_int(writes_direct(O_WRONLY, 0), 0, "nor with locking=yes");
    mount_locks = 0;
    TEST_int(direct_on("6.19.0", 1405000), 1,
             "they do from Linux 6.19 and FreeBSD 14.5");
    TEST_int(direct_on("6.17.13", 1404000), 0,
             "and not on Linux 6.17 or FreeBSD 14.4");
    TEST_int(direct_on("5.19.0", 1500068), 0,
             "nor on Linux 5.19 or FreeBSD 15.0");
#ifdef __linux__
    TEST_int(direct_on("6.18.3", 0), 1, "they do from Linux 6.18.3");
    TEST_int(direct_on("6.18.2", 0), 0, "and not on 6.18.2");
    TEST_int(direct_on("6.12.64+deb13-amd64", 0), 1,
             "from 6.12.64, as Debian names it");
    TEST_int(direct_on("6.12.63+deb13-amd64", 0), 0, "and not on 6.12.63");
    TEST_int(direct_on("6.12.0-124.el10.x86_64", 0), 0,
             "nor on a 6.12 whose name does not give its stable release");
    TEST_int(direct_on("6.6.120", 0), 1, "from 6.6.120");
    TEST_int(direct_on("6.6.119", 0), 0, "and not on 6.6.119");
#endif
#endif
#endif
    return test_tap_finish();
}
