/*
 *  fuse_fs.c, FUSE interfaces for Netatalk Client
 *  Heavily modifed from the example code by Miklos Szeredi
 *
 *  Copyright (C) 2001-2005 Miklos Szeredi <miklos@szeredi.hu>
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The FUSE operations of a mounted AFP volume
 *
 * Part of afpfsd, the FUSE front end: the file operations.
 * Lanes: data, metadata, directory.
 * Northbound: the kernel's FUSE requests, through libfuse.
 * Southbound: libafpclient's mid level, session layer and fork list.
 */

#define HAVE_ARCH_STRUCT_FLOCK

#include <fuse_lowlevel.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* Extended attribute headers - platform dependent */
#if defined(HAVE_ATTR_XATTR_H)
#include <attr/xattr.h>
#elif defined(HAVE_SYS_XATTR_H)
#include <sys/xattr.h>
#elif defined(HAVE_SYS_EXTATTR_H)
#include <sys/extattr.h>
#endif

#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/compat.h"
#include "lib/forklist.h"
#include "lib/midlevel.h"
#include "lib/resource.h"
#include "lib/testpoint.h"
#include "lib/utils.h"
#include "lib/xattr.h"

#include "fuse_error.h"
#include "fuse_fs.h"
#include "fuse_ino.h"
#include "fuse_kept.h"

/* Define xattr constants if not provided by system headers */
#ifndef XATTR_CREATE
#define XATTR_CREATE 0x1
#endif
#ifndef XATTR_REPLACE
#define XATTR_REPLACE 0x2
#endif
#ifndef ENOATTR
#define ENOATTR ENODATA
#endif

#ifdef __APPLE__
#define AFP_ACCESS_UNKNOWN_BITS 0x000fc001
#define AFP_ACCESS_READ_BITS    ((1U << 1) | (1U << 7) | (1U << 9) | (1U << 11))
#define AFP_ACCESS_WRITE_BITS   ((1U << 2) | (1U << 4) | (1U << 5) | \
                                 (1U << 6) | (1U << 8) | (1U << 10))
#define AFP_ACCESS_OWNER_BITS   ((1U << 12) | (1U << 13))
#define AFP_ACCESS_EXEC_BITS    (1U << 3)
#ifndef UF_HIDDEN
#define UF_HIDDEN 0x00008000
#endif
#ifndef RENAME_SWAP
#define RENAME_SWAP 0x00000002
#endif
#ifndef RENAME_EXCL
#define RENAME_EXCL 0x00000004
#endif
#ifndef FUSE_SET_ATTR_FLAGS
#define FUSE_SET_ATTR_FLAGS (1U << 31)
#endif
#else
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif
#endif

/*!
 * @brief A mount's front end, the FUSE session's user data
 */
struct afp_fuse_mount {
    struct fuse_session *se;
    struct afp_volume *volume;
    double entry_timeout;
    double attr_timeout;
    double negative_timeout;
    /*! FreeBSD's read cap, for -o max_read= and conn->max_read; else 0 */
    unsigned int max_read;
    unsigned int iosize;    /*!< the user's iosize= on macOS, or 0 */
    /*! directwrite=, 1 by default; fs_init() clears it on a kernel that
     * direct_writes_hold() refuses */
    unsigned int direct_write;
    /*! the counted requests, which the mount's end waits for */
    alignas(AFP_LINE) pthread_mutex_t count_lock;
    pthread_cond_t count_zero;
    unsigned int count;
    /*! the kernel's pages of each file kept across opens */
    struct afp_kept kept;
};

/* max_threads=, which fuse_parse_cmdline() takes at version 35 and drops */
#define AFP_KEY_REFUSED 1

/* The timeouts and directwrite=, which fuse_session_new() does not take,
 * max_threads=, and iosize=, passed on once */
static const struct fuse_opt mount_opts[] = {
    { "entry_timeout=%lf", offsetof(struct afp_fuse_mount, entry_timeout), 0 },
    { "attr_timeout=%lf", offsetof(struct afp_fuse_mount, attr_timeout), 0 },
    {
        "negative_timeout=%lf",
        offsetof(struct afp_fuse_mount, negative_timeout), 0
    },
    { "directwrite=%u", offsetof(struct afp_fuse_mount, direct_write), 0 },
#ifdef __APPLE__
    { "iosize=%u", offsetof(struct afp_fuse_mount, iosize), 0 },
#endif
    FUSE_OPT_KEY("max_threads=", AFP_KEY_REFUSED),
    FUSE_OPT_END
};

/*!
 * @brief Refuse max_threads= as libfuse refuses an option it does not know
 *
 * @param[in]  data     unused
 * @param[in]  arg      the argument
 * @param[in]  key      its key
 * @param[out] outargs  unused
 * @returns -1 for max_threads=, else 1 to keep the argument
 */
static int mount_option(void *data, const char *arg, int key,
                        struct fuse_args *outargs)
{
    (void) data;
    (void) outargs;

    if (key == AFP_KEY_REFUSED) {
        fprintf(stderr, "fuse: unknown option(s): `-o %s'\n", arg);
        return -1;
    }

    return 1;
}

/*!
 * @brief Answer a request by its errno, ESTALE as ENOENT off Linux
 *
 * Linux's path calls look each name up again on ESTALE; FreeBSD's fusefs
 * drops the vnode on ENOENT.
 *
 * @param[in] req  the request
 * @param[in] ret  a negative errno, or 0 for success
 */
static void reply_error(fuse_req_t req, int ret)
{
#ifndef __linux__

    if (ret == -ESTALE) {
        ret = -ENOENT;
    }

#endif
    fuse_reply_err(req, -ret);
}

#ifdef __APPLE__
/*!
 * @brief Copy a stat into macFUSE's attributes, the birth time included
 *
 * @param[in]  st    the stat
 * @param[out] attr  receives the attributes
 */
static void darwin_attr_of(const struct stat *st,
                           struct fuse_darwin_attr *attr)
{
    memset(attr, 0, sizeof(struct fuse_darwin_attr));
    attr->ino = st->st_ino;
    attr->mode = st->st_mode;
    attr->nlink = st->st_nlink;
    attr->uid = st->st_uid;
    attr->gid = st->st_gid;
    attr->rdev = st->st_rdev;
    attr->atimespec = st->st_atimespec;
    attr->mtimespec = st->st_mtimespec;
    attr->ctimespec = st->st_ctimespec;
    attr->btimespec = st->st_birthtimespec;
    attr->size = st->st_size;
    attr->blocks = st->st_blocks;
    attr->blksize = st->st_blksize;
    attr->flags = st->st_flags;
}

/*!
 * @brief Copy an entry into macFUSE's form of it
 *
 * @param[in]  e  the entry
 * @param[out] d  receives it
 */
static void darwin_entry_of(const struct fuse_entry_param *e,
                            struct fuse_darwin_entry_param *d)
{
    memset(d, 0, sizeof(*d));
    d->ino = e->ino;
    d->generation = e->generation;
    darwin_attr_of(&e->attr, &d->attr);
    d->attr_timeout = e->attr_timeout;
    d->entry_timeout = e->entry_timeout;
}
#endif

/*!
 * @brief Answer an object's attributes
 *
 * @param[in] req      the request
 * @param[in] st       the attributes
 * @param[in] timeout  how long the kernel keeps them
 */
static void reply_attr(fuse_req_t req, const struct stat *st, double timeout)
{
#ifdef __APPLE__
    struct fuse_darwin_attr attr;
    darwin_attr_of(st, &attr);
    fuse_reply_attr(req, &attr, timeout);
#else
    fuse_reply_attr(req, st, timeout);
#endif
}

/*!
 * @brief Count a request that may work past its answer or list a fork's record
 *
 * @param[in,out] m  the mount
 */
static void count_rise(struct afp_fuse_mount *m)
{
    pthread_mutex_lock(&m->count_lock);
    m->count++;
    pthread_mutex_unlock(&m->count_lock);
}

/*!
 * @brief Count off a request's work at its last step
 *
 * @param[in,out] m  the mount
 */
static void count_fall(struct afp_fuse_mount *m)
{
    pthread_mutex_lock(&m->count_lock);

    if (--m->count == 0) {
        pthread_cond_broadcast(&m->count_zero);
    }

    pthread_mutex_unlock(&m->count_lock);
}

/*!
 * @brief Wait for every counted request's work to end
 *
 * @param[in,out] m  the mount
 */
static void count_wait(struct afp_fuse_mount *m)
{
    pthread_mutex_lock(&m->count_lock);

    while (m->count > 0) {
        pthread_cond_wait(&m->count_zero, &m->count_lock);
    }

    pthread_mutex_unlock(&m->count_lock);
}

/*!
 * @brief A request one reply answers, from its worker to its finish
 */
struct fs_request {
    struct ml_ask ask;
    fuse_req_t req;
    struct afp_fuse_mount *m;
    fuse_ino_t ino;     /*!< the request's inode, or a lookup's folder */
    size_t size;        /*!< an attribute call's capacity */
    char *list;         /*!< a listxattr's names, size bytes, or NULL */
};

/*!
 * @brief Make a request's record
 *
 * @param[in] req  the request
 * @returns the record, or NULL without memory
 */
static struct fs_request *request_new(fuse_req_t req)
{
    struct fs_request *r = calloc(1, sizeof(*r));

    if (r) {
        r->req = req;
        r->m = fuse_req_userdata(req);
    }

    return r;
}

/*!
 * @brief Free a request's record after its answer, and count it off
 *
 * @param[in] r  the record
 */
static void request_end(struct fs_request *r)
{
    struct afp_fuse_mount *m = r->m;
    free(r->ask.info);
    free(r->list);
    free(r);
    count_fall(m);
}

/*!
 * @brief Run a request's finish on the worker unless its ask armed it
 *
 * @param[in] r       the record
 * @param[in] ret     the ask's answer: an ML_ASK_* value or a negative errno
 * @param[in] finish  the request's finish
 */
static void finish_unless_armed(struct fs_request *r, int ret,
                                void (*finish)(void *owner))
{
    if (ret == ML_ASK_ARMED) {
        return;
    }

    if (ret == ML_ASK_SENT || ret == ML_ASK_ANSWERED) {
        finish(r);
        return;
    }

    reply_error(r->req, ret);
    request_end(r);
}

/*!
 * @brief Whether a name or its folder is a pseudo-file of the AppleDouble view
 *
 * @param[in] volume  the volume
 * @param[in] parent  the folder's inode number
 * @param[in] name    the name
 * @returns 1 for a pseudo-file's folder or name, 0 otherwise
 */
static int names_pseudo(const struct afp_volume *volume, fuse_ino_t parent,
                        const char *name)
{
    char objname[AFPC_MAX_NAME_BYTES];
    return afp_ino_kind(parent) != 0
           || appledouble_kind_of(volume, 0, afp_ino_node(parent), name,
                                  objname, sizeof(objname)) != 0;
}

/*!
 * @brief The target of a change that makes or removes a name in a folder
 *
 * @param[in]  volume  the volume
 * @param[in]  parent  the folder's inode number
 * @param[in]  name    the name
 * @param[out] t       receives the target
 * @returns 0, or a negative errno: -EPERM for a pseudo-file's folder or name,
 *          else ml_name_target()'s
 */
static int change_target(const struct afp_volume *volume, fuse_ino_t parent,
                         const char *name, struct ml_target *t)
{
    return names_pseudo(volume, parent, name) ? -EPERM
           : ml_name_target(volume, afp_ino_node(parent), name, t);
}

/*!
 * @brief Read a pseudo-file's attributes for an entry
 *
 * @param[in]  volume  the volume
 * @param[in]  t       its object's address: a folder by its own ID and an
 *                     empty name, or a file's folder and name
 * @param[in]  node    its object's node ID
 * @param[in]  kind    its AFP_META_* kind
 * @param[out] e       receives the entry's number and attributes
 * @returns 0, or a negative errno
 */
static int pseudo_entry(struct afp_volume *volume, const struct ml_target *t,
                        uint32_t node, unsigned int kind,
                        struct fuse_entry_param *e)
{
    int ret = appledouble_getattr_kind(volume, t, kind, &e->attr);
    e->ino = afp_ino(node, kind);
    e->attr.st_ino = e->ino;
    return ret;
}

/*!
 * @brief Read an object's entry by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  ino     its inode number, a pseudo-file's kind included
 * @param[out] e       receives the entry's number and attributes
 * @returns 0, or a negative errno: -ESTALE where no object holds the number
 */
static int node_entry(struct afp_volume *volume, fuse_ino_t ino,
                      struct fuse_entry_param *e)
{
    int ret = ml_getattr_node(volume, afp_ino_node(ino), afp_ino_kind(ino),
                              NULL, &e->attr);
    e->ino = ino;
    e->attr.st_ino = ino;
    return ret;
}

/*!
 * @brief Make a name's entry from its record
 *
 * @param[in]  volume  the volume
 * @param[in]  t       the name's folder and names
 * @param[in]  d       its record
 * @param[out] e       receives the entry's number and attributes
 * @returns 0, -EIO for a record with no node ID, or the conversion's errno
 */
static int entry_of_record(struct afp_volume *volume,
                           const struct ml_target *t,
                           const struct afp_dirent *d,
                           struct fuse_entry_param *e)
{
    struct afp_dirent copy = *d;
    int ret;

    if (!(d->valid & kFPNodeIDBit) || d->cnid == 0) {
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Volume %s: the server gave %s in folder %u no node ID",
                       volume->volume_name_printable, t->name, t->did);
        return -EIO;
    }

    ret = ml_dirent_to_stat(volume, t, &copy, &e->attr);
    e->ino = afp_ino(d->cnid, 0);
    e->attr.st_ino = e->ino;
    return ret;
}

/*!
 * @brief Find the entry of a name in a folder, or a pseudo-file's
 *
 * @param[in]  volume  the volume
 * @param[in]  parent  the folder's inode number
 * @param[in]  name    the name
 * @param[out] e       receives the entry's number and attributes
 * @returns 0, or a negative errno
 */
static int lookup_entry(struct afp_volume *volume, fuse_ino_t parent,
                        const char *name, struct fuse_entry_param *e)
{
    char objname[AFPC_MAX_NAME_BYTES];
    uint32_t pnode = afp_ino_node(parent);
    unsigned int pkind = afp_ino_kind(parent);
    struct ml_target t;
    struct afp_dirent d;
    unsigned int kind;
    uint32_t up;
    int ret;
    memset(e, 0, sizeof(*e));

    if (strcmp(name, ".") == 0) {
        return node_entry(volume, parent, e);
    }

    if (strcmp(name, "..") == 0) {
        /* Under a .AppleDouble folder, the folder its number carries */
        if (pkind == AFP_META_APPLEDOUBLE) {
            return node_entry(volume, afp_ino(pnode, 0), e);
        }

        ret = ml_parent_node(volume, pnode, &up);
        return ret ? ret : node_entry(volume, afp_ino(up, 0), e);
    }

    if (pkind != 0 && pkind != AFP_META_APPLEDOUBLE) {
        return -ENOTDIR;
    }

    if (pkind == AFP_META_APPLEDOUBLE && strcmp(name, ".AppleDouble") == 0) {
        return -ENOENT;
    }

    kind = appledouble_kind_of(volume, pkind, pnode, name, objname,
                               sizeof(objname));

    if (kind == AFP_META_APPLEDOUBLE || kind == AFP_META_SERVER_ICON
            || (kind != 0 && objname[0] == '\0')) {
        /* A folder's own view, the server icon, or the folder's own
         * pseudo-file in its .AppleDouble folder */
        t.did = pnode;
        t.name[0] = '\0';
        t.afp_name[0] = '\0';
        return pseudo_entry(volume, &t, pnode, kind, e);
    }

    ret = ml_name_target(volume, pnode, kind ? objname : name, &t);

    if (ret) {
        return ret;
    }

    ret = ml_lookup_at(volume, &t, &d);

    if (ret) {
        return ret;
    }

    /* A record with no node ID answers as entry_of_record() refuses it. */
    if (kind && (d.valid & kFPNodeIDBit) && d.cnid != 0) {
        return pseudo_entry(volume, &t, d.cnid, kind, e);
    }

    return entry_of_record(volume, &t, &d, e);
}

/*!
 * @brief Send an entry as it stands
 *
 * @param[in] req  the request
 * @param[in] e    the entry
 */
static void send_entry(fuse_req_t req, const struct fuse_entry_param *e)
{
#ifdef __APPLE__
    struct fuse_darwin_entry_param d;
    darwin_entry_of(e, &d);
    fuse_reply_entry(req, &d);
#else
    fuse_reply_entry(req, e);
#endif
}

/*!
 * @brief Send a create's entry and its open
 *
 * @param[in] req  the request
 * @param[in] e    the entry
 * @param[in] fi   the open's file info
 * @returns 0, or a negative errno where the kernel refused the reply
 */
static int send_create(fuse_req_t req, const struct fuse_entry_param *e,
                       const struct fuse_file_info *fi)
{
#ifdef __APPLE__
    struct fuse_darwin_entry_param d;
    darwin_entry_of(e, &d);
    return fuse_reply_create(req, &d, fi);
#else
    return fuse_reply_create(req, e, fi);
#endif
}

/*!
 * @brief Add an entry to a listing's page, its attributes for READDIRPLUS
 *
 * @param[in]  req   the request
 * @param[out] buf   the page's free bytes
 * @param[in]  size  how many
 * @param[in]  name  the entry's name
 * @param[in]  e     the entry, its st_ino the number for d_ino
 * @param[in]  off   the offset of the next entry
 * @param[in]  plus  1 for READDIRPLUS
 * @returns the bytes the entry takes, which it took only where they fit
 */
static size_t add_entry(fuse_req_t req, char *buf, size_t size,
                        const char *name, const struct fuse_entry_param *e,
                        off_t off, int plus)
{
#ifdef __APPLE__
    struct fuse_darwin_entry_param d;
    darwin_entry_of(e, &d);
    return plus ? fuse_add_direntry_plus(req, buf, size, name, &d, off)
           : fuse_add_direntry(req, buf, size, name, &d.attr, off);
#else
    return plus ? fuse_add_direntry_plus(req, buf, size, name, e, off)
           : fuse_add_direntry(req, buf, size, name, &e->attr, off);
#endif
}

/*!
 * @brief Answer an entry with the mount's timeouts
 *
 * @param[in] req  the request
 * @param[in] e    the entry, its number and attributes set
 */
static void reply_entry(fuse_req_t req, struct fuse_entry_param *e)
{
    const struct afp_fuse_mount *m = fuse_req_userdata(req);
    e->attr_timeout = m->attr_timeout;
    e->entry_timeout = m->entry_timeout;
    send_entry(req, e);
}

/*!
 * @brief Answer a lookup
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number, for the log
 * @param[in] name    the name, for the log
 * @param[in] ret     the lookup's answer
 * @param[in] e       the entry, where ret is 0
 */
static void answer_lookup(fuse_req_t req, fuse_ino_t parent, const char *name,
                          int ret, struct fuse_entry_param *e)
{
    const struct afp_fuse_mount *m = fuse_req_userdata(req);
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** lookup %s in %llu: %d", name,
                   (unsigned long long) parent, ret);

    if (ret == -ENOENT && m->negative_timeout > 0) {
        memset(e, 0, sizeof(*e));
        e->entry_timeout = m->negative_timeout;
        send_entry(req, e);
        return;
    }

    if (ret) {
        reply_error(req, ret);
        return;
    }

    reply_entry(req, e);
}

/*!
 * @brief Whether a lookup is of a plain name: not ".", ".." or the view's
 *
 * @param[in] volume  the volume
 * @param[in] parent  the folder's inode number
 * @param[in] name    the name
 * @returns 1 for a plain name
 */
static int plain_name(const struct afp_volume *volume, fuse_ino_t parent,
                      const char *name)
{
    return strcmp(name, ".") != 0 && strcmp(name, "..") != 0
           && !names_pseudo(volume, parent, name);
}

/*!
 * @brief Answer a lookup from its reply, on the thread that ended its call
 *
 * @param[in,out] owner  the struct fs_request, which it frees
 */
static void lookup_finish(void *owner)
{
    struct fs_request *r = owner;
    struct fuse_entry_param e;
    struct afp_dirent d;
    int ret = ml_entry_answer(&r->ask, &d);
    memset(&e, 0, sizeof(e));

    if (ret == 0) {
        ret = entry_of_record(r->m->volume, &r->ask.t, &d, &e);
    }

    answer_lookup(r->req, r->ino, r->ask.t.name, ret, &e);
    request_end(r);
}

/*!
 * @brief Look a name up in a folder
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number
 * @param[in] name    the name
 */
static void fs_lookup(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct fuse_entry_param e;
    struct fs_request *r;
    struct ml_target t;
    struct afp_dirent d;
    int ret;
    memset(&e, 0, sizeof(e));

    if (!plain_name(m->volume, parent, name)) {
        ret = lookup_entry(m->volume, parent, name, &e);
        answer_lookup(req, parent, name, ret, &e);
        return;
    }

    ret = ml_name_target(m->volume, afp_ino_node(parent), name, &t);
    ret = ret ? ret : ml_entry_cached(m->volume, &t, &d);

    if (ret != 1) {
        if (ret == 0) {
            ret = entry_of_record(m->volume, &t, &d, &e);
        }

        answer_lookup(req, parent, name, ret, &e);
        return;
    }

    if ((r = request_new(req)) == NULL) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    r->ino = parent;
    count_rise(m);
    finish_unless_armed(r, ml_entry_ask(m->volume, &t, &r->ask, lookup_finish,
                                        r), lookup_finish);
}

/*!
 * @brief Take the kernel's forget of an inode: nothing counts its lookups
 *
 * @param[in] req      the request
 * @param[in] ino      unused
 * @param[in] nlookup  unused
 */
static void fs_forget(fuse_req_t req, fuse_ino_t ino _U_,
                      uint64_t nlookup _U_)
{
    fuse_reply_none(req);
}

/*!
 * @brief Take the kernel's forget of several inodes
 *
 * @param[in] req     the request
 * @param[in] count   unused
 * @param[in] forgets unused
 */
static void fs_forget_multi(fuse_req_t req, size_t count _U_,
                            struct fuse_forget_data *forgets _U_)
{
    fuse_reply_none(req);
}

/*!
 * @brief Answer a getattr
 *
 * @param[in]     req  the request
 * @param[in]     ino  the inode number
 * @param[in]     ret  the read's answer
 * @param[in,out] st   the attributes, where ret is 0
 */
static void answer_getattr(fuse_req_t req, fuse_ino_t ino, int ret,
                           struct stat *st)
{
    const struct afp_fuse_mount *m = fuse_req_userdata(req);
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** getattr %llu: %d",
                   (unsigned long long) ino, ret);

    if (ret) {
        reply_error(req, ret);
        return;
    }

    st->st_ino = ino;
    reply_attr(req, st, m->attr_timeout);
}

/*!
 * @brief Answer a getattr from its reply, on the thread that ended its call
 *
 * @param[in,out] owner  the struct fs_request, which it frees
 */
static void getattr_finish(void *owner)
{
    struct fs_request *r = owner;
    struct stat st;
    int ret = ml_getattr_answer(&r->ask, &st);
    answer_getattr(r->req, r->ino, ret, &st);
    request_end(r);
}

/*!
 * @brief Read an object's attributes by its inode number
 *
 * @param[in] req  the request
 * @param[in] ino  the inode number
 * @param[in] fi   the handle's file info, or NULL
 */
static void fs_getattr(fuse_req_t req, fuse_ino_t ino,
                       struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fh = fi ? (struct afp_file_info *)(uintptr_t) fi->fh
                               : NULL;
    struct fs_request *r;
    struct stat st;

    if (ml_getattr_cached(m->volume, afp_ino_node(ino), afp_ino_kind(ino), &st)
            == 0) {
        answer_getattr(req, ino, 0, &st);
        return;
    }

    if ((r = request_new(req)) == NULL) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    r->ino = ino;
    count_rise(m);
    finish_unless_armed(r, ml_getattr_ask(m->volume, afp_ino_node(ino),
                                          afp_ino_kind(ino), fh, &r->ask,
                                          getattr_finish, r), getattr_finish);
}

#ifndef __APPLE__
/*!
 * @brief Take a mode change's answer
 *
 * @param[in] ret  ml_setattr_node()'s answer
 * @returns ret, or 0 for bits the server cannot hold
 */
static int chmod_answer(int ret)
{
    if (ret == -EFAULT) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "We don't support these permission bits on this server");
        return 0;
    }

    return ret;
}
#endif

/*!
 * @brief Set an object's mode, owner, group or time by its inode number
 *
 * @param[in] volume  the volume
 * @param[in] ino     the inode number
 * @param[in] which   the ML_SET_* fields to set
 * @param[in] mode    the mode
 * @param[in] uid     the owner
 * @param[in] gid     the group
 * @param[in] mtime   the modification time
 * @returns ml_setattr_node()'s answer, or -EPERM for a pseudo-file
 */
static int set_node(struct afp_volume *volume, fuse_ino_t ino,
                    unsigned int which, mode_t mode, uid_t uid, gid_t gid,
                    time_t mtime)
{
    return afp_ino_kind(ino) != 0 ? -EPERM
           : ml_setattr_node(volume, afp_ino_node(ino), which, mode, uid, gid,
                             mtime);
}

/*!
 * @brief Take a time change's answer
 *
 * @param[in] ret  ml_setattr_node()'s answer
 * @returns ret, or 0 for a refusal, no support or a missing object
 */
static int utimens_answer(int ret)
{
    return ret == -ENOSYS || ret == -EPERM || ret == -ENOENT || ret == -EACCES
           ? 0 : ret;
}

#ifdef __APPLE__
/*!
 * @brief Set or clear a file's invisible Finder flag from UF_HIDDEN
 *
 * @param[in] volume  volume of the file
 * @param[in] node    the file's node ID
 * @param[in] flags   chflags(2) flags, of which only UF_HIDDEN counts
 * @returns 0, or a negative errno
 */
static int apply_chflags(struct afp_volume *volume, uint32_t node,
                         unsigned int flags)
{
    char finderinfo[32] = {0};
    uint16_t finder_flags;
    int ret = ml_getxattr_node(volume, node, AFP_XATTR_FINDERINFO, finderinfo,
                               sizeof(finderinfo));

    if (ret < 0 && ret != -ENOATTR && ret != -ENOENT) {
        return ret;
    }

    finder_flags = (uint16_t)(((unsigned int)(unsigned char) finderinfo[8]
                               << 8) | (unsigned char) finderinfo[9]);

    if (flags & UF_HIDDEN) {
        finder_flags |= AFP_FINDERINFO_FLAG_INVISIBLE;
    } else {
        finder_flags &= (uint16_t) ~AFP_FINDERINFO_FLAG_INVISIBLE;
    }

    finderinfo[8] = (char)((finder_flags >> 8) & 0xff);
    finderinfo[9] = (char)(finder_flags & 0xff);
    return ml_setxattr_node(volume, node, AFP_XATTR_FINDERINFO, finderinfo,
                            sizeof(finderinfo), 0);
}
#endif

/*!
 * @brief Set an object's attributes, then answer them
 *
 * The size goes first: a truncation moves the server's time, and one by path
 * opens the file, which a mode without the owner's write would refuse.
 *
 * @param[in] req     the request
 * @param[in] ino     the inode number
 * @param[in] attr    the attributes to set
 * @param[in] to_set  which of them, FUSE_SET_ATTR_* bits
 * @param[in] fi      the handle's file info, or NULL
 */
static void set_attributes(fuse_req_t req, fuse_ino_t ino, struct stat *attr,
                           int to_set, struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct afp_file_info *fh = fi ? (struct afp_file_info *)(uintptr_t) fi->fh
                               : NULL;
    uint32_t node = afp_ino_node(ino);
    unsigned int kind = afp_ino_kind(ino);
    time_t mtime = (to_set & FUSE_SET_ATTR_MTIME_NOW) ? time(NULL)
                   : attr->st_mtime;
    struct stat st;
    int ret = 0;
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** setattr %llu to_set=0x%x",
                   (unsigned long long) ino, to_set);
    count_rise(m);

    /* An access time alone, which FreeBSD sets at a read's close, sends the
     * server nothing. */
    if ((volume->extra_flags & VOLUME_EXTRA_FLAGS_KEEPCACHE)
            && (to_set & ~(FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_ATIME_NOW))) {
        afp_kept_change(&m->kept, ino);
    }

#ifdef __APPLE__

    /* A pseudo-file has no Finder flags of its own. */
    if (to_set & FUSE_SET_ATTR_FLAGS) {
        ret = kind ? -EPERM : apply_chflags(volume, node, attr->st_flags);
    }

#endif

    if (ret == 0 && (to_set & FUSE_SET_ATTR_SIZE)) {
        ret = fh ? ml_ftruncate(volume, fh, attr->st_size)
              : ml_truncate_node(volume, node, kind, attr->st_size);
    }

#ifdef __APPLE__

    if (ret == 0) {
        unsigned int which = ((to_set & FUSE_SET_ATTR_MODE) ? ML_SET_MODE : 0)
                             | ((to_set & FUSE_SET_ATTR_UID) ? ML_SET_UID : 0)
                             | ((to_set & FUSE_SET_ATTR_GID) ? ML_SET_GID : 0)
                             | ((to_set & (FUSE_SET_ATTR_MTIME
                                           | FUSE_SET_ATTR_MTIME_NOW))
                                ? ML_SET_MTIME : 0);

        /* A safe-save goes on past a change refused or unsupported, and
         * past kFPObjectNotFound, which a catalog update gives for a moment. */
        if (which) {
            ret = utimens_answer(set_node(volume, ino, which, attr->st_mode,
                                          attr->st_uid, attr->st_gid,
                                          mtime));
        }
    }

#else

    if (ret == 0 && (to_set & FUSE_SET_ATTR_MODE)) {
        ret = chmod_answer(set_node(volume, ino, ML_SET_MODE, attr->st_mode,
                                    0, 0, 0));
    }

    if (ret == 0 && (to_set & (FUSE_SET_ATTR_UID | FUSE_SET_ATTR_GID))) {
        unsigned int which = ((to_set & FUSE_SET_ATTR_UID) ? ML_SET_UID : 0)
                             | ((to_set & FUSE_SET_ATTR_GID) ? ML_SET_GID : 0);
        ret = set_node(volume, ino, which, 0,
                       (to_set & FUSE_SET_ATTR_UID) ? attr->st_uid
                       : (uid_t) -1,
                       (to_set & FUSE_SET_ATTR_GID) ? attr->st_gid
                       : (gid_t) -1, 0);
    }

    /* AFP keeps no access time. */
    if (ret == 0
            && (to_set & (FUSE_SET_ATTR_MTIME | FUSE_SET_ATTR_MTIME_NOW))) {
        ret = utimens_answer(set_node(volume, ino, ML_SET_MTIME, 0, 0, 0,
                                      mtime));
    }

#endif

    if (ret == 0) {
        ret = ml_getattr_node(volume, node, kind, fh, &st);
    }

    if (ret) {
        reply_error(req, ret);
        count_fall(m);
        return;
    }

    st.st_ino = ino;
    reply_attr(req, &st, m->attr_timeout);
    count_fall(m);
}

#ifdef __APPLE__
/*!
 * @brief Set an object's attributes from macFUSE's form of them
 *
 * @param[in] req     the request
 * @param[in] ino     the inode number
 * @param[in] dattr   the attributes to set
 * @param[in] to_set  which of them, FUSE_SET_ATTR_* bits
 * @param[in] fi      the handle's file info, or NULL
 */
static void fs_setattr(fuse_req_t req, fuse_ino_t ino,
                       struct fuse_darwin_attr *dattr, int to_set,
                       struct fuse_file_info *fi)
{
    struct stat attr;
    memset(&attr, 0, sizeof(attr));
    attr.st_mode = dattr->mode;
    attr.st_uid = dattr->uid;
    attr.st_gid = dattr->gid;
    attr.st_size = (off_t) dattr->size;
    attr.st_mtimespec = dattr->mtimespec;
    attr.st_flags = dattr->flags;
    set_attributes(req, ino, &attr, to_set, fi);
}
#endif

/*!
 * @brief Read a symbolic link's target
 *
 * @param[in] req  the request
 * @param[in] ino  the link's inode number
 */
static void fs_readlink(fuse_req_t req, fuse_ino_t ino)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    char target[PATH_MAX + 1];
    int ret;
    count_rise(m);
    ret = afp_ino_kind(ino) ? -EINVAL
          : ml_readlink_node(m->volume, afp_ino_node(ino), target,
                             sizeof(target));

    if (ret) {
        reply_error(req, ret);
    } else {
        fuse_reply_readlink(req, target);
    }

    count_fall(m);
}

/*!
 * @brief Answer a change that made an object with the object's entry
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number
 * @param[in] name    the new object's name
 * @param[in] ret     the change's answer
 */
static void reply_made(fuse_req_t req, fuse_ino_t parent, const char *name,
                       int ret)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct fuse_entry_param e;

    if (ret == 0) {
        ret = lookup_entry(m->volume, parent, name, &e);
    }

    if (ret) {
        reply_error(req, ret);
        return;
    }

    reply_entry(req, &e);
}

/*!
 * @brief Make a regular file exclusively, as libfuse's mknod does
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number
 * @param[in] name    the file's name
 * @param[in] mode    its kind and mode
 * @param[in] rdev    unused
 */
static void fs_mknod(fuse_req_t req, fuse_ino_t parent, const char *name,
                     mode_t mode, dev_t rdev _U_)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct afp_file_info *fp;
    struct ml_target t;
    int ret = S_ISREG(mode) ? change_target(volume, parent, name, &t) : -EPERM;
    count_rise(m);
    ret = ret ? ret : ml_create_open_at(volume, &t, O_WRONLY | O_CREAT
                                        | O_EXCL, mode & 07777, &fp);

    if (ret == 0) {
        ml_close(volume, fp);
        fork_record_put(fp);
    }

    reply_made(req, parent, name, ret);
    count_fall(m);
}

/*!
 * @brief Make a folder
 *
 * @param[in] req     the request
 * @param[in] parent  the parent folder's inode number
 * @param[in] name    the folder's name
 * @param[in] mode    its mode
 */
static void fs_mkdir(fuse_req_t req, fuse_ino_t parent, const char *name,
                     mode_t mode)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct ml_target t;
    int ret = change_target(volume, parent, name, &t);
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** mkdir of %s", name);
    reply_made(req, parent, name, ret ? ret : ml_mkdir_at(volume, &t, mode));
}

/*!
 * @brief Delete a file, or hide one the mount holds open
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number
 * @param[in] name    the file's name
 */
static void fs_unlink(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct ml_tail tail;
    struct ml_target t;
    int ret = change_target(m->volume, parent, name, &t);
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** unlink of %s", name);

    if (ret) {
        reply_error(req, ret);
        return;
    }

    count_rise(m);
    ret = ml_unlink_at(m->volume, &t, &tail);
    reply_error(req, ret);
    ml_tail_run(&tail);
    count_fall(m);
}

/*!
 * @brief Delete an empty folder
 *
 * @param[in] req     the request
 * @param[in] parent  the parent folder's inode number
 * @param[in] name    the folder's name
 */
static void fs_rmdir(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct ml_target t;
    int ret = change_target(volume, parent, name, &t);
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** rmdir of %s", name);
    reply_error(req, ret ? ret : ml_rmdir_at(volume, &t));
}

/*!
 * @brief Make a symbolic link
 *
 * @param[in] req     the request
 * @param[in] link    the link's target
 * @param[in] parent  the folder's inode number
 * @param[in] name    the link's name
 */
static void fs_symlink(fuse_req_t req, const char *link, fuse_ino_t parent,
                       const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct ml_target t;
    int ret = change_target(volume, parent, name, &t);
    count_rise(m);

    if (ret == 0) {
        ret = ml_symlink_at(volume, link, &t);

        if (ret == -ENOSYS) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "The server makes no symlinks");
        }
    }

    reply_made(req, parent, name, ret);
    count_fall(m);
}

/*!
 * @brief Rename or move an object
 *
 * @param[in] req        the request
 * @param[in] parent     the source's folder
 * @param[in] name       the source's name
 * @param[in] newparent  the destination's folder
 * @param[in] newname    the destination's name
 * @param[in] flags      renameat2(2)'s flags, or renamex_np(2)'s on macOS
 */
static void fs_rename(fuse_req_t req, fuse_ino_t parent, const char *name,
                      fuse_ino_t newparent, const char *newname,
                      unsigned int flags)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    unsigned int ml_flags = ML_RENAME_REPLACE;
    struct ml_target from;
    struct ml_target to;
    struct ml_tail tail;
    int ret = 0;
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** rename %s in %llu -> %s in %llu flags=0x%x", name,
                   (unsigned long long) parent, newname,
                   (unsigned long long) newparent, flags);
#ifdef __APPLE__

    if (flags & RENAME_EXCL) {
        ml_flags = ML_RENAME_EXCL;
    } else if (flags & ~RENAME_SWAP) {
        ret = -EINVAL;
    }

#else

    /* The move alone, as a lookup the cache answers may miss a taken name. */
    if (flags == RENAME_NOREPLACE) {
        ml_flags = ML_RENAME_EXCL;
    } else if (flags != 0) {
        ret = -EINVAL;
    }

#endif

    if (ret == 0 && (names_pseudo(volume, parent, name)
                     || names_pseudo(volume, newparent, newname))) {
        ret = -ENOENT;
    }

    ret = ret ? ret : ml_name_target(volume, afp_ino_node(parent), name, &from);
    ret = ret ? ret : ml_name_target(volume, afp_ino_node(newparent), newname,
                                     &to);

    if (ret) {
        reply_error(req, ret);
        return;
    }

    count_rise(m);
#ifdef __APPLE__

    if (flags & RENAME_SWAP) {
        ret = ml_swap_at(volume, &from, &to, &tail);
    } else {
        ret = ml_rename_flags_at(volume, &from, &to, ml_flags, &tail);
    }

#else
    ret = ml_rename_flags_at(volume, &from, &to, ml_flags, &tail);
#endif
    reply_error(req, ret);
    ml_tail_run(&tail);
    count_fall(m);
}

/*!
 * @brief Tell the kernel how a handle writes and closes
 *
 * Only a handle that may write behind has a failure for close(2) to return.
 *
 * @param[in]     m   the mount
 * @param[in,out] fi  the kernel's file info of the open
 * @param[in]     fp  the handle
 */
static void set_handle_flags(const struct afp_fuse_mount *m,
                             struct fuse_file_info *fi,
                             const struct afp_file_info *fp _U_)
{
#ifdef HAVE_FUSE_NOFLUSH
    fi->noflush = !fp->writes_behind;
#endif
    /* Past the page cache an asynchronous append's pieces leave together, in
     * no order, and no flush follows a synchronous write. */
    fi->direct_io = m->direct_write
                    && (fi->flags & (O_ACCMODE | O_APPEND | O_SYNC | O_DSYNC
                                     | O_DIRECT)) == O_WRONLY;
}

/*!
 * @brief Open a file, or a pseudo-file, by its inode number
 *
 * A stale open drops the kernel's attributes of the inode, but on FreeBSD,
 * whose notification would wait for the vnode lock the opening call holds.
 *
 * @param[in] req  the request
 * @param[in] ino  the inode number
 * @param[in] fi   the open's file info, which receives the handle
 */
static void fs_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fp;
    int ret;
    count_rise(m);
    ret = ml_open_node(m->volume, afp_ino_node(ino), afp_ino_kind(ino),
                       fi->flags, &fp);

    if (ret) {
        reply_error(req, ret);
        count_fall(m);
        return;
    }

    fi->fh = (uint64_t)(uintptr_t) fp;
    set_handle_flags(m, fi, fp);

    if (!fp->resource
            && (m->volume->extra_flags & VOLUME_EXTRA_FLAGS_KEEPCACHE)) {
        fi->keep_cache = afp_kept_open(&m->kept, ino, fp);
    }

#ifndef __FreeBSD__

    if (fp->stale) {
        fuse_lowlevel_notify_inval_inode(m->se, ino, -1, 0);
    }

#endif
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** cache open ino=%llu flags=0x%x forkid=%d writable=%u "
                   "resource=%u", (unsigned long long) ino, fi->flags,
                   __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED),
                   fp->writable, fp->resource);

    if (fuse_reply_open(req, fi) != 0) {
        afp_kept_failed(&m->kept, ino, fp);
        ml_close(m->volume, fp);
        fork_record_put(fp);
    }

    count_fall(m);
}

/*!
 * @brief Create and open a file
 *
 * @param[in] req     the request
 * @param[in] parent  the folder's inode number
 * @param[in] name    the file's name
 * @param[in] mode    its mode
 * @param[in] fi      the open's file info, which receives the handle
 */
static void fs_create(fuse_req_t req, fuse_ino_t parent, const char *name,
                      mode_t mode, struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct fuse_entry_param e;
    struct afp_file_info *fp;
    struct ml_target t;
    uint32_t node;
    int ret = change_target(volume, parent, name, &t);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** create of %s with mode 0%o, flags 0x%x", name, mode,
                   fi->flags);
    count_rise(m);
    ret = ret ? ret : ml_create_open_at(volume, &t, fi->flags, mode, &fp);

    if (ret) {
        reply_error(req, ret);
        count_fall(m);
        return;
    }

    memset(&e, 0, sizeof(e));
    node = __atomic_load_n(&fp->cnid, __ATOMIC_RELAXED);
    ret = node ? ml_getattr_node(volume, node, 0, fp, &e.attr) : -EIO;

    if (ret) {
        ml_close(volume, fp);
        fork_record_put(fp);
        reply_error(req, ret);
        count_fall(m);
        return;
    }

    e.ino = afp_ino(node, 0);
    e.attr.st_ino = e.ino;
    e.attr_timeout = m->attr_timeout;
    e.entry_timeout = m->entry_timeout;
    fi->fh = (uint64_t)(uintptr_t) fp;
    set_handle_flags(m, fi, fp);

    if (volume->extra_flags & VOLUME_EXTRA_FLAGS_KEEPCACHE) {
        (void) afp_kept_open(&m->kept, e.ino, fp);
    }

    if (send_create(req, &e, fi) != 0) {
        afp_kept_failed(&m->kept, e.ino, fp);
        ml_close(volume, fp);
        fork_record_put(fp);
    }

    count_fall(m);
}

/* The page an I/O buffer starts on and is sized in */
#define AFP_FUSE_PAGE 4096U

/* A worker's read buffer, which grows to its largest request */
struct read_buffer {
    alignas(AFP_LINE) char *bytes;
    size_t size;
};

static pthread_once_t read_once = PTHREAD_ONCE_INIT;
static pthread_key_t read_key;

/*!
 * @brief Free a worker's read buffer as its thread ends
 *
 * @param[in] p  the struct read_buffer
 */
static void read_buffer_free(void *p)
{
    struct read_buffer *b = p;
    free(b->bytes);
    free(b);
}

/*!
 * @brief Make the key of the workers' read buffers, once
 */
static void read_key_make(void)
{
    (void) pthread_key_create(&read_key, read_buffer_free);
}

/*!
 * @brief Read a request's bytes into the caller's answer
 *
 * The worker's buffer grows in whole pages to the request and stays: macOS's
 * reply copies into it, and a reply cut short at it would read as the end.
 *
 * @param[in] volume  volume of the fork
 * @param[in] fp      the open fork, or a pseudo-file
 * @param[in] size    the bytes asked
 * @param[in] offset  where they start
 * @param[in] answer  the caller's answer, called exactly once, with -ENOMEM
 *                    where the buffer cannot grow
 * @param[in] arg     its argument
 * @returns the answer's result
 */
int afp_fuse_read(struct afp_volume *volume, struct afp_file_info *fp,
                  size_t size, off_t offset, ml_read_answer_fn answer,
                  void *arg)
{
    struct read_buffer *b;
    (void) pthread_once(&read_once, read_key_make);
    b = pthread_getspecific(read_key);

    if (!b) {
        b = afpc_line_calloc(sizeof(*b));

        if (!b) {
            return answer(arg, NULL, 0, 0, -ENOMEM);
        }

        if (pthread_setspecific(read_key, b) != 0) {
            free(b);
            return answer(arg, NULL, 0, 0, -ENOMEM);
        }
    }

    if (b->size < size) {
        size_t pages = (size + AFP_FUSE_PAGE - 1) / AFP_FUSE_PAGE;
        void *grown;

        if (afpc_point(AFPC_POINT_READ_GROW, b)
                || posix_memalign(&grown, AFP_FUSE_PAGE,
                                  pages * AFP_FUSE_PAGE) != 0) {
            return answer(arg, NULL, 0, 0, -ENOMEM);
        }

        free(b->bytes);
        b->bytes = grown;
        b->size = pages * AFP_FUSE_PAGE;
    }

    return ml_read_answer(volume, b->bytes, size, offset, fp, answer, arg);
}

/*!
 * @brief Reply to a read with its bytes where they lie
 *
 * On macOS the pieces go through the worker's buffer, which outlives the
 * reply, as macFUSE's reading of a reply's memory is not known.
 *
 * @param[in] arg     the request
 * @param[in] pieces  the read's bytes
 * @param[in] count   how many pieces
 * @param[in] eof     unused: a short reply is the file's end
 * @param[in] error   0, or the read's negative errno, its bytes unanswered,
 *                    as a short reply would read as the end
 * @returns the reply's result
 */
static int reply_read(void *arg, const struct iovec *pieces,
                      unsigned int count, int eof, int error)
{
    fuse_req_t req = arg;
    (void) eof;

    if (error < 0) {
        return fuse_reply_err(req, -error);
    }

#ifdef __APPLE__
    {
        const struct read_buffer *b = pthread_getspecific(read_key);
        size_t at = ml_pieces_copy(b->bytes, pieces, count);
        int rc = fuse_reply_buf(req, b->bytes, at);
        log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** read reply %zu bytes rc=%d", at, rc);
        return rc;
    }
#else

    if (count <= 1) {
        return fuse_reply_buf(req, count ? pieces[0].iov_base : NULL,
                              count ? pieces[0].iov_len : 0);
    }

    return fuse_reply_iov(req, pieces, (int) count);
#endif
}

/*!
 * @brief Read from a handle's fork
 *
 * @param[in] req     the request
 * @param[in] ino     the inode number, for the log
 * @param[in] size    the bytes asked
 * @param[in] offset  where they start
 * @param[in] fi      the handle's file info
 */
static void fs_read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t offset,
                    struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fp = (struct afp_file_info *)(uintptr_t) fi->fh;
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** cache read ino=%llu offset=%llu size=%zu",
                   (unsigned long long) ino, (unsigned long long) offset, size);

    if (!fp) {
        fuse_reply_err(req, EBADF);
        return;
    }

    /* The release follows the reply, and FreeBSD and macOS run destroy on
     * a worker with no wait for the others: every read is counted. */
    count_rise(m);
    (void) afp_fuse_read(m->volume, fp, size, offset, reply_read, req);
    count_fall(m);
}

/*!
 * @brief Write to a handle's fork
 *
 * @param[in] req     the request
 * @param[in] ino     the inode number, for the log
 * @param[in] data    the bytes
 * @param[in] size    how many
 * @param[in] offset  where they go
 * @param[in] fi      the handle's file info, with the file's flags and
 *                    whether a page is being written back
 */
static void fs_write(fuse_req_t req, fuse_ino_t ino, const char *data,
                     size_t size, off_t offset, struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fp = (struct afp_file_info *)(uintptr_t) fi->fh;
#ifdef __linux__
    /* The kernel's offset may come from a cached length, so an append goes
     * to the server's end; a write-back and a direct write keep offsets. */
    int append = !fi->writepage
                 && (fi->flags & (O_APPEND | O_DIRECT)) == O_APPEND;
#else
    /* Other kernels may not pass a write's flags, and a write-back sent to
     * the end would land twice. */
    int append = 0;
#endif
    int ret;
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** cache write ino=%llu offset=%llu size=%llu",
                   (unsigned long long) ino, (unsigned long long) offset,
                   (unsigned long long) size);

    if (!fp) {
        fuse_reply_err(req, EBADF);
        return;
    }

    ret = ml_write(m->volume, data, size, offset, append, fp);

    if (ret < 0) {
        reply_error(req, ret);
        return;
    }

    fuse_reply_write(req, (size_t) ret);
}

/*!
 * @brief Send what a handle holds and wait for its writes, for close(2)
 *
 * @param[in] req  the request
 * @param[in] ino  the inode number, for the log
 * @param[in] fi   the handle's file info
 */
static void fs_flush(fuse_req_t req, fuse_ino_t ino,
                     struct fuse_file_info *fi)
{
    struct afp_file_info *fp = (struct afp_file_info *)(uintptr_t) fi->fh;
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** flush ino=%llu",
                   (unsigned long long) ino);
    fuse_reply_err(req, fp ? -ml_flush(fp) : 0);
}

/*!
 * @brief Close a handle the kernel releases, and free it
 *
 * @param[in] req  the request
 * @param[in] ino  the inode number, for the log
 * @param[in] fi   the handle's file info
 */
static void fs_release(fuse_req_t req, fuse_ino_t ino,
                       struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fp = (struct afp_file_info *)(uintptr_t) fi->fh;
    count_rise(m);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** cache release ino=%llu forkid=%d",
                   (unsigned long long) ino,
                   fp ? __atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) : -1);

    if (fp) {
        /* A reader records before its close leaves, for an open sent at once;
         * a writer forgets the record once its close sent what it held. */
        if (!fp->writable) {
            afp_kept_release(&m->kept, ino, fp);
        }

        ml_close(m->volume, fp);

        if (fp->writable) {
            afp_kept_release(&m->kept, ino, fp);
        }

        fork_record_put(fp);
    }

    fi->fh = 0;
    fuse_reply_err(req, 0);
    count_fall(m);
}

/*!
 * @brief Flush a handle's fork to the server's disk for fsync(2)
 *
 * @param[in] req       the request
 * @param[in] ino       unused
 * @param[in] datasync  unused: fdatasync(2) flushes the same way
 * @param[in] fi        the handle's file info
 */
static void fs_fsync(fuse_req_t req, fuse_ino_t ino _U_, int datasync _U_,
                     struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_file_info *fp = (struct afp_file_info *)(uintptr_t) fi->fh;
    fuse_reply_err(req, fp ? -ml_fsync(m->volume, fp) : EBADF);
}

/*! @brief An open folder: its listing, taken at its open and at a rewind */
struct dir_stream {
    struct afp_listing listing;
    /*! whether no page has come from the listing yet */
    int fresh;
    uint32_t parent;
};

/*!
 * @brief Take a folder's listing for its stream
 *
 * @param[in]     volume  the volume
 * @param[in]     ino     the folder's inode number
 * @param[in,out] s       the stream
 * @returns 0, or a negative errno: -ESTALE where no folder holds the number
 */
static int list_folder(struct afp_volume *volume, fuse_ino_t ino,
                       struct dir_stream *s)
{
    uint32_t node = afp_ino_node(ino);
    unsigned int kind = afp_ino_kind(ino);
    struct ml_target t;
    int ret;
    afp_listing_free(&s->listing);
    memset(&s->listing, 0, sizeof(s->listing));
    memset(&t, 0, sizeof(t));
    t.did = node;
    ret = kind == AFP_META_APPLEDOUBLE
          ? appledouble_readdir_kind(volume, &t, kind, &s->listing)
          : ml_list_node(volume, node, &s->listing);

    if (ret == 0) {
        /* Under a .AppleDouble folder ".." is the folder itself. */
        s->parent = node;
        ret = kind ? 0 : ml_parent_node(volume, node, &s->parent);
    }

    s->fresh = ret == 0;
    return ret;
}

/*!
 * @brief Open a folder's stream, and take its listing
 *
 * A folder whose ID names nothing fails the open, which Linux's path calls
 * retry after looking each name up again.
 *
 * @param[in] req  the request
 * @param[in] ino  the folder's inode number
 * @param[in] fi   the open's file info, which receives the stream
 */
static void fs_opendir(fuse_req_t req, fuse_ino_t ino,
                       struct fuse_file_info *fi)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    unsigned int kind = afp_ino_kind(ino);
    struct dir_stream *s;
    int ret;

    if (kind != 0 && kind != AFP_META_APPLEDOUBLE) {
        fuse_reply_err(req, ENOTDIR);
        return;
    }

    s = calloc(1, sizeof(*s));

    if (!s) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    ret = list_folder(m->volume, ino, s);

    if (ret) {
        afp_listing_free(&s->listing);
        free(s);
        reply_error(req, ret);
        return;
    }

    fi->fh = (uint64_t)(uintptr_t) s;

    if (fuse_reply_open(req, fi) != 0) {
        afp_listing_free(&s->listing);
        free(s);
    }
}

/*!
 * @brief Flag the entries whose name the listing holds more than once
 *
 * A lookup of such a name reaches one of its objects, whose attributes no
 * entry of the name can promise.
 *
 * @param[in] l  the listing
 * @returns a flag per entry, set for a repeated name, which the caller
 *          frees, or NULL without memory
 */
static uint8_t *repeated_names(const struct afp_listing *l)
{
    uint8_t *repeated = calloc(l->count, sizeof(*repeated));
    uint32_t *named = afp_listing_by_name(l, l->count);

    if (repeated == NULL || named == NULL) {
        free(repeated);
        free(named);
        return NULL;
    }

    for (uint32_t i = 1; i < l->count; i++) {
        if (strcmp(afp_dirent_name(l, &l->entries[named[i - 1]]),
                   afp_dirent_name(l, &l->entries[named[i]])) == 0) {
            repeated[named[i - 1]] = 1;
            repeated[named[i]] = 1;
        }
    }

    free(named);
    return repeated;
}

/*!
 * @brief Serve a page of a folder's stream by offset
 *
 * An entry without attributes goes with node ID 0, its number in st_ino for
 * d_ino alone, which the kernel does not count.
 *
 * @param[in] req     the request
 * @param[in] ino     the folder's inode number
 * @param[in] size    the page's bytes
 * @param[in] offset  the kernel's position: the offset of the last entry it
 *                    took, or a seekdir(3) value
 * @param[in] fi      the stream's file info
 * @param[in] plus    1 for READDIRPLUS
 */
static void read_folder(fuse_req_t req, fuse_ino_t ino, size_t size,
                        off_t offset, struct fuse_file_info *fi, int plus)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct dir_stream *s = (struct dir_stream *)(uintptr_t) fi->fh;
    const struct afp_listing *l = &s->listing;
    unsigned int kind = afp_ino_kind(ino);
    /* The repeat flags of a page that carries attributes, else NULL */
    uint8_t *repeated;
    size_t used = 0;
    char *page;

    /* A rewind lists again. */
    if (offset == 0 && !s->fresh) {
        int ret = list_folder(volume, ino, s);

        if (ret) {
            reply_error(req, ret);
            return;
        }
    }

    /* Later pages are older than their requests: they would undo the
     * mount's changes since the listing. */
    repeated = plus && kind == 0 && s->fresh ? repeated_names(l) : NULL;
    s->fresh = 0;
    page = malloc(size);

    if (!page) {
        free(repeated);
        fuse_reply_err(req, ENOMEM);
        return;
    }

    for (off_t o = offset; o < (off_t) l->count + 2; o++) {
        const struct afp_dirent *d = o < 2 ? NULL : &l->entries[o - 2];
        const char *name = d ? afp_dirent_name(l, d) : o == 0 ? "." : "..";
        struct fuse_entry_param e;
        size_t need;
        memset(&e, 0, sizeof(e));

        if (!d) {
            e.attr.st_ino = o == 0 ? ino : afp_ino(s->parent, 0);
            e.attr.st_mode = S_IFDIR;
        } else {
            uint32_t entry_kind = d->kind;
            e.attr.st_ino = afp_ino(d->cnid, entry_kind);
            e.attr.st_mode = afp_dirent_mode(d) & S_IFMT;

            /* A name the view answers for, listed twice, or changed by the
             * mount since the listing has no attributes an entry can promise */
            if (repeated != NULL && !repeated[o - 2] && entry_kind == 0
                    && d->cnid != 0 && !names_pseudo(volume, ino, name)) {
                struct ml_target t;
                struct afp_dirent copy = *d;
                t.did = afp_ino_node(ino);
                snprintf(t.name, sizeof(t.name), "%s", name);
                t.afp_name[0] = '\0';

                if (ml_listed_to_stat(volume, l, &t, &copy, &e.attr) == 0) {
                    e.ino = afp_ino(d->cnid, 0);
                    e.attr.st_ino = e.ino;
                    e.attr_timeout = m->attr_timeout;
                    e.entry_timeout = m->entry_timeout;
                }
            }
        }

        need = add_entry(req, page + used, size - used, name, &e, o + 1,
                         plus);

        if (need > size - used) {
            break;
        }

        used += need;
    }

    fuse_reply_buf(req, page, used);
    free(page);
    free(repeated);
}

/*!
 * @brief Serve a page of a folder's names
 *
 * @param[in] req     the request
 * @param[in] ino     the folder's inode number
 * @param[in] size    the page's bytes
 * @param[in] offset  the kernel's position
 * @param[in] fi      the stream's file info
 */
static void fs_readdir(fuse_req_t req, fuse_ino_t ino, size_t size,
                       off_t offset, struct fuse_file_info *fi)
{
    read_folder(req, ino, size, offset, fi, 0);
}

/*!
 * @brief Serve a page of names with their attributes, Linux's READDIRPLUS
 *
 * @param[in] req     the request
 * @param[in] ino     the folder's inode number
 * @param[in] size    the page's bytes
 * @param[in] offset  the kernel's position
 * @param[in] fi      the stream's file info
 */
static void fs_readdirplus(fuse_req_t req, fuse_ino_t ino, size_t size,
                           off_t offset, struct fuse_file_info *fi)
{
    read_folder(req, ino, size, offset, fi, 1);
}

/*!
 * @brief Free a folder's stream and its listing
 *
 * @param[in] req  the request
 * @param[in] ino  unused
 * @param[in] fi   the stream's file info
 */
static void fs_releasedir(fuse_req_t req, fuse_ino_t ino _U_,
                          struct fuse_file_info *fi)
{
    struct dir_stream *s = (struct dir_stream *)(uintptr_t) fi->fh;

    if (s) {
        afp_listing_free(&s->listing);
        free(s);
    }

    fuse_reply_err(req, 0);
}

/*!
 * @brief Flush a folder for fsync(2), which has nothing buffered
 *
 * @param[in] req       the request
 * @param[in] ino       unused
 * @param[in] datasync  unused
 * @param[in] fi        unused
 */
static void fs_fsyncdir(fuse_req_t req, fuse_ino_t ino _U_, int datasync _U_,
                        struct fuse_file_info *fi _U_)
{
    fuse_reply_err(req, 0);
}

/*!
 * @brief Answer a statfs
 *
 * @param[in] req  the request
 * @param[in] st   the volume's figures
 */
static void reply_statfs(fuse_req_t req, const struct statvfs *st)
{
#ifdef __APPLE__
    struct statfs fs;
    memset(&fs, 0, sizeof(fs));
    fs.f_bsize = (uint32_t) st->f_bsize;
    fs.f_blocks = st->f_blocks;
    fs.f_bfree = st->f_bfree;
    fs.f_bavail = st->f_bavail;
    /* AFP has no inode counts, but macOS copy preflight treats zero free
     * files as a hard destination limit. */
    fs.f_files = st->f_files ? st->f_files : (st->f_blocks ? st->f_blocks : 1);
    fs.f_ffree = st->f_ffree ? st->f_ffree
                 : (st->f_bfree < fs.f_files ? st->f_bfree : fs.f_files);
    fuse_reply_statfs(req, &fs);
#else
    fuse_reply_statfs(req, st);
#endif
}

/*!
 * @brief Answer a statfs from its reply, on the thread that ended its call
 *
 * @param[in,out] owner  the struct fs_request, which it frees
 */
static void statfs_finish(void *owner)
{
    struct fs_request *r = owner;
    struct statvfs st;
    int ret = ml_statfs_answer(&r->ask, &st);

    if (ret) {
        reply_error(r->req, ret);
    } else {
        reply_statfs(r->req, &st);
    }

    request_end(r);
}

/*!
 * @brief Read a volume's size and free space with FPGetVolParms
 *
 * @param[in] req  the request
 * @param[in] ino  unused
 */
static void fs_statfs(fuse_req_t req, fuse_ino_t ino _U_)
{
    struct fs_request *r = request_new(req);

    if (!r) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    count_rise(r->m);
    finish_unless_armed(r, ml_statfs_ask(r->m->volume, &r->ask,
                                         statfs_finish, r), statfs_finish);
}

/*!
 * @brief Whether a name lies in a namespace the kernel keeps for itself
 *
 * Off macOS the mount lists every AFP attribute under user., so a
 * security., system. or trusted. name has no AFP attribute behind it.
 *
 * @param[in] name  the attribute's name
 * @returns 1 for such a name, 0 for any other
 */
static int in_kernel_namespace(const char *name)
{
#ifdef __APPLE__
    (void)name;
    return 0;
#else
    return strncmp(name, "security.", sizeof("security.") - 1U) == 0
           || strncmp(name, "system.", sizeof("system.") - 1U) == 0
           || strncmp(name, "trusted.", sizeof("trusted.") - 1U) == 0;
#endif
}

/*!
 * @brief Answer ENOENT to an attribute call on a pseudo-file of the view
 *
 * @param[in] req   the request
 * @param[in] ino   the inode number
 * @param[in] name  the attribute's name, or NULL for a list
 * @returns 1 where it answered, 0 for an object's inode or a kernel name
 */
static int view_has_no_attributes(fuse_req_t req, fuse_ino_t ino,
                                  const char *name)
{
    if (afp_ino_kind(ino) == 0 || (name && in_kernel_namespace(name))) {
        return 0;
    }

    fuse_reply_err(req, ENOENT);
    return 1;
}

/*!
 * @brief Answer an attribute's read: its length, or its bytes
 *
 * @param[in] req    the request
 * @param[in] value  the bytes, or NULL for a size of 0
 * @param[in] ret    the read's answer: the length, or a negative errno
 */
static void reply_xattr_value(fuse_req_t req, const char *value, int ret)
{
    if (ret < 0) {
        reply_error(req, ret);
    } else if (!value) {
        fuse_reply_xattr(req, (size_t) ret);
    } else {
        fuse_reply_buf(req, value, (size_t) ret);
    }
}

/*!
 * @brief Answer a getxattr from its reply, on the thread that ended its call
 *
 * @param[in,out] owner  the struct fs_request, which it frees
 */
static void getxattr_finish(void *owner)
{
    struct fs_request *r = owner;
    reply_xattr_value(r->req, NULL, ml_getxattr_answer(&r->ask));
    request_end(r);
}

/*!
 * @brief Answer an attribute's length from the cache, else by FPGetExtAttr
 *
 * @param[in] req   the request
 * @param[in] node  the object's node ID
 * @param[in] name  the attribute's name
 */
static void getxattr_length(fuse_req_t req, uint32_t node, const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    struct fs_request *r;
    int ret;

    if (ml_getxattr_cached(volume, node, name, &ret) == 0) {
        reply_xattr_value(req, NULL, ret);
        return;
    }

    r = request_new(req);

    if (!r) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    count_rise(r->m);
    r->ask.info = malloc(sizeof(*r->ask.info));

    if (!r->ask.info) {
        fuse_reply_err(req, ENOMEM);
        request_end(r);
        return;
    }

    finish_unless_armed(r, ml_getxattr_ask(volume, node, name, &r->ask,
                                           getxattr_finish, r),
                        getxattr_finish);
}

#ifdef __APPLE__
/*!
 * @brief Read an extended attribute, or the resource fork or Finder info
 *
 * @param[in] req       the request
 * @param[in] ino       the object's inode number
 * @param[in] name      the attribute's name
 * @param[in] size      the capacity of the answer, or 0 to ask the length
 * @param[in] position  the offset into the resource fork, 0 for any other
 */
static void fs_getxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                        size_t size, uint32_t position)
#else
/*!
 * @brief Read an extended attribute
 *
 * @param[in] req   the request
 * @param[in] ino   the object's inode number
 * @param[in] name  the attribute's name
 * @param[in] size  the capacity of the answer, or 0 to ask the length
 */
static void fs_getxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                        size_t size)
#endif
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    uint32_t node = afp_ino_node(ino);
    char *value;
    int ret;
    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** getxattr ino=%llu:%s (size=%zu)",
                   (unsigned long long) ino, name, size);

    if (view_has_no_attributes(req, ino, name)) {
        return;
    }

    value = size ? malloc(size) : NULL;

    if (size && !value) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

#ifdef __APPLE__

    if (strcmp(name, AFP_XATTR_RESOURCEFORK) == 0
            || strcmp(name, AFP_XATTR_FINDERINFO) == 0) {
        count_rise(m);
        ret = strcmp(name, AFP_XATTR_RESOURCEFORK) == 0
              ? ml_getresourcefork_node(volume, node, value, size, position)
              : position != 0 ? -EOPNOTSUPP
              : ml_getxattr_node(volume, node, name, value, size);
        reply_xattr_value(req, value, ret);
        count_fall(m);
        free(value);
        return;
    }

    /* AFP has no positioned attributes. */
    if (position != 0) {
        free(value);
        fuse_reply_err(req, EOPNOTSUPP);
        return;
    }

#endif

    if (in_kernel_namespace(name)) {
        reply_error(req, -ENOATTR);
    } else if (size == 0) {
        getxattr_length(req, node, name);
    } else {
        count_rise(m);
        ret = ml_getxattr_node(volume, node, name, value, size);
        reply_xattr_value(req, value, ret);
        count_fall(m);
    }

    free(value);
}

/*!
 * @brief Map setxattr(2)'s flags to the mid level's
 *
 * @param[in] flags  XATTR_CREATE or XATTR_REPLACE, or 0
 * @returns kXAttrCreate, kXAttrReplace, or 0
 */
static int xattr_flags(int flags)
{
    return ((flags & XATTR_CREATE) ? kXAttrCreate : 0)
           | ((flags & XATTR_REPLACE) ? kXAttrReplace : 0);
}

#ifdef __APPLE__
/*!
 * @brief Set an extended attribute, or the resource fork or Finder info
 *
 * @param[in] req       the request
 * @param[in] ino       the object's inode number
 * @param[in] name      the attribute's name
 * @param[in] value     its value
 * @param[in] size      the value's length
 * @param[in] flags     XATTR_CREATE or XATTR_REPLACE, or 0
 * @param[in] position  the offset into the resource fork, 0 for any other
 */
static void fs_setxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                        const char *value, size_t size, int flags,
                        uint32_t position)
#else
/*!
 * @brief Set an extended attribute
 *
 * @param[in] req    the request
 * @param[in] ino    the object's inode number
 * @param[in] name   the attribute's name
 * @param[in] value  its value
 * @param[in] size   the value's length
 * @param[in] flags  XATTR_CREATE or XATTR_REPLACE, or 0
 */
static void fs_setxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                        const char *value, size_t size, int flags)
#endif
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    uint32_t node = afp_ino_node(ino);
    int ret;

    if (view_has_no_attributes(req, ino, name)) {
        return;
    }

    count_rise(m);
#ifdef __APPLE__

    if (strcmp(name, AFP_XATTR_RESOURCEFORK) == 0) {
        reply_error(req, ml_setresourcefork_flags_node(volume, node, value,
                                                       size, position,
                                                       xattr_flags(flags)));
        count_fall(m);
        return;
    }

    if (position != 0) {
        fuse_reply_err(req, EOPNOTSUPP);
        count_fall(m);
        return;
    }

#endif
    ret = in_kernel_namespace(name) ? -EOPNOTSUPP
          : ml_setxattr_node(volume, node, name, value, size,
                             xattr_flags(flags));
    reply_error(req, ret);
    count_fall(m);
}

/*!
 * @brief Answer a listxattr from its reply, on the thread that ended its call
 *
 * @param[in,out] owner  the struct fs_request, which it frees
 */
static void listxattr_finish(void *owner)
{
    struct fs_request *r = owner;
    reply_xattr_value(r->req, r->list,
                      ml_listxattr_answer(&r->ask, r->list, r->size));
    request_end(r);
}

/*!
 * @brief List an object's extended attributes with FPListExtAttrs
 *
 * @param[in] req   the request
 * @param[in] ino   the object's inode number
 * @param[in] size  the capacity of the answer, or 0 to ask the length
 */
static void fs_listxattr(fuse_req_t req, fuse_ino_t ino, size_t size)
{
    struct fs_request *r;

    if (view_has_no_attributes(req, ino, NULL)) {
        return;
    }

    r = request_new(req);

    if (!r) {
        fuse_reply_err(req, ENOMEM);
        return;
    }

    count_rise(r->m);
    r->size = size;
    r->list = size ? malloc(size) : NULL;
    r->ask.info = malloc(sizeof(*r->ask.info));

    if ((size && !r->list) || !r->ask.info) {
        fuse_reply_err(req, ENOMEM);
        request_end(r);
        return;
    }

    finish_unless_armed(r, ml_listxattr_ask(r->m->volume, afp_ino_node(ino),
                                            r->list, size, &r->ask,
                                            listxattr_finish, r),
                        listxattr_finish);
}

/*!
 * @brief Remove an extended attribute
 *
 * @param[in] req   the request
 * @param[in] ino   the object's inode number
 * @param[in] name  the attribute's name
 */
static void fs_removexattr(fuse_req_t req, fuse_ino_t ino, const char *name)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct afp_volume *volume = m->volume;
    uint32_t node = afp_ino_node(ino);
    int ret;

    if (view_has_no_attributes(req, ino, name)) {
        return;
    }

    count_rise(m);
    ret = in_kernel_namespace(name) ? -ENOATTR
          : ml_removexattr_node(volume, node, name);
    reply_error(req, ret);
    count_fall(m);
}

#ifdef __APPLE__
/*!
 * @brief Answer access(2) on macOS: any mask passes for an object that exists
 *
 * macFUSE passes KAUTH-style masks; the AFP operation enforces access, as
 * the server's ACLs cannot be read here.
 *
 * @param[in] req   the request
 * @param[in] ino   the object's inode number
 * @param[in] mask  the access asked for
 */
static void fs_access(fuse_req_t req, fuse_ino_t ino, int mask)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct stat st;
    int ret = ml_getattr_node(m->volume, afp_ino_node(ino), afp_ino_kind(ino),
                              NULL, &st);

    if (ret == 0 && (mask & ~(AFP_ACCESS_UNKNOWN_BITS | AFP_ACCESS_READ_BITS
                              | AFP_ACCESS_WRITE_BITS | AFP_ACCESS_OWNER_BITS
                              | AFP_ACCESS_EXEC_BITS))) {
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "*** access ignoring unknown Darwin mask bits 0x%x",
                       mask);
    }

    reply_error(req, ret);
}
#endif

/* Linux clamps a copy to the source's end and copies pseudo-files itself on
 * EOPNOTSUPP. Before 3.18, libfuse narrows the length to size_t. */
#if defined(HAVE_FUSE_COPY_FILE_RANGE) && defined(__linux__) \
    && SIZE_MAX > UINT32_MAX
#define AFP_FUSE_COPY_FILE_RANGE 1
#endif

#ifdef AFP_FUSE_COPY_FILE_RANGE
/*!
 * @brief Copy between two handles of the mount for copy_file_range(2)
 *
 * @param[in] req         the request
 * @param[in] ino_in      unused
 * @param[in] offset_in   offset in the source
 * @param[in] fi_in       the source's file info with its handle
 * @param[in] ino_out     unused
 * @param[in] offset_out  offset in the destination
 * @param[in] fi_out      the destination's file info with its handle
 * @param[in] size        the cap on bytes to copy
 * @param[in] flags       copy_file_range(2) flags, which must be 0
 */
static void fs_copy_file_range(fuse_req_t req, fuse_ino_t ino_in _U_,
                               off_t offset_in, struct fuse_file_info *fi_in,
                               fuse_ino_t ino_out _U_, off_t offset_out,
                               struct fuse_file_info *fi_out, size_t size,
                               int flags)
{
    struct afp_fuse_mount *m = fuse_req_userdata(req);
    struct ml_tail tail;
    ssize_t copied;

    if (flags != 0) {
        fuse_reply_err(req, EINVAL);
        return;
    }

    if (!fi_in || !fi_in->fh || !fi_out || !fi_out->fh) {
        fuse_reply_err(req, EBADF);
        return;
    }

#if FUSE_VERSION < FUSE_MAKE_VERSION(3, 18)

    /* The reply's count is 32 bits wide, and an older kernel passes cp's
     * whole length: the member clamps it as libfuse 3.18 does. */
    if (size > 0xfffff000U) {
        size = 0xfffff000U;
    }

#endif
    count_rise(m);
    copied = ml_copy_range_at(m->volume,
                              (struct afp_file_info *)(uintptr_t) fi_in->fh,
                              offset_in,
                              (struct afp_file_info *)(uintptr_t) fi_out->fh,
                              offset_out, size, SIZE_MAX, &tail);

    if (copied < 0) {
        fuse_reply_err(req, (int) - copied);
    } else {
        fuse_reply_write(req, (size_t) copied);
    }

    ml_tail_run(&tail);
    count_fall(m);
}
#endif

/*!
 * @brief Tell the mount command waiting on a volume that its mount runs
 *
 * afp_connect_volume() marks the volume mounted: a mark here could hide an
 * unmount under way, and admit a second one beside it.
 *
 * @param[in,out] vol     the volume
 * @param[in]     handle  the mount's front end, for its unmount
 */
static void mount_started(struct afp_volume *vol, void *handle)
{
    pthread_mutex_lock(&vol->startup_mutex);
    vol->priv = handle;
    vol->destroyed_while_unmounting = 0;
    vol->unmount_owed = 0;
    afp_volume_start_ended(vol);
    pthread_mutex_unlock(&vol->startup_mutex);
}

/*!
 * @brief Whether the running kernel keeps a file's readers right beside a
 *        write past its page cache
 *
 * The FUSE protocol's version is the same on either side of each release.
 *
 * @returns 1 where it does, else 0
 */
static int direct_writes_hold(void)
{
#if defined(__linux__)
    /* 6.19 drops the cached range after a write(2) too, where a read
     * meanwhile would leave the old bytes. */
    struct utsname name;
    unsigned int major;
    unsigned int minor;
    return uname(&name) == 0
           && sscanf(name.release, "%u.%u", &major, &minor) == 2
           && (major > 6 || (major == 6 && minor >= 19));
#elif defined(__FreeBSD__)
    /* Before 14.5 and 15.1 a write that starts or ends inside a block can
     * crash it. */
    int release = getosreldate();
    return (release >= 1405000 && release < 1500000) || release >= 1501000;
#else
    return getenv("AFP_TEST_DIRECT") != NULL;
#endif
}

/*!
 * @brief Set up the mount at FUSE init
 *
 * @param[in] userdata  the mount
 * @param[in] conn      the connection's capabilities and limits
 */
static void fs_init(void *userdata, struct fuse_conn_info *conn)
{
    struct afp_fuse_mount *m = userdata;
    unsigned int cap = afp_request_cap(m->volume);
    m->direct_write = m->direct_write && direct_writes_hold();
#ifdef HAVE_FUSE_NO_INTERRUPT
    conn->no_interrupt = 1;
#endif

    /* A write within the quantum goes whole in one FPWrite. */
    if (conn->max_write > cap) {
        conn->max_write = cap;
    }

    /* Without it FreeBSD fails the second ".." above a vnode it made again. */
    if (conn->capable & FUSE_CAP_EXPORT_SUPPORT) {
        conn->want |= FUSE_CAP_EXPORT_SUPPORT;
    }

    /* libfuse ends the session where this differs from the mount option's. */
    if (m->max_read) {
        conn->max_read = m->max_read;
    }

#ifdef __FreeBSD__

    /* A cluster is the read-ahead and the offer, one block: the cap less the
     * offer makes it the cap's whole blocks, two at least. */
    if (__atomic_load_n(&m->volume->readahead, __ATOMIC_RELAXED) > 0) {
        unsigned int offer = conn->max_readahead;
        conn->max_readahead = cap > offer && cap - offer > offer
                              ? cap - offer : offer;
    }

#endif
#ifdef __APPLE__
#ifdef FUSE_CAP_RENAME_SWAP
    conn->want |= FUSE_CAP_RENAME_SWAP;
#endif
#ifdef FUSE_CAP_RENAME_EXCL
    conn->want |= FUSE_CAP_RENAME_EXCL;
#endif
#ifdef FUSE_CAP_ACCESS_EXTENDED
    conn->want |= FUSE_CAP_ACCESS_EXTENDED;
#endif
#ifdef FUSE_DARWIN_CAP_ACCESS_EXT
    fuse_darwin_set_feature_flag(conn, FUSE_DARWIN_CAP_ACCESS_EXT);
#endif
    /* renamex_np(2)'s RENAME_SWAP and RENAME_EXCL reach the rename member */
#ifdef FUSE_DARWIN_CAP_RENAME_EXT
    fuse_darwin_set_feature_flag(conn, FUSE_DARWIN_CAP_RENAME_EXT);
#endif
#endif
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "*** fuse init entry_timeout=%.3f negative_timeout=%.3f "
                   "attr_timeout=%.3f directwrite=%u capable=0x%x want=0x%x",
                   m->entry_timeout, m->negative_timeout, m->attr_timeout,
                   m->direct_write, conn->capable, conn->want);
    mount_started(m->volume, m);
}

/*!
 * @brief Clear the mount's handle and unmount it, unless one is under way
 *
 * It never joins the FUSE thread: on Linux it runs on that thread, and on
 * FreeBSD and macFUSE on a worker that the FUSE thread joins.
 *
 * @param[in] private_data  the volume
 */
void afp_destroy(void *private_data)
{
    struct afp_volume *volume = private_data;
    unsigned char mounted;

    if (!volume || !volume->server) {
        return;
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG, "FUSE destroy callback for %s",
                   volume->volume_name_printable);

    /* The unmount under way reads the handle and the flag in one hold, or the
     * flag after a refusal's restore; a volume restored is unmounted here. */
    do {
        pthread_mutex_lock(&volume->startup_mutex);
        volume->priv = NULL;
        afpc_point(AFPC_POINT_DESTROY_CLEARED, volume);
        mounted = __atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE);

        if (mounted == AFP_VOLUME_UNMOUNTING) {
            volume->destroyed_while_unmounting = 1;
        }

        pthread_mutex_unlock(&volume->startup_mutex);
    } while (mounted == AFP_VOLUME_MOUNTED
             && afp_unmount_volume(volume, 0) == AFP_UNMOUNT_UNDER_WAY);
}

/*!
 * @brief End the mount at FUSE destroy, once its counted requests' work ends
 *
 * On FreeBSD and macOS it runs on a worker, with no wait for the others.
 *
 * @param[in] userdata  the mount
 */
static void fs_destroy(void *userdata)
{
    struct afp_fuse_mount *m = userdata;
    count_wait(m);
    afp_destroy(m->volume);
}

/*!
 * @brief Stop a mount's session from another thread, for its unmount
 *
 * The caller wakes the FUSE thread after, as libfuse 3.17's loop does not
 * wake on the flag alone.
 *
 * @param[in] handle  the mount's front end, as mount_started() stored it
 */
void afp_fuse_stop(void *handle)
{
    struct afp_fuse_mount *m = handle;
    fuse_session_exit(m->se);
}

static const struct fuse_lowlevel_ops afp_ll_oper = {
    .init = fs_init,
    .destroy = fs_destroy,
    .lookup = fs_lookup,
    .forget = fs_forget,
    .forget_multi = fs_forget_multi,
    .getattr = fs_getattr,
#ifdef __APPLE__
    .setattr = fs_setattr,
#else
    .setattr = set_attributes,
#endif
    .readlink = fs_readlink,
    .mknod = fs_mknod,
    .mkdir = fs_mkdir,
    .unlink = fs_unlink,
    .rmdir = fs_rmdir,
    .symlink = fs_symlink,
    .rename = fs_rename,
    .open = fs_open,
    .read = fs_read,
    .write = fs_write,
    .flush = fs_flush,
    .release = fs_release,
    .fsync = fs_fsync,
    .opendir = fs_opendir,
    .readdir = fs_readdir,
    .readdirplus = fs_readdirplus,
    .releasedir = fs_releasedir,
    .fsyncdir = fs_fsyncdir,
    .statfs = fs_statfs,
    .setxattr = fs_setxattr,
    .getxattr = fs_getxattr,
    .listxattr = fs_listxattr,
    .removexattr = fs_removexattr,
#ifdef __APPLE__
    .access = fs_access,
#endif
    .create = fs_create,
#ifdef AFP_FUSE_COPY_FILE_RANGE
    .copy_file_range = fs_copy_file_range,
#endif
};

/*!
 * @brief macFUSE's iosize=: the request unit with a window, a user's larger
 *        iosize= lowered to it
 *
 * @param[in] volume  the mount's volume, its window known
 * @param[in] asked   the user's iosize=, or 0 for none
 * @returns the iosize, or 0 for none
 */
unsigned int afp_fuse_iosize(const struct afp_volume *volume,
                             unsigned int asked)
{
    const unsigned int unit = afp_request_unit(volume, 16384);

    if (asked > unit) {
        log_for_client(NULL, AFPFSD, LOG_INFO,
                       "Volume %s: iosize=%u taken as iosize=%u, the most a "
                       "request carries",
                       volume->volume_name_printable, asked, unit);
        return unit;
    }

    if (asked == 0
            && __atomic_load_n(&volume->readahead, __ATOMIC_RELAXED) > 0) {
        return unit;
    }

    return asked;
}

/*!
 * @brief Run a volume's mount on libfuse's low-level interface
 *
 * @param[in] argc    count of argv
 * @param[in] argv    FUSE's arguments, the mount point among them
 * @param[in] volume  the volume
 * @returns 0, or fuse_main()'s code of the step that failed
 */
int afp_fuse_main(int argc, char *argv[], struct afp_volume *volume)
{
    struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
    struct fuse_cmdline_opts opts;
    struct fuse_loop_config config;
    struct fuse_lowlevel_ops ops = afp_ll_oper;
    struct fuse_session *se = NULL;
    struct afp_fuse_mount *m;
    int ret = 1;
    memset(&opts, 0, sizeof(opts));
    m = afpc_line_calloc(sizeof(*m));

    if (!m) {
        return 1;
    }

    m->volume = volume;
    m->entry_timeout = 1.0;
    m->attr_timeout = 1.0;
    m->direct_write = 1;
    pthread_mutex_init(&m->count_lock, NULL);
    pthread_cond_init(&m->count_zero, NULL);
    afp_kept_init(&m->kept);
    /* FinderInfo and ResourceFork use the xattr members on macOS even
     * when the AFP volume does not support generic extended attributes. */
#ifndef __APPLE__

    if (!(volume->attributes & kSupportsExtAttrs)) {
        ops.getxattr = NULL;
        ops.setxattr = NULL;
        ops.listxattr = NULL;
        ops.removexattr = NULL;
    }

#endif

    /* libfuse answers a FLUSH with no member ENOSYS, and the kernel sends
     * none after it; a reconnect can clear the server's read-only bit. */
    if (volume->writebehind == 0
            || (volume->extra_flags & VOLUME_EXTRA_FLAGS_READONLY)) {
        ops.flush = NULL;
    }

    fuse_capture_stderr_start();

    if (fuse_opt_parse(&args, m, mount_opts, mount_option) != 0) {
        goto out;
    }

#ifdef __APPLE__
    {
        char option[48];
        unsigned int iosize = afp_fuse_iosize(volume, m->iosize);

        if (iosize != 0) {
            snprintf(option, sizeof(option), "-oiosize=%u", iosize);

            if (fuse_opt_add_arg(&args, option) != 0) {
                goto out;
            }
        }
    }
#endif
#ifdef __FreeBSD__
    {
        /* FreeBSD cuts every read at max_read, ~0 unless the mount gives it. */
        char option[48];
        m->max_read = afp_request_cap(volume);
        snprintf(option, sizeof(option), "-omax_read=%u", m->max_read);

        if (fuse_opt_add_arg(&args, option) != 0) {
            goto out;
        }
    }
#endif

    if (fuse_parse_cmdline(&args, &opts) != 0) {
        goto out;
    }

    if (!opts.mountpoint) {
        ret = 2;
        goto out;
    }

    se = fuse_session_new(&args, &ops, sizeof(ops), m);

    if (!se) {
        ret = 3;
        goto out;
    }

    m->se = se;

    if (fuse_set_signal_handlers(se) != 0) {
        ret = 6;
        goto out_session;
    }

    if (fuse_session_mount(se, opts.mountpoint) != 0) {
        ret = 4;
        goto out_signals;
    }

    if (opts.singlethread) {
        ret = fuse_session_loop(se);
    } else {
        config.clone_fd = opts.clone_fd;
        config.max_idle_threads = opts.max_idle_threads;
        ret = fuse_session_loop_mt(se, &config);
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG, "*** fuse loop returned %d", ret);
    ret = ret ? 7 : 0;
    /* Linux sends this mount no FUSE_DESTROY: libfuse calls destroy from
     * fuse_session_destroy(), after the unmount. */
    count_wait(m);
    fuse_session_unmount(se);
out_signals:
    fuse_remove_signal_handlers(se);
out_session:
    fuse_session_destroy(se);
out:
    free(opts.mountpoint);
    fuse_opt_free_args(&args);
    pthread_cond_destroy(&m->count_zero);
    pthread_mutex_destroy(&m->count_lock);
    afp_kept_destroy(&m->kept);
    free(m);
    return ret;
}
