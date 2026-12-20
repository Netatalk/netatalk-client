/*
    midlevel.c: some funtions to abstract some of the common functions

    Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
    Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief POSIX file operations on a volume, carried out with AFP requests
 *
 * The mid level of libafpclient (ml_*), its top layer.
 * Lanes: data, metadata, directory.
 * Northbound: the front ends.
 * Southbound: the low level, the protocol and session layers and the rings.
 */

#include <sys/stat.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>

#include "afp_internal.h"
#include "ahead.h"
#include "behind.h"
#include "did.h"
#include "codepage.h"
#include "compat.h"
#include "lowlevel.h"
#include "mapping.h"
#include "midlevel.h"
#include "forklist.h"
#include "resource.h"
#include "rings.h"
#include "sender.h"
#include "users.h"
#include "utils.h"
#include "xattr.h"


#define min(a,b) (((a)<(b)) ? (a) : (b))

/*!
 * @brief Convert a path to the volume's AFP encoding
 *
 * @param[in]  encoding        the volume's path encoding
 * @param[in]  path            UTF-8 path
 * @param[out] converted_path  the converted path, in a buffer sized for
 *                             its decomposition, which the caller frees
 * @returns 0, -EINVAL for a path that does not convert, -ENAMETOOLONG, or
 *          -ENOMEM
 */
static int convert_path_to_afp_alloc(char encoding, const char *path,
                                     char **converted_path)
{
    char *converted;
    size_t len;
    size_t converted_len;
    int ret;

    if (!path || !converted_path) {
        return -EINVAL;
    }

    ret = afpc_path_validate(path, AFPC_MAX_UTF8_PATH_BYTES, &len);

    if (ret) {
        return ret;
    }

    /* No decomposition grows past three times its UTF-8 length (U+0390,
     * two bytes to six): four times the source and a terminator hold it. */
    converted_len = len * 4U + 1U;
    converted = malloc(converted_len);

    if (!converted) {
        return -ENOMEM;
    }

    if (convert_path_to_afp(encoding, converted, path,
                            (int) converted_len)) {
        free(converted);
        return -EINVAL;
    }

    /* The wire carries a 16-bit path length, which a decomposition can
     * grow past. */
    if (strnlen(converted, converted_len) > AFPC_MAX_UTF8_PATH_BYTES) {
        free(converted);
        return -ENAMETOOLONG;
    }

    *converted_path = converted;
    return 0;
}

/*!
 * @brief The name a request sends for an attribute, past any user. prefix
 *
 * @param[in]  name         the attribute's name
 * @param[out] afp_name     receives the name past the prefix
 * @param[out] afp_namelen  receives its length
 * @returns 0, or -ENAMETOOLONG for a name past AFP_XATTR_NAME_MAX
 */
static int normalize_xattr_name(const char *name, const char **afp_name,
                                unsigned short *afp_namelen)
{
    size_t length = strnlen(name, AFP_XATTR_NAME_MAX + 1U);

    if (length > AFP_XATTR_NAME_MAX) {
        return -ENAMETOOLONG;
    }

    const char *stripped = afp_xattr_strip_user_prefix(name);

    if (stripped != name) {
        length -= AFP_XATTR_USER_PREFIX_LEN;
    }

    *afp_name = stripped;
    *afp_namelen = (unsigned short)length;
    return 0;
}

/*!
 * @brief An attribute's name past any user. prefix
 *
 * @param[in] name  the attribute's name
 * @returns the name past the prefix
 */
static const char *normalized_xattr_name_for_compare(const char *name)
{
    return afp_xattr_strip_user_prefix(name);
}

/*!
 * @brief Whether an attribute's name is the resource fork's
 *
 * @param[in] name  the attribute's name, with or without user.
 * @returns 1 when it is
 */
static int is_resourcefork_xattr(const char *name)
{
    return strcmp(normalized_xattr_name_for_compare(name),
                  AFP_XATTR_RESOURCEFORK) == 0;
}

/*!
 * @brief Whether an attribute's name is the FinderInfo's
 *
 * @param[in] name  the attribute's name, with or without user.
 * @returns 1 when it is
 */
static int is_finderinfo_xattr(const char *name)
{
    return strcmp(normalized_xattr_name_for_compare(name),
                  AFP_XATTR_FINDERINFO) == 0;
}

/*!
 * @brief Whether a name begins with Netatalk's metadata attribute's name
 *
 * A user. prefix is dropped first, as for the name the request would send;
 * Netatalk's server guards the same prefix.
 *
 * @param[in] name  the attribute's name
 * @returns nonzero for such a name
 */
static int is_netatalk_meta_xattr(const char *name)
{
    return IS_INTERNAL_SERVER_XATTR(normalized_xattr_name_for_compare(name));
}

/*!
 * @brief Read parameters of a file or a directory with FPGetFileDirParms
 *
 * @param[in]  vol       volume of the object
 * @param[in]  dirid     its directory
 * @param[in]  basename  its AFP name in dirid
 * @param[in]  bitmap    the parameters, bits the file and directory bitmaps
 *                       share
 * @param[out] e         receives them
 * @returns 0, or a negative errno, as ll_answer_errno() gives it
 */
static int get_parameters(struct afp_volume * vol, unsigned int dirid,
                          const char *basename, unsigned short bitmap,
                          struct afp_dirent *e)
{
    int ret = afp_getfiledirparms(vol, dirid, bitmap, bitmap, basename, e);
    return -ll_answer_errno(ret);
}

/*!
 * @brief Set parameters of a file or a directory
 *
 * Owner and group are directory parameters, which the AFP Reference leaves to
 * FPSetDirParms.
 *
 * @param[in] vol       volume of the object
 * @param[in] dirid     its directory
 * @param[in] basename  its AFP name in dirid
 * @param[in] bitmap    the parameters
 * @param[in] e         their values
 * @returns 0, or a negative errno: -EPERM for a refused change of the
 *          privileges or the ids, -EACCES for another, -ENOSYS for a
 *          parameter the server does not set, -ENOENT, -EROFS, or -EIO for
 *          another answer or a request without one
 */
static int set_parameters(struct afp_volume * vol, unsigned int dirid,
                          const char *basename, unsigned short bitmap,
                          const struct afp_dirent *e)
{
    int rc = (bitmap & (kFPOwnerIDBit | kFPGroupIDBit))
             ? afp_setdirparms(vol, dirid, basename, bitmap, e)
             : afp_setfiledirparms(vol, dirid, basename, bitmap, e);

    switch (rc) {
    case kFPNoErr:
        return 0;

    case kFPAccessDenied:
        return (bitmap & (kFPUnixPrivsBit | kFPOwnerIDBit | kFPGroupIDBit))
               ? -EPERM : -EACCES;

    case kFPBitmapErr:
        return -ENOSYS;

    case kFPObjectNotFound:
        return -ENOENT;

    case kFPVolLocked:
        return -EROFS;

    default:
        return -EIO;
    }
}

/*!
 * @brief Give a file or a directory an owner and a group, read back
 *
 * The ids are read back, as Netatalk answers a change it keeps with success;
 * a set-ID file keeps its ids, as afpd restores the bits chown(2) clears.
 *
 * @param[in]     vol       volume of the object
 * @param[in]     dirid     its directory
 * @param[in]     basename  its AFP name in dirid
 * @param[in,out] fp        its UNIX privileges and modification time, as
 *                          read or set, which a file's request carries
 *                          with the new ids
 * @param[in]     mode      its mode as read, whose set-ID bits a mode the
 *                          request carries cannot clear
 * @param[in]     uid       the server's id of the owner
 * @param[in]     gid       the server's id of the group
 * @returns 0, -EPERM for an owner or a group the server kept or would not
 *          set alone, or another negative errno
 */
static int set_owner(struct afp_volume * vol, unsigned int dirid,
                     const char *basename, struct afp_dirent *fp,
                     unsigned int mode, unsigned int uid, unsigned int gid)
{
    struct afp_dirent check;
    struct afp_dirent sent;
    unsigned int was_uid = fp->unixprivs.uid;
    unsigned int was_gid = fp->unixprivs.gid;
    unsigned short bitmap;
    int ret = 0;

    if (was_uid == uid && was_gid == gid) {
        return 0;
    }

    if (!fp->isdir && (mode & (S_ISUID | S_ISGID))) {
        return -EPERM;
    }

    if (fp->isdir && afp_server_gives_directory_ids_to_files(vol->server)) {
        return -EPERM;
    }

    while (ret == 0 && (fp->unixprivs.uid != uid
                        || fp->unixprivs.gid != gid)) {
        if (!fp->isdir) {
            fp->unixprivs.uid = uid;
            fp->unixprivs.gid = gid;
            bitmap = kFPUnixPrivsBit | (fp->valid & kFPModDateBit);
        } else {
            bitmap = (fp->unixprivs.uid != uid ? kFPOwnerIDBit : 0)
                     | (fp->unixprivs.gid != gid ? kFPGroupIDBit : 0);
            fp->unixprivs.uid = uid;
            fp->unixprivs.gid = gid;
        }

        /* Netatalk changes no id of -1: a file's id the call keeps goes as
         * -1, so a change another client made to it since the read stands. */
        sent = *fp;

        if (!fp->isdir && afp_server_keeps_unset_ids(vol->server)) {
            if (uid == was_uid) {
                sent.unixprivs.uid = UINT32_MAX;
            }

            if (gid == was_gid) {
                sent.unixprivs.gid = UINT32_MAX;
            }
        }

        ret = set_parameters(vol, dirid, basename, bitmap, &sent);

        if (ret == 0) {
            memset(&check, 0, sizeof(check));
            ret = get_parameters(vol, dirid, basename, kFPUnixPrivsBit,
                                 &check);
        }

        /* Only an id the call changes is read back. */
        if (ret == 0 && ((fp->unixprivs.uid != was_uid
                          && check.unixprivs.uid != fp->unixprivs.uid)
                         || (fp->unixprivs.gid != was_gid
                             && check.unixprivs.gid != fp->unixprivs.gid))) {
            ret = -EPERM;
        }
    }

    return ret;
}

/*!
 * @brief Make a deferred sender for a mount that reads ahead or writes behind
 *
 * Called once, before the mount runs.
 *
 * @param[in,out] volume       the mount's volume
 * @param[in]     readahead    a window's places, or 0
 * @param[in]     writebehind  a fork's writes on their way, or 0
 * @param[in]     prefetch     quanta of the longest file read whole
 * @returns 0, or the failed make's negative errno
 */
int ml_start_deferred_sender(struct afp_volume *volume, unsigned int readahead,
                             unsigned int writebehind, unsigned int prefetch)
{
    struct afp_server *server = volume->server;
    struct afp_sender *sender = NULL;
    int ret = 0;

    if ((readahead > 0 || writebehind > 0)
            && server->using_version->av_number >= 30) {
        sender = sender_make(server);

        if (!sender) {
            ret = -errno;
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Volume %s: readahead and writebehind off: "
                           "cannot start the sender thread: %s",
                           volume->volume_name_printable, strerror(-ret));
        }
    }

    if (sender) {
        afp_server_set_stop_hook(server, sender_stop, sender);
    } else {
        readahead = 0;
        writebehind = 0;
        prefetch = 0;
    }

    __atomic_store_n(&volume->readahead, readahead, __ATOMIC_RELAXED);
    __atomic_store_n(&volume->writebehind, writebehind, __ATOMIC_RELAXED);
    __atomic_store_n(&volume->prefetch, prefetch, __ATOMIC_RELAXED);
    __atomic_store_n(&volume->sender_failed, ret != 0, __ATOMIC_RELAXED);
    rings_set_counts(server, readahead, writebehind);
    return ret;
}

/*!
 * @brief Resolve a path to its parent's directory ID and its last component
 *
 * The last component comes in the cache's spelling and in the wire form.
 *
 * @param[in]  volume  volume of the path
 * @param[in]  path    UTF-8 path
 * @param[out] t       receives the parent's ID and the component
 * @returns 0, ll_wait_out_reconnect()'s -EIO, or dir_cache_resolve()'s or
 *          ll_wire_name()'s negative errno
 */
int ml_resolve(struct afp_volume *volume, const char *path,
               struct ml_target *t)
{
    int ret = ll_wait_out_reconnect(volume);

    if (ret == 0) {
        ret = dir_cache_resolve(volume, path, &t->did, t->name);
    }

    return ret ? ret : ll_wire_name(volume, t->name, t->afp_name);
}

/*!
 * @brief Give the address of a name in a folder
 *
 * @param[in]  volume  the volume
 * @param[in]  did     the folder's ID
 * @param[in]  name    the name, in the UNIX form
 * @param[out] t       receives the folder's ID and the name in both forms,
 *                     in the spelling the cache keeps
 * @returns 0, or a negative errno: -ENAMETOOLONG or -EINVAL for a name the
 *          volume cannot hold
 */
int ml_name_target(const struct afp_volume *volume, uint32_t did,
                   const char *name, struct ml_target *t)
{
    t->did = did;

    if (snprintf(t->name, sizeof(t->name), "%s", name)
            >= (int) sizeof(t->name)) {
        return -ENAMETOOLONG;
    }

    return utf8_is_ascii(name, strlen(name))
           ? ll_wire_name(volume, t->name, t->afp_name)
           : ll_listed_name(volume, t->name, t->afp_name);
}

/*!
 * @brief Read a resolved object's record from the cache
 *
 * @param[in]     volume  volume of the object
 * @param[in]     t       the resolved path
 * @param[in]     how     ML_ENTRY_CACHED or ML_ENTRY_FORK
 * @param[out]    e       receives the record
 * @param[in,out] tally   counts the lookup; where NULL, the cache's counters do
 * @returns 0, -ENOENT for a name known to hold nothing, or 1 where the
 *          server must answer
 */
static int cached_entry(struct afp_volume *volume, const struct ml_target *t,
                        int how, struct afp_dirent *e,
                        struct dir_cache_counts *tally)
{
    switch (dir_cache_lookup_tallied(volume, t->did, t->name, e, tally)
            & (DIR_CACHE_STAT | DIR_CACHE_NEGATIVE)) {
    case DIR_CACHE_STAT:
        /* The server measures a held fork; a stale length cuts a read. */
        return how != ML_ENTRY_FORK || e->resourcesize == 0 ? 0 : 1;

    case DIR_CACHE_NEGATIVE:
        return -ENOENT;

    default:
        return 1;
    }
}

/*!
 * @brief Read a resolved object's record
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the resolved path
 * @param[in]  how     ML_ENTRY_CACHED, ML_ENTRY_FRESH or ML_ENTRY_FORK
 * @param[out] e       receives the record
 * @returns 0, -ENOENT for a name known to hold nothing,
 *          ll_wait_out_reconnect()'s -EIO, or dir_cache_fetch()'s error
 */
static int read_entry(struct afp_volume *volume, const struct ml_target *t,
                      int how, struct afp_dirent *e)
{
    int ret = how == ML_ENTRY_FRESH ? 1
              : cached_entry(volume, t, how, e, NULL);

    if (ret != 1) {
        return ret;
    }

    ret = ll_wait_out_reconnect(volume);
    return ret ? ret : dir_cache_fetch(volume, t->did, t->name, e); //NOSONAR c:S836: a caller's t is set: choose_node() answers above 0 only after node_address() fills it, and ll_wait_out_reconnect() gives 0 or -EIO
}

/*!
 * @brief Read an object's record
 *
 * @param[in]  volume  volume of the object
 * @param[in]  path    UTF-8 path of the object
 * @param[in]  how     ML_ENTRY_CACHED for the cache's record while its
 *                     parameters hold, ML_ENTRY_FRESH for the server's,
 *                     ML_ENTRY_FORK for the cache's unless it holds a
 *                     resource fork
 * @param[out] t       receives the resolved path
 * @param[out] e       receives the record
 * @returns 0, or a negative errno
 */
static int ml_entry(struct afp_volume *volume, const char *path, int how,
                    struct ml_target *t, struct afp_dirent *e)
{
    int ret;
    memset(e, 0, sizeof(*e));
    ret = ml_resolve(volume, path, t);

    if (ret) {
        return ret;
    }

    return read_entry(volume, t, how, e);
}

/*!
 * @brief Read the record of an object at its directory and name
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the object's directory and name
 * @param[in]  how     as ml_entry() takes it
 * @param[out] e       receives the record
 * @returns 0, or a negative errno
 */
int ml_entry_at(struct afp_volume *volume, const struct ml_target *t, int how,
                struct afp_dirent *e)
{
    memset(e, 0, sizeof(*e));
    return read_entry(volume, t, how, e);
}

/*!
 * @brief Resolve a path from the cache alone, counting into a tally
 *
 * @param[in]     volume  volume of the path
 * @param[in]     path    UTF-8 path
 * @param[out]    t       receives the parent's ID and the component
 * @param[in,out] tally   counts the lookups
 * @returns 0, a negative errno, or 1 where a component's record does not
 *          hold
 */
static int resolve_from_cache(struct afp_volume *volume, const char *path,
                              struct ml_target *t,
                              struct dir_cache_counts *tally)
{
    int ret = dir_cache_resolve_cached(volume, path, &t->did, t->name, tally);
    return ret ? ret : ll_wire_name(volume, t->name, t->afp_name);
}

/*!
 * @brief Resolve a path from the cache, else as ml_resolve() does
 *
 * A walk the cache answers waits out no reconnect.
 *
 * @param[in]  volume  volume of the path
 * @param[in]  path    UTF-8 path
 * @param[out] t       receives the parent's ID and the component
 * @returns ml_resolve()'s answer
 */
int ml_resolve_cached(struct afp_volume *volume, const char *path,
                      struct ml_target *t)
{
    struct dir_cache_counts tally = { 0 };
    int ret = resolve_from_cache(volume, path, t, &tally);

    if (ret == 1) {
        return ml_resolve(volume, path, t);
    }

    dir_cache_add_tally(volume, &tally);
    return ret;
}

/*!
 * @brief Read an object's record from the cache alone, counting into a tally
 *
 * @param[in]     volume  volume of the object
 * @param[in]     path    UTF-8 path of the object
 * @param[in]     how     as ml_entry() takes it
 * @param[out]    t       receives the resolved path
 * @param[out]    e       receives the record
 * @param[in,out] tally   counts the lookups
 * @returns ml_entry()'s answer where every component's record and the
 *          object's hold, else 1 for ml_entry() to answer
 */
static int entry_from_cache(struct afp_volume *volume, const char *path,
                            int how, struct ml_target *t, struct afp_dirent *e,
                            struct dir_cache_counts *tally)
{
    int ret;
    memset(e, 0, sizeof(*e));

    if (how == ML_ENTRY_FRESH) {
        return 1;
    }

    ret = resolve_from_cache(volume, path, t, tally);
    return ret ? ret : cached_entry(volume, t, how, e, tally);
}

/*!
 * @brief Read an object's record from the cache, else as ml_entry() does
 *
 * A record the cache holds waits out no reconnect.
 *
 * @param[in]  volume  volume of the object
 * @param[in]  path    UTF-8 path of the object
 * @param[in]  how     as ml_entry() takes it
 * @param[out] t       receives the resolved path
 * @param[out] e       receives the record
 * @returns ml_entry()'s answer
 */
static int ml_entry_from_cache(struct afp_volume *volume, const char *path,
                               int how, struct ml_target *t,
                               struct afp_dirent *e)
{
    struct dir_cache_counts tally = { 0 };
    int ret = entry_from_cache(volume, path, how, t, e, &tally);

    if (ret == 1) {
        return ml_entry(volume, path, how, t, e);
    }

    dir_cache_add_tally(volume, &tally);
    return ret;
}

/*!
 * @brief Give the entries the cache counts for a resolved directory
 *
 * The count holds as long as the directory's other parameters: a change the
 * client makes in the directory ends them.
 *
 * @param[in] volume  volume of the directory
 * @param[in] t       the resolved path
 * @returns the count, AFP's 65 535 at most, or -1 while the cache holds no
 *          parameters of the directory
 */
static int held_count(struct afp_volume *volume, const struct ml_target *t)
{
    struct afp_dirent e;

    if ((dir_cache_lookup(volume, t->did, t->name, &e) & DIR_CACHE_STAT)
            && e.isdir && (e.valid & kFPOffspringCountBit)) {
        return e.offspring;
    }

    return -1;
}

/*!
 * @brief List a resolved directory
 *
 * The folder's entry takes the ID its entries carry.
 *
 * @param[in]     volume  volume of the directory
 * @param[in]     t       the directory's parent and name, or its own ID and
 *                        an empty name
 * @param[in,out] l       the listing the entries join, zeroed by the
 *                        caller; empty when the listing fails
 * @returns 0, or a negative errno
 */
int ml_list_directory_at(struct afp_volume *volume, const struct ml_target *t,
                         struct afp_listing *l)
{
    struct afp_behind_copy copy;
    struct afp_dirent e;
    uint64_t sent;
    int ret;
    copy.count = 0;

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    /* Before the first page's request: a write(2) that returned before the
     * kernel's listing is held, on its way, or answered by then. */
    if (rings_behind_taken(volume->server) > 0) {
        behind_copy(volume->server, &copy);
    }

    sent = dir_cache_changes(volume);
    l->sent = sent;
    ret = ll_readdir(volume, t->did, t->afp_name, held_count(volume, t), l);

    /* No folder holds the name, or a file does: the name goes. */
    if (ret == -ENOENT || ret == -ENOTDIR) {
        dir_cache_remove(volume, t->did, t->name);
        return ret;
    }

    /* The entries carry the folder's ID; an empty listing carries none, and
     * the cache's may be another folder's. */
    if (ret == 0 && l->count == 0) {
        /* The root has only objects to forget; a folder the cache lacks is
         * read for its ID. */
        if (t->name[0] == '\0') {
            dir_cache_listed(volume, t->did, 0);
        } else if (!dir_cache_listed_empty(volume, t->did, t->name)
                   && dir_cache_fetch(volume, t->did, t->name, &e) == 0
                   && e.isdir) {
            dir_cache_listed(volume, e.cnid, 0);
        }
    } else if (ret == 0 && t->name[0]
               && (l->entries[0].valid & kFPParentDirIDBit)) {
        dir_cache_insert_dir(volume, t->did, t->name, l->entries[0].parent_did,
                             sent);
    }

    if (ret == 0) {
        behind_raise_listing(&copy, l);
    }

    return ret;
}

/*!
 * @brief List the directory at a UNIX path
 *
 * A listing refused under cached IDs is retried once if a fresh walk finds
 * another parent ID.
 *
 * @param[in]     volume  volume of the directory
 * @param[in]     path    UTF-8 path of the directory
 * @param[in,out] l       the listing the entries join, zeroed by the
 *                        caller; empty when the listing fails
 * @returns 0, or a negative errno
 */
int ml_list_directory(struct afp_volume *volume, const char *path,
                      struct afp_listing *l)
{
    struct ml_target t;
    unsigned int refused_did;
    int ret = ml_resolve(volume, path, &t);

    if (ret) {
        return ret;
    }

    ret = ml_list_directory_at(volume, &t, l);

    if (ret != -ENOENT) {
        return ret;
    }

    refused_did = t.did;
    ret = ll_wait_out_reconnect(volume);

    if (ret == 0) {
        ret = dir_cache_resolve_fresh(volume, path, &t.did, t.name);
    }

    if (ret) {
        return ret;
    }

    return t.did == refused_did ? -ENOENT
           : ml_list_directory_at(volume, &t, l);
}

static int ml_open_at(struct afp_volume *volume, const struct ml_target *t,
                      int flags, struct afp_file_info **newfp);
static void ml_set_created_mode_at(struct afp_volume *volume,
                                   const struct ml_target *t, mode_t mode,
                                   int read_back);

/*!
 * @brief Open a file's data fork for reading and truncate the file
 *
 * A reading fork takes no length: a writing fork beside it truncates.
 *
 * @param[in]     volume  volume of the file
 * @param[in]     t       the file's directory and name
 * @param[in]     flags   open(2) flags, O_TRUNC among them
 * @param[in,out] fp      the resolved record, which the open fills
 * @returns 0, or a negative errno: the opens' or the truncation's, -EACCES
 *          where no node ID confirms the file, -ESTALE where another took it
 */
static int open_reading_truncated(struct afp_volume *volume,
                                  const struct ml_target *t, int flags,
                                  struct afp_file_info *fp)
{
    struct afp_file_info *writer;
    unsigned int cnid;
    int close_ret;
    int ret;
    ret = ll_open(volume, NULL, flags & ~O_TRUNC, fp);

    if (ret != 0 || fp->created) {
        return ret;
    }

    cnid = __atomic_load_n(&fp->cnid, __ATOMIC_RELAXED);
    ret = cnid && afp_server_copies_files(volume->server)
          ? ml_open_at(volume, t, O_WRONLY, &writer) : -EACCES;

    if (ret == 0) {
        /* Another client's replace between the opens gives the writer
         * another node ID. */
        ret = __atomic_load_n(&writer->cnid, __ATOMIC_RELAXED) == cnid
              ? ml_ftruncate(volume, writer, 0) : -ESTALE;
        close_ret = ml_close(volume, writer);
        fork_record_put(writer);

        if (ret == 0) {
            ret = close_ret;
        }
    }

    if (ret < 0) {
        ml_close(volume, fp);
    }

    return ret;
}

/*!
 * @brief Open a resolved file's data fork into a record
 *
 * @param[in]     volume  volume of the file
 * @param[in]     t       the file's directory and name
 * @param[in]     flags   open(2) flags
 * @param[in]     mode    the mode a file the open creates takes, or NULL for
 *                        the server's
 * @param[in]     node    the node ID the file must hold, or 0
 * @param[in,out] fp      the new record, which the open fills
 * @returns 0, or a negative errno: ll_open()'s or open_reading_truncated()'s
 */
static int open_fork_at(struct afp_volume *volume, const struct ml_target *t,
                        int flags, const mode_t *mode, uint32_t node,
                        struct afp_file_info *fp)
{
    int ret;
    fork_now_named(fp, t);
    fp->cnid = node;
    fp->reads_ahead = volume->readahead > 0
                      && (flags & O_ACCMODE) != O_WRONLY
                      && !(flags & O_DIRECT);
    fp->writes_behind = (unsigned char) behind_may(volume, fp, flags);
    ret = (flags & O_TRUNC) && (flags & O_ACCMODE) == O_RDONLY
          ? open_reading_truncated(volume, t, flags, fp)
          : ll_open(volume, NULL, flags, fp);

    /* An open fork writes whatever mode the file then takes. */
    if (mode && fp->created) {
        ml_set_created_mode_at(volume, t, *mode, 1);
    }

    return ret;
}

/*!
 * @brief Open a file's data fork or an AppleDouble pseudo-file in a new record
 *
 * @param[in]  volume  volume of the file
 * @param[in]  path    UTF-8 path of the file
 * @param[in]  flags   open(2) flags
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, or a negative errno: the lookup's or open_fork_at()'s
 */
static int open_record(struct afp_volume *volume, const char *path,
                       int flags, struct afp_file_info **newfp)
{
    struct afp_file_info * fp;
    struct ml_target t;
    int ret;

    if ((fp = fork_record_new()) == NULL) {
        return -ENOMEM;
    }

    ret = appledouble_open(volume, path, flags, fp);

    if (ret == 0) {
        ret = ml_resolve(volume, path, &t);
        ret = ret ? ret : open_fork_at(volume, &t, flags, NULL, 0, fp);
    }

    if (ret < 0) {
        fork_record_put(fp);
        return ret;
    }

    *newfp = fp;
    return 0;
}

/*!
 * @brief Open a resolved file's data fork in a new record
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[in]  flags   open(2) flags
 * @param[in]  mode    as open_fork_at() takes it
 * @param[in]  node    as open_fork_at() takes it
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, -ENOMEM, or open_fork_at()'s negative errno
 */
static int open_record_at(struct afp_volume *volume, const struct ml_target *t,
                          int flags, const mode_t *mode, uint32_t node,
                          struct afp_file_info **newfp)
{
    struct afp_file_info * fp;
    int ret;

    if ((fp = fork_record_new()) == NULL) {
        return -ENOMEM;
    }

    /* FUSE's create and mknod, the opens with a mode, follow the kernel's
     * lookup. */
    fp->looked_up = mode != NULL;
    ret = open_fork_at(volume, t, flags, mode, node, fp);

    if (ret < 0) {
        fork_record_put(fp);
        return ret;
    }

    *newfp = fp;
    return 0;
}

/*!
 * @brief Whether an open asks to change a read-only volume
 *
 * @param[in] volume  the volume
 * @param[in] flags   open(2) flags
 * @returns 1 for a write open of a read-only volume, 0 otherwise
 */
static int writes_readonly(const struct afp_volume *volume, int flags)
{
    return volume_is_readonly(volume)
           && (flags & (O_WRONLY | O_RDWR | O_TRUNC | O_APPEND | O_CREAT));
}

/*!
 * @brief Open a file's data fork, or an AppleDouble pseudo-file, at path
 *
 * @param[in]  volume  volume of the file
 * @param[in]  path    UTF-8 path of the file
 * @param[in]  flags   open(2) flags
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, or a negative errno: -EROFS for a write open of a read-only
 *          volume, or open_record()'s
 */
int ml_open(struct afp_volume * volume, const char *path, int flags,
            struct afp_file_info **newfp)
{
    return writes_readonly(volume, flags) ? -EROFS
           : open_record(volume, path, flags, newfp);
}

/*!
 * @brief Open a resolved file's data fork
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[in]  flags   open(2) flags
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, or a negative errno: -EROFS for a write open of a read-only
 *          volume, or open_record_at()'s
 */
static int ml_open_at(struct afp_volume *volume, const struct ml_target *t,
                      int flags, struct afp_file_info **newfp)
{
    return writes_readonly(volume, flags) ? -EROFS
           : open_record_at(volume, t, flags, NULL, 0, newfp);
}

/*!
 * @brief Create and open a file for open(2) with O_CREAT
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[in]  flags   open(2) flags
 * @param[in]  mode    the mode a file the create makes takes
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, or a negative errno: -EROFS on a read-only volume, -EIO for
 *          another thread's reconnect that failed, or open_record_at()'s
 */
int ml_create_open_at(struct afp_volume *volume, const struct ml_target *t,
                      int flags, mode_t mode, struct afp_file_info **newfp)
{
    return volume_is_readonly(volume) ? -EROFS
           : ll_wait_out_reconnect(volume) != 0 ? -EIO
           : open_record_at(volume, t, flags | O_CREAT, &mode, 0, newfp);
}

/*!
 * @brief Land or let go a fork's writes, then detach its window, before a free
 *
 * @param[in,out] fp      the record
 * @param[in]     drains  1 for a release, which sends what its gate allows
 * @param[out]    gated   receives behind_release()'s gate, or 0
 * @returns 0, the fork's failure as a negative errno, or -EIO for bytes let go
 */
int ml_free_steps(struct afp_file_info *fp, int drains, int *gated)
{
    int ret = 0;
    *gated = 0;

    if (fp->writes_behind) {
        ret = behind_release(fp, drains, gated);
    }

    if (fp->reads_ahead) {
        ahead_detach(fp);
    }

    return ret;
}



static int ml_creat_at(struct afp_volume *volume, const struct ml_target *t,
                       unsigned char *created);

/*!
 * @brief Create a file at path with FPCreateFile, unless one exists
 *
 * A soft create leaves a file it finds; a pseudo-file needs no request.
 *
 * @param[in]  volume   volume of the path
 * @param[in]  path     UTF-8 path of the new file
 * @param[in]  mode     unused; the caller gives it with ml_set_created_mode()
 * @param[out] created  set to 1 when this call made the file, or NULL
 * @returns 0, -EEXIST for a file or a directory at the path, or another
 *          negative errno
 */
int ml_creat(struct afp_volume * volume, const char *path, mode_t mode,
             unsigned char *created)
{
    struct ml_target t;
    int ret;

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    ret = appledouble_creat(volume, path, mode);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_creat_at(volume, &t, created);
}

/*!
 * @brief Create a file with FPCreateFile, unless one exists
 *
 * @param[in]  volume   volume of the file
 * @param[in]  t        the new file's directory and name
 * @param[out] created  set to 1 when this call made the file, or NULL
 * @returns 0, -EROFS on a read-only volume, -EEXIST for a file or a
 *          directory at the name, or another negative errno
 */
static int ml_creat_at(struct afp_volume *volume, const struct ml_target *t,
                       unsigned char *created)
{
    int ret;

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    ret = ll_createfile(volume, t->did, t->name, t->afp_name);

    if (ret == 0 && created) {
        *created = 1;
    }

    return ret;
}

/*!
 * @brief Whether an object created on the volume takes the mode asked for
 *
 * @param[in] volume  volume of the object
 * @returns 1 on a volume with UNIX privileges, 0 elsewhere
 */
static int takes_created_mode(const struct afp_volume * volume)
{
    return (volume->extra_flags & VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX) != 0;
}

/*!
 * @brief Give a file or a directory this client created the mode asked for
 *
 * @param[in] volume     volume of the object
 * @param[in] t          its resolved path
 * @param[in] mode       the mode asked for
 * @param[in] read_back  1 to read the object behind the set where the server
 *                       runs requests in order, else 0
 */
static void set_created_mode(struct afp_volume * volume,
                             const struct ml_target *t, mode_t mode,
                             int read_back)
{
    struct afp_dirent fp;
    struct afp_dirent record;
    unsigned int filebitmap, dirbitmap;
    uint64_t sent = 0;
    int results[2];
    int stored = 0;
    int ret;

    if (!takes_created_mode(volume)) {
        return;
    }

    memset(&fp, 0, sizeof(fp));
    fp.unixprivs.uid = UINT32_MAX;
    fp.unixprivs.gid = UINT32_MAX;
    ret = afp_server_keeps_unset_ids(volume->server) ? 0
          : get_parameters(volume, t->did, t->afp_name, kFPUnixPrivsBit, &fp);

    if (ret == 0) {
        fp.unixprivs.permissions = mode & ~S_IFMT;

        if (read_back && afp_server_runs_requests_in_order(volume->server)) {
            ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
            sent = dir_cache_changes(volume);
            afp_setfiledirparms_read(volume, t->did, t->afp_name,
                                     kFPUnixPrivsBit, &fp, filebitmap,
                                     dirbitmap, &record, results);
            ret = results[0];
            stored = results[1] == kFPNoErr
                     && (record.valid & kFPNodeIDBit);
        } else {
            ret = set_parameters(volume, t->did, t->afp_name,
                                 kFPUnixPrivsBit, &fp);
        }
    }

    if (ret != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "%s keeps the server's mode", t->name);
    }

    if (stored) {
        dir_cache_upsert(volume, t->did, t->name, &record, sent);
    } else {
        dir_cache_invalidate(volume, t->did, t->name, 0);
    }
}

/*!
 * @brief Give a file this client created the mode asked for
 *
 * @param[in] volume     volume of the file
 * @param[in] path       UTF-8 path of the file
 * @param[in] mode       the mode asked for, as set_created_mode() gives it
 * @param[in] read_back  as set_created_mode() takes it
 */
void ml_set_created_mode(struct afp_volume * volume, const char *path,
                         mode_t mode, int read_back)
{
    struct ml_target t;

    if (takes_created_mode(volume) && ml_resolve(volume, path, &t) == 0) {
        ml_set_created_mode_at(volume, &t, mode, read_back);
    }
}

/*!
 * @brief Give a resolved file this client created the mode asked for
 *
 * @param[in] volume     volume of the file
 * @param[in] t          the file's directory and name
 * @param[in] mode       the mode asked for, as set_created_mode() gives it
 * @param[in] read_back  as set_created_mode() takes it
 */
static void ml_set_created_mode_at(struct afp_volume *volume,
                                   const struct ml_target *t, mode_t mode,
                                   int read_back)
{
    if (takes_created_mode(volume)) {
        set_created_mode(volume, t, mode, read_back);
        /* afpd dates the folder of a file whose privileges a set changes. */
        dir_cache_forget_dir(volume, t->did);
    }
}



/*!
 * @brief List the directory at path
 *
 * @param[in]     volume  volume of the directory
 * @param[in]     path    UTF-8 path of the directory
 * @param[in,out] l       the listing the entries join, empty before, and
 *                        after a listing that fails; the caller frees it
 * @returns 0, or a negative errno
 */
int ml_readdir(struct afp_volume * volume,
               const char *path,
               struct afp_listing *l)
{
    int ret = appledouble_readdir(volume, path, l);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    return ml_list_directory(volume, path, l);
}

/*!
 * @brief Read from an open fork and give its bytes to the caller's answer
 *        where they lie
 *
 * A read through the window gets pieces of its quanta, pinned until the
 * answer returns; the rest repeat into buf to the size, the end or no progress.
 *
 * @param[in]     volume  volume of the fork
 * @param[out]    buf     the caller's buffer, of the request's size, for the
 *                        bytes that are not the window's
 * @param[in]     size    the request's bytes
 * @param[in]     offset  byte offset to read from
 * @param[in,out] fp      an open fork or pseudo-file from fork_record_new(),
 *                        on which the caller holds a reference at the call
 * @param[in]     answer  the caller's answer, called exactly once, which may
 *                        close and release the fork
 * @param[in]     arg     its argument
 * @returns the answer's result
 */
int ml_read_answer(struct afp_volume *volume, char *buf, size_t size,
                   off_t offset, struct afp_file_info *fp,
                   ml_read_answer_fn answer, void *arg)
{
    struct ahead_take take;
    struct iovec piece = { .iov_base = buf, .iov_len = 0 };
    size_t got = 0;
    int eof = 0;
    int error = 0;
    int ret;
    fork_record_get(fp);

    if (fp->resource) {
        size_t n;

        do {
            n = 0;
            ret = appledouble_read(volume, fp, buf + got, size - got,
                                   offset + (off_t) got, &n, &eof);
            got += n;
        } while (ret == 1 && n > 0 && !eof && got < size);

        /* A fork the view does not show reads as asked. */
        if (ret != 0) {
            error = ret < 0 ? ret : 0;
            goto answered;
        }
    } else if (behind_drain_read(volume, fp) != 0) {
        error = -EIO;
        goto answered;
    } else if (fp->reads_ahead) {
        ret = ahead_take(volume, size, offset, fp, &take);

        if (ret == 0) {
            ret = answer(arg, take.pieces, take.npieces, take.eof, 0);
            ahead_release(&take);
            fork_record_put(fp);
            return ret;
        }

        if (ret != AHEAD_AS_ASKED) {
            error = ret;
            goto answered;
        }
    }

    while (got < size && !eof) {
        int n = ll_read(volume, buf + got, size - got, offset + (off_t) got,
                        fp, &eof);

        if (n <= 0) {
            error = n;
            break;
        }

        got += (size_t) n;
    }

    if (error < 0 && fp->reads_ahead) {
        ahead_failed(fp);
    }

answered:

    if (error == 0 && !eof && got < size) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Volume %s: a read of %s made no progress at offset "
                       "%llu", volume->volume_name_printable, fp->basename,
                       (unsigned long long)(offset + (off_t) got));
    }

    piece.iov_len = got;
    ret = answer(arg, got > 0 ? &piece : NULL, got > 0 ? 1 : 0, eof, error);
    fork_record_put(fp);
    return ret;
}

/*!
 * @brief Copy a read's pieces into a buffer in order, where they are not
 *        there already
 *
 * @param[out] buf     the buffer, of the pieces' bytes at least
 * @param[in]  pieces  the read's bytes
 * @param[in]  count   how many pieces
 * @returns the bytes the pieces hold
 */
size_t ml_pieces_copy(char *buf, const struct iovec *pieces,
                      unsigned int count)
{
    size_t at = 0;

    for (unsigned int i = 0; i < count; i++) {
        if (pieces[i].iov_base != buf + at) {
            memcpy(buf + at, pieces[i].iov_base, pieces[i].iov_len);
        }

        at += pieces[i].iov_len;
    }

    return at;
}

/*! @brief ml_read()'s answer: the caller's buffer and its end mark */
struct copy_answer {
    char *buf;
    int *eof;
};

/*!
 * @brief Copy a read's pieces into the caller's buffer
 *
 * @param[in,out] arg     the struct copy_answer
 * @param[in]     pieces  the read's bytes
 * @param[in]     count   how many pieces
 * @param[in]     eof     the read's end mark
 * @param[in]     error   0, or the read's negative errno
 * @returns the bytes read, or the errno where there are none
 */
static int copy_pieces(void *arg, const struct iovec *pieces,
                       unsigned int count, int eof, int error)
{
    const struct copy_answer *c = arg;
    size_t at = ml_pieces_copy(c->buf, pieces, count);
    *c->eof = eof;
    return at > 0 ? (int) at : error;
}

/*!
 * @brief Read from an open fork into the caller's buffer
 *
 * @param[in]     volume  volume of the fork
 * @param[out]    buf     receives the bytes
 * @param[in]     size    capacity of buf, of which the read uses up to
 *                        INT_MAX
 * @param[in]     offset  byte offset to read from
 * @param[in,out] fp      an open fork or pseudo-file from fork_record_new(),
 *                        on which the caller holds a reference at the call
 * @param[out]    eof     set to 1 when the read reaches the end of the fork
 * @returns bytes read, those before a failure among them, or a negative
 *          errno where none were
 */
int ml_read(struct afp_volume * volume,
            char *buf, size_t size, off_t offset,
            struct afp_file_info *fp, int *eof)
{
    struct copy_answer c = { .buf = buf, .eof = eof };
    return ml_read_answer(volume, buf, min(size, (size_t) INT_MAX), offset, fp,
                          copy_pieces, &c);
}


/*!
 * @brief Whether a change can carry the modification time its read returned
 *
 * afpd stamps its clock on a change without a time, but would set a symlink's
 * time on its target and store one before 1970 as one after 2068.
 *
 * @param[in] e  the object's parameters as read
 * @returns 1 when a change can carry e's modification time, or 0
 */
int ml_carries_time(const struct afp_dirent *e)
{
    return (e->valid & kFPModDateBit) && e->mod_ns >= 0
           && !S_ISLNK(e->unixprivs.permissions)
           && memcmp(e->finderinfo, ML_SYMLINK_FINDERINFO, 8) != 0;
}

/* setattr_privs()'s answer where the set only asks whether the object is
 * there */
#define ML_SETATTR_EXISTS ((unsigned int) -1)

/*!
 * @brief Find which of a set's privileges go to the server
 *
 * AFP 2, and Netatalk with "unix priv = no", carry no UNIX privileges.
 *
 * @param[in]  vol     volume of the object
 * @param[in]  which   ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
 * @param[in]  uid     the owner, for ML_SET_UID
 * @param[in]  gid     the group, for ML_SET_GID
 * @param[out] result  receives the answer for the privileges that go
 *                     nowhere: 0, -ENOSYS or -EPERM
 * @returns the privileges to send, or ML_SETATTR_EXISTS where a volume that
 *          ignores them answers whether the object is there
 */
static unsigned int setattr_privs(struct afp_volume *vol, unsigned int which,
                                  uid_t uid, gid_t gid, int *result)
{
    unsigned int privs = which & (ML_SET_MODE | ML_SET_UID | ML_SET_GID);
    *result = 0;

    if (privs && !(vol->extra_flags & VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX)) {
        if (!(vol->extra_flags & VOLUME_EXTRA_FLAGS_IGNORE_UNIXPRIVS)) {
            *result = -ENOSYS;
        } else if (!(which & ML_SET_MTIME)) {
            return ML_SETATTR_EXISTS;
        }

        privs = 0;
    }

    if ((privs & (ML_SET_UID | ML_SET_GID))
            && vol->mapping != AFP_MAPPING_COMMON) {
        unsigned int shown_uid = 0;
        unsigned int shown_gid = 0;

        if (translate_uidgid_to_client(vol, &shown_uid, &shown_gid)
                || ((privs & ML_SET_UID) && uid != shown_uid)
                || ((privs & ML_SET_GID) && gid != shown_gid)) {
            *result = -EPERM;
        }

        privs &= ~(ML_SET_UID | ML_SET_GID);
    }

    return privs;
}

/*!
 * @brief Send a set's privileges and time for a resolved object
 *
 * A mode, owner or group equal to the object's sends no change, and one the
 * server keeps while answering success fails with EPERM.
 *
 * @param[in] vol     volume of the object
 * @param[in] t       the object's directory and name
 * @param[in] which   ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
 * @param[in] privs   the privileges setattr_privs() sends
 * @param[in] mode    the mode, for ML_SET_MODE
 * @param[in] uid     the owner, for ML_SET_UID
 * @param[in] gid     the group, for ML_SET_GID
 * @param[in] mtime   the modification time, for ML_SET_MTIME
 * @param[in] result  setattr_privs()'s answer for the rest
 * @returns 0, or a negative errno, as ml_setattr()
 */
static int setattr_send(struct afp_volume *vol, const struct ml_target *t,
                        unsigned int which, unsigned int privs, mode_t mode,
                        uid_t uid, gid_t gid, time_t mtime, int result)
{
    struct afp_dirent fp;
    struct afp_dirent now;
    unsigned short bitmap = 0;
    unsigned int was = 0;
    int ret;

    /* A write landing after the set would move the time it carries. */
    if (behind_drain_name(vol, t) != 0) {
        return -EIO;
    }

    memset(&fp, 0, sizeof(fp));

    if (privs) {
        ret = get_parameters(vol, t->did, t->afp_name,
                             kFPUnixPrivsBit | kFPModDateBit, &fp);

        /* A time asked goes alone. */
        if (ret) {
            result = ret;
            privs = 0;
        }

        if (ret == -ENOENT) {
            dir_cache_remove(vol, t->did, t->name);
        }

        was = fp.unixprivs.permissions;

        if (!ml_carries_time(&fp)) {
            fp.valid &= ~(uint32_t) kFPModDateBit;
        }
    }

    if ((privs & ML_SET_MODE) && (was & ~S_IFMT) != (mode & ~S_IFMT)) {
        fp.unixprivs.permissions = (was & S_IFMT) | (mode & ~S_IFMT);
        bitmap = kFPUnixPrivsBit;
    }

    if (which & ML_SET_MTIME) {
        fp.mod_ns = afp_ns_from_sec(mtime);
        fp.valid |= kFPModDateBit;
    }

    /* afpd stamps its clock on a change of the privileges that has no time. */
    if ((bitmap || (which & ML_SET_MTIME)) && (fp.valid & kFPModDateBit)) {
        bitmap |= kFPModDateBit;
    }

    if (bitmap) {
        unsigned int uid_read = fp.unixprivs.uid;
        unsigned int gid_read = fp.unixprivs.gid;

        /* Netatalk changes no id of -1; the ids read would undo a change made
         * since, and a directory's would go to every file in it on Netatalk 2. */
        if ((bitmap & kFPUnixPrivsBit)
                && afp_server_keeps_unset_ids(vol->server)) {
            fp.unixprivs.uid = UINT32_MAX;
            fp.unixprivs.gid = UINT32_MAX;
        }

        ret = set_parameters(vol, t->did, t->afp_name, bitmap, &fp);
        fp.unixprivs.uid = uid_read;
        fp.unixprivs.gid = gid_read;

        /* A server can refuse the time with the mode, or the mode alone. */
        if ((ret == -EPERM || ret == -ENOSYS) && (bitmap & kFPUnixPrivsBit)
                && (which & ML_SET_MTIME)) {
            int time_ret = set_parameters(vol, t->did, t->afp_name,
                                          kFPModDateBit, &fp);
            ret = time_ret ? time_ret : ret;
        }

        dir_cache_invalidate(vol, t->did, t->name, 0);

        /* afpd dates the folder of a file whose privileges a set changes. */
        if ((bitmap & kFPUnixPrivsBit) && !fp.isdir) {
            dir_cache_forget_dir(vol, t->did);
        }

        if (ret) {
            return ret;
        }
    }

    /* afpd answers a file's refused chmod(2) with success, and Netatalk 2 a
     * directory's; kUserIsOwner also marks euid 0 and root's objects. */
    if ((bitmap & kFPUnixPrivsBit)
            && (fp.isdir ? afp_server_keeps_directory_modes(vol->server)
                : (!(fp.unixprivs.ua_permissions & kUserIsOwner)
                   || fp.unixprivs.uid == 0))) {
        /* afpd keeps a file's special bits, so their clearing counts as done,
         * and hides a directory's set-group-ID bit. */
        const unsigned int shown = S_IRWXU | S_IRWXG | S_IRWXO
                                   | (fp.isdir ? S_ISUID | S_ISVTX : 0);
        unsigned int added = fp.isdir ? 0
                             : mode & ~was & (S_ISUID | S_ISGID | S_ISVTX);
        unsigned int asked = ((mode ^ was) & shown) | added;

        if (asked) {
            memset(&now, 0, sizeof(now));
            ret = get_parameters(vol, t->did, t->afp_name, kFPUnixPrivsBit,
                                 &now);

            if (ret) {
                return ret;
            }

            if (!(((now.unixprivs.permissions ^ was) & shown)
                    | (now.unixprivs.permissions & added))) {
                result = -EPERM;
            }
        }
    }

    if (privs & (ML_SET_UID | ML_SET_GID)) {
        ret = set_owner(vol, t->did, t->afp_name, &fp, was,
                        (privs & ML_SET_UID) ? uid : fp.unixprivs.uid,
                        (privs & ML_SET_GID) ? gid : fp.unixprivs.gid);
        dir_cache_invalidate(vol, t->did, t->name, 0);

        /* afpd dates the folder of a file whose owner changes too. */
        if (!fp.isdir) {
            dir_cache_forget_dir(vol, t->did);
        }

        if (ret) {
            return ret;
        }
    }

    return result;
}

/*!
 * @brief Set the mode, owner, group and modification time of an object
 *
 * @param[in] vol    volume of the object
 * @param[in] path   UTF-8 path of the object
 * @param[in] which  ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
 * @param[in] mode   the mode, for ML_SET_MODE
 * @param[in] uid    the owner, for ML_SET_UID
 * @param[in] gid    the group, for ML_SET_GID
 * @param[in] mtime  the modification time, for ML_SET_MTIME
 * @returns 0, or a negative errno; a time asked is set even where the
 *          privileges cannot be read or set
 */
int ml_setattr(struct afp_volume * vol, const char *path, unsigned int which,
               mode_t mode, uid_t uid, gid_t gid, time_t mtime)
{
    struct afp_dirent e;
    struct ml_target t;
    unsigned int privs;
    int result;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = appledouble_setattr(vol, path);

    if (ret < 0) {
        return ret;
    }

    privs = setattr_privs(vol, which, uid, gid, &result);

    if (privs == ML_SETATTR_EXISTS) {
        return ml_entry_from_cache(vol, path, ML_ENTRY_CACHED, &t, &e);
    }

    if (!privs && !(which & ML_SET_MTIME)) {
        return result;
    }

    ret = ml_resolve(vol, path, &t);
    return ret ? ret : setattr_send(vol, &t, which, privs, mode, uid, gid,
                                    mtime, result);
}

/*!
 * @brief Set the mode, owner, group and modification time of a resolved object
 *
 * @param[in] vol    volume of the object
 * @param[in] t      the object's directory and name
 * @param[in] which  ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
 * @param[in] mode   the mode, for ML_SET_MODE
 * @param[in] uid    the owner, for ML_SET_UID
 * @param[in] gid    the group, for ML_SET_GID
 * @param[in] mtime  the modification time, for ML_SET_MTIME
 * @returns 0, or a negative errno, as ml_setattr()
 */
static int ml_setattr_at(struct afp_volume *vol, const struct ml_target *t,
                         unsigned int which, mode_t mode, uid_t uid, gid_t gid,
                         time_t mtime)
{
    struct afp_dirent e;
    unsigned int privs;
    int result;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    privs = setattr_privs(vol, which, uid, gid, &result);

    if (privs == ML_SETATTR_EXISTS) {
        memset(&e, 0, sizeof(e));
        return read_entry(vol, t, ML_ENTRY_CACHED, &e);
    }

    if (!privs && !(which & ML_SET_MTIME)) {
        return result;
    }

    return setattr_send(vol, t, which, privs, mode, uid, gid, mtime, result);
}

/*!
 * @brief Set the mode of a file or a directory
 *
 * @param[in] vol   volume of the object
 * @param[in] path  UTF-8 path of the object
 * @param[in] mode  the mode
 * @returns 0, or a negative errno, as ml_setattr()
 */
int ml_chmod(struct afp_volume * vol, const char *path, mode_t mode)
{
    return ml_setattr(vol, path, ML_SET_MODE, mode, 0, 0, 0);
}


/*!
 * @brief Map the answer of an FPDelete to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0 for kFPNoErr, or a positive errno: EPERM for a locked object,
 *          EBUSY for one open elsewhere, EROFS for a read-only filesystem,
 *          ENOTEMPTY for a directory with entries, EIO for an unexpected
 *          answer or a request without one, or the server's EACCES or ENOENT
 */
static int delete_errno(int rc)
{
    switch (rc) {
    case kFPObjectLocked:
        return EPERM;

    case kFPFileBusy:
        return EBUSY;

    case kFPDirNotEmpty:
        return ENOTEMPTY;

    default:
        return ll_answer_errno(rc);
    }
}

/*!
 * @brief Delete a resolved object with FPDelete
 *
 * The cache forgets the name whatever the answer, as a refusal may come
 * from an object other than the one its record describes.
 *
 * @param[in,out] vol  volume of the object
 * @param[in]     t    the resolved path
 * @returns 0, or a negative errno, as delete_errno() gives it
 */
static int delete_target(struct afp_volume *vol, const struct ml_target *t)
{
    int ret = delete_errno(afp_delete(vol, t->did, t->afp_name));
    dir_cache_remove(vol, t->did, t->name);
    return -ret;
}

/*!
 * @brief Read the object an unlink names, which must be a file
 *
 * FPDelete removes an empty directory too; one goes by rmdir(2).
 *
 * @param[in]  vol   volume of the file
 * @param[in]  t     the file's directory and name
 * @param[out] e     receives its parameters, or NULL
 * @returns 0 for a file, -EISDIR for a directory, or the read's errno
 */
static int unlinked_file(struct afp_volume *vol, const struct ml_target *t,
                         struct afp_dirent *e)
{
    struct afp_dirent own;
    int ret;

    if (!e) {
        e = &own;
    }

    memset(e, 0, sizeof(*e));
    ret = read_entry(vol, t, ML_ENTRY_CACHED, e);

    /* Another session may have put a file in the folder's place. */
    if (ret == 0 && e->isdir) {
        ret = read_entry(vol, t, ML_ENTRY_FRESH, e);
    }

    return ret ? ret : e->isdir ? -EISDIR : 0;
}

/*!
 * @brief Delete the file at path with FPDelete
 *
 * The type comes from the cache's record, so an empty folder another
 * session put at the name since goes, and a full one refuses.
 *
 * @param[in] vol   volume of the file
 * @param[in] path  UTF-8 path of the file
 * @returns 0, or a negative errno: -EISDIR for a directory, -ENOTEMPTY for
 *          a full one a record took for a file, -ENOTDIR for a path through
 *          a file, the lookups' errno when they fail, -EROFS for a
 *          read-only filesystem, -EPERM for a locked file, -EBUSY for one
 *          open elsewhere, -EIO for an unexpected answer or a request
 *          without one
 */
int ml_unlink(struct afp_volume * vol, const char *path)
{
    struct ml_target t;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = appledouble_unlink(vol, path);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(vol, path, &t);
    ret = ret ? ret : unlinked_file(vol, &t, NULL);
    return ret ? ret : delete_target(vol, &t);
}




/*!
 * @brief Create a directory at path with FPCreateDir
 *
 * The new directory gets the mode asked for, as set_created_mode() gives it.
 *
 * @param[in] vol   volume of the directory
 * @param[in] path  UTF-8 path of the new directory
 * @param[in] mode  the mode asked for
 * @returns 0, or a negative errno: the lookup's when it fails, -EROFS for a
 *          read-only filesystem, -EPERM for a volume without directories,
 *          -EIO for an unexpected answer or a request without one
 */
int ml_mkdir(struct afp_volume * vol, const char *path, mode_t mode)
{
    struct ml_target t;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = appledouble_mkdir(vol, path, mode);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(vol, path, &t);
    return ret ? ret : ml_mkdir_at(vol, &t, mode);
}

/*!
 * @brief Create a directory at its parent and name with FPCreateDir
 *
 * @param[in] vol   volume of the directory
 * @param[in] t     the new directory's parent and name
 * @param[in] mode  the mode asked for
 * @returns 0, or a negative errno, as ml_mkdir()
 */
int ml_mkdir_at(struct afp_volume *vol, const struct ml_target *t,
                mode_t mode)
{
    unsigned int result_did;
    uint64_t sent;
    int ret, rc;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    if (ll_wait_out_reconnect(vol) != 0) {
        return -EIO;
    }

    sent = dir_cache_changes(vol);
    rc = afp_createdir(vol, t->did, t->afp_name, &result_did);

    switch (rc) {
    case kFPDiskFull:
        ret = ENOSPC;
        break;

    case kFPObjectExists:
        ret = EEXIST;
        break;

    /* mkdir(2)'s errno for a filesystem without directories */
    case kFPFlatVol:
        ret = EPERM;
        break;

    default:
        ret = ll_answer_errno(rc);
    }

    /* A taken name only ends a cached absence, as nothing changed; any
     * other answer may have put a new object there. */
    if (ret == 0 && result_did != 0) {
        dir_cache_made_dir(vol, t->did, t->name, result_did, sent);
    } else if (ret == EEXIST) {
        dir_cache_invalidate(vol, t->did, t->name, 0);
    } else {
        dir_cache_remove(vol, t->did, t->name);
    }

    if (ret == 0) {
        set_created_mode(vol, t, mode, 0);
    }

    return -ret;
}

/*!
 * @brief Close an open fork and take it off the volume's open-fork list
 *
 * The caller releases the record whatever the result.
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork, or NULL
 * @returns the flush's result, 0 without one, or a negative errno: the fork's
 *          failure, or -EIO where held bytes were let go or the close failed
 */
int ml_close(struct afp_volume * volume, struct afp_file_info * fp)
{
    unsigned char flags;
    int released;
    int gated;
    int ret = 0;
    int synced = 0;

    /* The logic here is that if we don't have an fp anymore, then the
       fork must already be closed. */
    if (!fp) {
        return -EBADF;
    }

    if (fp->resource) {
        return appledouble_close(volume, fp);
    }

    /* No write or ask of the fork stays queued behind the FPCloseFork. */
    released = ml_free_steps(fp, 1, &gated);

    /* Fork 0: a failed server-side copy, a new session or an open that named
     * fork 0 left no fork; the last leaves its record listed. */
    if (__atomic_load_n(&fp->forkid, __ATOMIC_ACQUIRE) == 0) {
        fork_closed(volume, fp);
        return released;
    }

    /* After a failed reconnect the closes make no attempt of their own. */
    flags = gated ? DSI_SEND_NO_RECONNECT : 0;
    synced = ml_close_flush(volume, fp, flags);

    switch (close_fork(volume, fp, flags)) {
    case kFPNoErr:
        break;

    default:
    case kFPParamErr:
    case kFPMiscErr:
        ret = EIO;
        break;
    }

    fork_closed(volume, fp);
    return ret ? -ret : released ? released : synced;
}

/*!
 * @brief Send what an open fork holds and wait for its writes, for close(2)
 *
 * @param[in,out] fp  the open fork, or an AppleDouble pseudo-file
 * @returns 0, the fork's failure as a negative errno, or -EIO for bytes held
 */
int ml_flush(struct afp_file_info *fp)
{
    return fp->writes_behind ? behind_flush(fp) : 0;
}

/*!
 * @brief Flush an open data or resource fork to the server's disk, with flags
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork, dirty again if the flush fails or a
 *                        write lands during it
 * @param[in]     flags   the flush's DSI_SEND_* flags
 * @returns 0, -EACCES when the server denies access, or -EIO for any other
 *          failure, also for a handle without a fork
 */
static int ml_fsync_flags(struct afp_volume *volume, struct afp_file_info *fp,
                          unsigned char flags)
{
    unsigned char was_dirty;
    int rc;

    if (fp->resource > AFP_META_RESOURCE) {
        return 0;
    }

    if (__atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0) {
        return -EIO;
    }

    /* A write that completes during the flush marks the fork again. */
    was_dirty = __atomic_exchange_n(&fp->dirty, 0, __ATOMIC_RELAXED);
    /* A server without FPSyncFork answers kFPCallNotSupported. */
    rc = volume->server->using_version->av_number >= 31
         ? afp_syncfork(volume, fork_number(volume, fp), flags)
         : kFPCallNotSupported;

    if (rc == kFPCallNotSupported) {
        rc = afp_flushfork(volume, fork_number(volume, fp), flags);
    }

    /* Netatalk dates a written resource fork at its flush. */
    if (was_dirty && fp->resource == AFP_META_RESOURCE) {
        ll_fork_changed(volume, fp, 0, 0);
    }

    if (rc == kFPNoErr) {
        return 0;
    }

    if (was_dirty) {
        __atomic_store_n(&fp->dirty, 1, __ATOMIC_RELAXED);
    }

    return rc == kFPAccessDenied ? -EACCES : -EIO;
}

/*!
 * @brief Flush an open data or resource fork to the server's disk, for fsync(2)
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @returns ml_fsync_flags()'s result, or the fork's failure as a negative
 *          errno, -EIO where held bytes do not leave
 */
int ml_fsync(struct afp_volume * volume, struct afp_file_info * fp)
{
    int failure = 0;
    int rc;

    if (fp->resource == AFP_META_NONE
            && behind_drain_file(volume, fp) != 0) {
        return -EIO;
    }

    if (fp->writes_behind) {
        failure = behind_failure(fp);
    }

    if (failure == EIO) {
        return -EIO;
    }

    rc = ml_fsync_flags(volume, fp, 0);
    return failure ? -failure : rc;
}

/*!
 * @brief Flush a written fork as its file closes, on a flush_on_close mount
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the open fork
 * @param[in]     flags   the flush's DSI_SEND_* flags
 * @returns 0 with nothing to flush, otherwise the result of ml_fsync_flags()
 */
int ml_close_flush(struct afp_volume *volume, struct afp_file_info *fp,
                   unsigned char flags)
{
    if (!__atomic_load_n(&fp->dirty, __ATOMIC_RELAXED)
            || !(volume->extra_flags & VOLUME_EXTRA_FLAGS_FLUSH_ON_CLOSE)) {
        return 0;
    }

    return ml_fsync_flags(volume, fp, flags);
}

/*!
 * @brief Present a resolved object's record as its attributes
 *
 * The volume's root shows the mount's time.
 *
 * @param[in]     volume  volume of the object
 * @param[in]     t       the object's directory and name
 * @param[in,out] e       its record
 * @param[out]    stbuf   receives the attributes
 * @returns 0, or a negative errno, as afp_dirent_to_stat() gives it
 */
int ml_dirent_to_stat(struct afp_volume *volume, const struct ml_target *t,
                      struct afp_dirent *e, struct stat *stbuf)
{
    if (t->did == AFP_ROOT_DID && t->name[0] == '\0') {
        e->create_ns = afp_ns_from_sec(volume->mount_time);
        e->mod_ns = e->create_ns;
        e->valid |= kFPCreateDateBit | kFPModDateBit;
    }

    return afp_dirent_to_stat(volume, e, stbuf);
}

/*!
 * @brief Give a listed object's attributes while the listing's record holds
 *
 * @param[in]     volume  volume of the folder
 * @param[in]     l       the listing
 * @param[in]     t       the folder's ID and the entry's name
 * @param[in,out] e       a copy of the entry's record
 * @param[out]    stbuf   receives the attributes
 * @returns ml_dirent_to_stat()'s answer, or -ESTALE where the object or its
 *          name changed since the listing's request
 */
int ml_listed_to_stat(struct afp_volume *volume, const struct afp_listing *l,
                      const struct ml_target *t, struct afp_dirent *e,
                      struct stat *stbuf)
{
    return dir_cache_listed_holds(volume, t->did, t->name, e->cnid, l->sent)
           ? ml_dirent_to_stat(volume, t, e, stbuf) : -ESTALE;
}

/*!
 * @brief Fetch a stat's record, raised over a write-behind copy taken first
 *
 * @param[in]     volume   volume of the object
 * @param[in]     t        the resolved path
 * @param[in]     how      as read_entry() takes it
 * @param[in]     drained  the stat's drain's answer
 * @param[in,out] copy     the copy, taken here where drained is 0
 * @param[out]    e        receives the object's record
 * @returns read_entry()'s answer, or ll_wait_out_reconnect()'s -EIO
 */
static int fetch_raised(struct afp_volume *volume, const struct ml_target *t,
                        int how, int drained, struct afp_behind_copy *copy,
                        struct afp_dirent *e)
{
    int ret = 0;

    /* A refused drain's request starts again beside a reconnect. */
    if (drained == 0) {
        behind_copy(volume->server, copy);
    } else {
        ret = ll_wait_out_reconnect(volume);
    }

    if (ret == 0) {
        memset(e, 0, sizeof(*e));
        ret = read_entry(volume, t, how, e);
    }

    if (ret == 0) {
        behind_raise(copy, t->did, t->name, e);
    }

    return ret;
}

/*!
 * @brief Read a name's record for a lookup or a stat
 *
 * A file's written bytes land first or show in its length; the cache-only
 * read's lookups count where no request follows, the second read's nowhere.
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the name's folder and names
 * @param[out] e       receives the record
 * @returns 0, or a negative errno
 */
int ml_lookup_at(struct afp_volume *volume, const struct ml_target *t,
                 struct afp_dirent *e)
{
    struct afp_behind_copy copy;
    struct dir_cache_counts tally = { 0 };
    struct dir_cache_counts dropped = { 0 };
    /* Loaded before the first read: at 0, every write(2) that returned has
     * had its answer's close and forget. */
    unsigned int behind = rings_behind_taken(volume->server);
    int drained;
    int ret;
    memset(e, 0, sizeof(*e));
    ret = cached_entry(volume, t, ML_ENTRY_CACHED, e, &tally);
    afpc_point(AFPC_POINT_STAT_CACHED, volume);

    if (behind && ret == 0 && !e->isdir) {
        /* A record that holds after the drain was stored after the file's
         * last answer taken. */
        drained = behind_stat(volume, t,
                              (e->valid & kFPNodeIDBit) ? e->cnid : 0, &copy);
        memset(e, 0, sizeof(*e));
        ret = cached_entry(volume, t, ML_ENTRY_CACHED, e, &dropped);

        if (ret != 1 || drained == AFP_DRAIN_RECONNECT_FAILED) {
            dir_cache_add_tally(volume, &tally);
        }

        if (ret == 0 && drained) {
            behind_raise(&copy, t->did, t->name, e);
        } else if (ret == 1) {
            ret = drained == AFP_DRAIN_RECONNECT_FAILED ? -EIO
                  : ll_wait_out_reconnect(volume);
            ret = ret ? ret : fetch_raised(volume, t, ML_ENTRY_CACHED,
                                           drained, &copy, e);
        }
    } else if (behind && ret == 1) {
        ret = ll_wait_out_reconnect(volume);

        if (ret == 0) {
            drained = behind_stat(volume, t, 0, &copy);
            ret = drained == AFP_DRAIN_RECONNECT_FAILED ? -EIO
                  : fetch_raised(volume, t, ML_ENTRY_CACHED, drained, &copy,
                                 e);
        }
    } else if (ret == 1) {
        memset(e, 0, sizeof(*e));
        ret = read_entry(volume, t, ML_ENTRY_CACHED, e);
    } else {
        dir_cache_add_tally(volume, &tally);
    }

    return ret;
}

/*!
 * @brief Read the attributes of a resolved file or directory
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the resolved object
 * @param[in]  fresh   1 to ask the server, 0 to take the cache's record
 *                     while its parameters hold
 * @param[out] stbuf   receives the attributes
 * @returns 0, or a negative errno
 */
static int read_attributes_at(struct afp_volume *volume,
                              const struct ml_target *t, int fresh,
                              struct stat *stbuf)
{
    struct afp_dirent e;
    int ret;
    memset(stbuf, 0, sizeof(struct stat));
    ret = fresh ? ml_entry_at(volume, t, ML_ENTRY_FRESH, &e)
          : ml_lookup_at(volume, t, &e);
    return ret ? ret : ml_dirent_to_stat(volume, t, &e, stbuf);
}

/*!
 * @brief Read the attributes of a file or a directory from the server
 *
 * A pseudo-file's come from its file's record, the cache's while it holds.
 *
 * @param[in]  volume  volume of the object
 * @param[in]  path    UTF-8 path, of a file, a directory or a pseudo-file
 * @param[out] stbuf   receives the attributes
 * @returns 0, or a negative errno
 */
int ml_getattr_fresh(struct afp_volume *volume, const char *path,
                     struct stat *stbuf)
{
    struct ml_target t;
    int ret;
    memset(stbuf, 0, sizeof(struct stat));
    ret = appledouble_getattr(volume, path, stbuf);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : read_attributes_at(volume, &t, 1, stbuf);
}

/*!
 * @brief Write to an open fork
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     data    bytes to write
 * @param[in]     size    length of data
 * @param[in]     offset  byte offset to write at
 * @param[in]     append  1 for an append, which goes to the fork's end on
 *                        the server; the Finder info's and the comment's
 *                        pseudo-files write at offset
 * @param[in,out] fp      the open fork, or an AppleDouble pseudo-file
 * @returns bytes written, or a negative errno
 */
int ml_write(struct afp_volume * volume,
             const char *data, size_t size, off_t offset, int append,
             struct afp_file_info * fp)
{
    int through;
    int ret;
    size_t totalwritten = 0;

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    /* The view's resource fork is the fork itself, so an append goes to
     * the fork's end, as the view's length may come from the cache. */
    if (fp->resource == AFP_META_RESOURCE) {
        ret = ll_write(volume, data, size, offset, append, fp, &totalwritten);
        return ret < 0 ? ret : (int) totalwritten;
    }

    ret = appledouble_write(volume, fp, data, size, offset, &totalwritten);

    if (ret < 0) {
        return ret;
    }

    if (ret == 1) {
        return totalwritten;
    }

    /* A file's writes keep one order: another writer's bytes land first. */
    through = __atomic_load_n(&fp->writer_gate, __ATOMIC_ACQUIRE);

    if (through && behind_drain_file(volume, fp) != 0) {
        return -EIO;
    }

    if (fp->writes_behind) {
        return behind_write(volume, data, size, offset, append, through, fp);
    }

    ret = ll_write(volume, data, size, offset, append, fp, &totalwritten);
    return ret < 0 ? ret : (int) totalwritten;
}

/* A smaller copy takes less time through the client than the offload does. */
#define AFP_COPY_OFFLOAD_MIN_BYTES (8U * 1024U * 1024U)
/* The cap counts both forks and applies where a long command drops the
 * session. On a server that copies faster than about 9 MB/s, 1 GiB stays
 * inside afpd's idle limit, 2 minutes by default. */
#define AFP_COPY_OFFLOAD_MAX_BYTES (1024ULL * 1024 * 1024)
/* A copy through the client returns after this count of quanta, so one call
 * is a bounded run of requests. The caller continues from there. */
#define AFP_COPY_QUANTA_PER_CALL 16U
/* A copy inherits these attributes, which would refuse the reopen for
 * writing, a rename, or a delete of it. */
#define AFP_COPY_INHIBIT_ATTRIBUTES \
    (kFPWriteInhibitBit | kFPRenameInhibitBit | kFPDeleteInhibitBit)
#define AFP_COPY_REOPEN_BITMAP (kFPNodeIDBit | kFPExtDataForkLenBit)

/*!
 * @brief Read two forks' names together, testing each holds its fork's file
 *
 * FPCopyFile and FPDelete go by name: each name must hold the node ID its
 * fork's open reported.
 *
 * @param[in]  volume  volume of the forks
 * @param[in]  fps     the two open forks
 * @param[in]  bitmap  file parameters to read, with the node ID added
 * @param[out] params  the parameters of the file at each fork's name
 * @param[out] t       each fork's directory and names
 * @returns 1 when each name holds the file its fork opened, 0 otherwise
 */
static int forks_still_named(struct afp_volume *volume,
                             struct afp_file_info *const fps[2],
                             unsigned int bitmap, struct afp_dirent params[2],
                             struct ml_target t[2])
{
    unsigned int cnids[2];
    unsigned int dids[2];
    const char *names[2];
    int results[2];

    for (unsigned int i = 0; i < 2; i++) {
        cnids[i] = fork_names(volume, fps[i], &t[i]);
        dids[i] = t[i].did;
        names[i] = t[i].afp_name;

        if (cnids[i] == 0) {
            return 0;
        }
    }

    afp_getfiledirparms_all(volume, dids, bitmap | kFPNodeIDBit, 0, names, 2,
                            params, results);
    return results[0] == kFPNoErr && params[0].cnid == cnids[0]
           && results[1] == kFPNoErr && params[1].cnid == cnids[1];
}

/*!
 * @brief The parameters a copy's new file takes, as a newly written file would
 *
 * @param[in,out] dst   the destination's parameters, which receive the time
 * @param[in]     made  whether the server made the copy
 * @returns the bitmap of the parameters to set, or 0 for none
 */
static unsigned short copy_params(struct afp_dirent *dst, int made)
{
    unsigned short bitmap = dst->unixprivs.permissions ? kFPUnixPrivsBit : 0;

    if (made) {
        bitmap |= kFPModDateBit;
        dst->mod_ns = afp_ns_from_sec(time(NULL));
    }

    return bitmap;
}

/*!
 * @brief Leave a handle without a fork
 *
 * The handle leaves the volume's open-fork list and keeps fork number 0, for
 * which the client sends no request. Its name may hold another file now.
 *
 * @param[in]     volume  volume of the fork
 * @param[in,out] fp      the handle
 * @returns -EIO
 */
static ssize_t copy_lost_fork(struct afp_volume *volume,
                              struct afp_file_info *fp)
{
    remove_opened_fork(volume, fp);
    __atomic_store_n(&fp->forkid, 0, __ATOMIC_RELAXED);
    dir_cache_remove(volume, fp->did, fp->name);
    return -EIO;
}

/*!
 * @brief Replace the empty destination with FPCopyFile's copy and reopen it
 *
 * With no copy made, the handle is left open on an empty file at the name.
 *
 * @param[in]     volume  volume of both forks
 * @param[in,out] fp_out  the destination's open data fork, reopened here
 * @param[in]     in      the source's directory and names
 * @param[in]     out     the destination's
 * @param[in]     src     the source's parameters
 * @param[in,out] dst     the destination's parameters, whose mode and time
 *                        the new file takes
 * @returns the bytes copied, 0 when the server made no copy, or -EIO with
 *          the handle left without a fork
 */
static ssize_t copy_into_destination(struct afp_volume *volume,
                                     struct afp_file_info *fp_out,
                                     struct ml_target *in,
                                     struct ml_target *out,
                                     const struct afp_dirent *src,
                                     struct afp_dirent *dst)
{
    int in_order = afp_server_runs_requests_in_order(volume->server);
    unsigned short bitmap;
    int results[3];
    int deleted;
    int exists = 0;
    int opened;
    /* 1 after the paired set succeeded, -1 after a set that failed, else 0 */
    int set = 0;
    int rc;
    afpc_point(AFPC_POINT_COPY_CLOSE, volume);

    /* afpd's copy makes its file exclusively: a copy made had the name free,
     * whatever the delete answered. */
    if (in_order) {
        unsigned int session = __atomic_load_n(&fp_out->session,
                                               __ATOMIC_RELAXED);
        unsigned short forkid = __atomic_exchange_n(&fp_out->forkid, 0,
                                                    __ATOMIC_RELAXED);
        /* afpd frees a fork whose close it refuses. */
        afp_close_delete_copy(volume,
                              afpc_dsi_fork(volume->server, session, forkid),
                              in->did, in->afp_name, out->did, out->afp_name,
                              results);

        if (results[0] == AFP_NEVER_LEFT) {
            close_fork_unsent(volume->server, session, forkid);
        }

        /* A copy made replaced the file whose close went unanswered. */
        if (afpc_dsi_unanswered(results[0]) && results[2] != kFPNoErr) {
            return copy_lost_fork(volume, fp_out);
        }

        deleted = results[1] == kFPNoErr;
        rc = results[2];
    } else {
        /* The record holds fork 0 from the close's start. */
        if (close_fork(volume, fp_out, 0) != kFPNoErr) {
            return copy_lost_fork(volume, fp_out);
        }

        rc = afp_delete(volume, out->did, out->afp_name);
        deleted = rc == kFPNoErr;

        if (deleted) {
            rc = afp_copyfile(volume, in->did, in->afp_name, out->did,
                              out->afp_name);
        }
    }

    /* The name holds a file, never truncated. It is a copy whose reply timed
     * out, the file a refused delete left, or a new empty one for a copy
     * through the client. */
    if (rc != kFPNoErr) {
        switch (afp_createfile(volume, kFPSoftCreate, out->did,
                               out->afp_name)) {
        case kFPNoErr:
            break;

        case kFPObjectExists:
            exists = 1;
            break;

        default:
            return copy_lost_fork(volume, fp_out);
        }
    }

    /* A reply without the node ID leaves 0, never the deleted file's. */
    __atomic_store_n(&fp_out->cnid, 0, __ATOMIC_RELAXED);

    /* On Netatalk the set goes first and, with UNIX privileges, gives the copy
     * the destination's mode, checked readable and writable by the user. */
    if (in_order && rc == kFPNoErr) {
        bitmap = copy_params(dst, 1);
        afp_setfiledirparms_open(volume, out->did, out->afp_name, bitmap, dst,
                                 fp_out->fork_access, AFP_COPY_REOPEN_BITMAP,
                                 fp_out, results);
        set = results[0] == kFPNoErr ? 1 : -1;
        opened = results[1];
    } else {
        opened = afp_openfork(volume, 0, out->did, fp_out->fork_access,
                              AFP_COPY_REOPEN_BITMAP, out->afp_name, fp_out);
    }

    /* A copy whose mode refuses the reopen, as Netatalk 2's of a read-only
     * source does with a lock error, gives way to a file the client fills. */
    if ((opened == kFPAccessDenied || opened == kFPLockErr)
            && rc == kFPNoErr
            && afp_delete(volume, out->did, out->afp_name) == kFPNoErr
            && afp_createfile(volume, kFPSoftCreate, out->did,
                              out->afp_name) == kFPNoErr) {
        rc = opened;
        set = 0;
        opened = afp_openfork(volume, 0, out->did, fp_out->fork_access,
                              AFP_COPY_REOPEN_BITMAP, out->afp_name, fp_out);
    }

    if (opened != kFPNoErr) {
        return copy_lost_fork(volume, fp_out);
    }

    /* A new session since the close took the record off the volume's list. */
    remove_opened_fork(volume, fp_out);

    if (add_opened_fork(volume, fp_out) != 0) {
        return copy_lost_fork(volume, fp_out);
    }

    /* At a copy's ETIMEDOUT a new node of the source's length is the copy; any
     * other loses the fork but the handle's own, where the delete failed. */
    if (exists) {
        int new_node = __atomic_load_n(&fp_out->cnid, __ATOMIC_RELAXED)
                       != dst->cnid;

        if (new_node && (in_order || deleted) && rc == ETIMEDOUT
                && __atomic_load_n(&fp_out->size, __ATOMIC_RELAXED)
                == src->size) {
            rc = kFPNoErr;
        } else if (new_node || deleted) {
            close_fork(volume, fp_out, 0);
            return copy_lost_fork(volume, fp_out);
        }
    }

    /* The name holds a new file: an empty one, or a copy. */
    if (set == 0 && (!exists || rc == kFPNoErr)) {
        bitmap = copy_params(dst, rc == kFPNoErr);

        if (bitmap && afp_setfiledirparms(volume, out->did, out->afp_name,
                                          bitmap, dst) != kFPNoErr) {
            set = -1;
        }
    }

    if (set < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "copy to %s kept the server's mode or date",
                       out->afp_name);
    }

    /* The name holds a new file, or the destination as it was. */
    dir_cache_remove(volume, out->did, out->name);

    if (rc != kFPNoErr) {
        return 0;
    }

    __atomic_store_n(&fp_out->dirty, 1, __ATOMIC_RELAXED);
    return (ssize_t) src->size;
}

static ssize_t copy_by_exchange(struct afp_volume *volume,
                                struct afp_file_info *fp_out,
                                const struct ml_target *in,
                                const struct ml_target *out,
                                const struct afp_dirent *src,
                                struct afp_dirent *dst, struct ml_tail *tail);

/*!
 * @brief Copy a whole data fork on the server with FPCopyFile
 *
 * Holds the volume's open_lock for writing from the check of the names until
 * the destination's fork is reopened or lost.
 *
 * @param[in]     volume   volume of both forks
 * @param[in]     fp_in    the source's open fork
 * @param[in]     off_in   offset in the source, 0 to qualify
 * @param[in,out] fp_out   the destination's open fork
 * @param[in]     off_out  offset in the destination, 0 to qualify
 * @param[in]     len      bytes to copy, the source's whole data fork
 * @param[out]    tail     the tail of a copy by exchange, or NULL for one by
 *                         the delete and FPCopyFile
 * @returns the bytes copied, 0 with the fork open and no copy made, or -EIO
 *          where held bytes stay or the handle is left without a fork
 */
static ssize_t copy_range_on_server(struct afp_volume *volume,
                                    struct afp_file_info *fp_in,
                                    off_t off_in,
                                    struct afp_file_info *fp_out,
                                    off_t off_out, size_t len,
                                    struct ml_tail *tail)
{
    unsigned int unix_privs = volume->extra_flags
                              & VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    /* An Apple server's copy may keep the source's mode, which can refuse
     * the reopen for reading and writing. */
    int source_mode = unix_privs && afp_server_is_apple(volume->server);
    uint64_t cap = afp_server_drops_long_commands(volume->server)
                   ? AFP_COPY_OFFLOAD_MAX_BYTES : UINT64_MAX;
    struct afp_file_info *const fps[2] = { fp_in, fp_out };
    struct afp_dirent found[2];
    struct ml_target at[2];
    const struct afp_dirent *src = &found[0];
    struct afp_dirent *dst = &found[1];
    ssize_t copied;

    if (fp_in->resource != AFP_META_NONE || fp_out->resource != AFP_META_NONE
            || __atomic_load_n(&fp_in->forkid, __ATOMIC_RELAXED) == 0
            || __atomic_load_n(&fp_out->forkid, __ATOMIC_RELAXED) == 0
            || !fp_out->created
            || __atomic_load_n(&fp_out->size, __ATOMIC_RELAXED) != 0
            || off_in != 0 || off_out != 0
            || len < AFP_COPY_OFFLOAD_MIN_BYTES || len > cap
            || !afp_server_copies_files(volume->server)
            || (tail && (!afp_server_runs_requests_in_order(volume->server)
                         || (volume->attributes & kNoExchangeFiles)))) {
        return 0;
    }

    if (behind_drain_file(volume, fp_in) != 0
            || behind_drain_file(volume, fp_out) != 0) {
        return -EIO;
    }

    /* Every ll_open() in flight has listed its record once this returns. */
    pthread_rwlock_wrlock(&volume->open_lock);

    /* A source not len long (another file, a changed fork), and a source or
     * destination whose mode refuses the copy, go through the client. */
    if (other_fork_open(volume, fp_out)
            || !forks_still_named(volume, fps,
                                  kFPAttributeBit | kFPExtDataForkLenBit
                                  | kFPExtRsrcForkLenBit
                                  | (unix_privs ? kFPUnixPrivsBit : 0),
                                  found, at)
            || src->size != len
            || src->resourcesize > cap - src->size
            || (src->attributes & AFP_COPY_INHIBIT_ATTRIBUTES)
            || (source_mode && (~src->unixprivs.permissions
                                & (S_IRUSR | S_IWUSR)))
            || dst->size != 0 || dst->resourcesize != 0
            || (unix_privs && (~dst->unixprivs.ua_permissions
                               & (kUserCanRead | kUserCanWrite)))) {
        copied = 0;
    } else if (tail) {
        copied = copy_by_exchange(volume, fp_out, &at[0], &at[1], src, dst,
                                  tail);
    } else {
        copied = copy_into_destination(volume, fp_out, &at[0], &at[1], src,
                                       dst);
    }

    /* A tail that keeps the hold lets it go after the answer. */
    if (!tail || !tail->holds) {
        pthread_rwlock_unlock(&volume->open_lock);
    }

    return copied;
}

/*!
 * @brief Copy through the client, a read and a write per quantum
 *
 * One call copies up to sixteen quanta. The caller continues from there.
 *
 * @param[in]     volume   volume of both forks
 * @param[in]     fp_in    the source's open fork
 * @param[in]     off_in   offset in the source
 * @param[in,out] fp_out   the destination's open fork
 * @param[in]     off_out  offset in the destination
 * @param[in]     len      the cap on bytes to copy
 * @returns the bytes copied if any, else the read's or the write's error, or
 *          0 at the source's end
 */
static ssize_t copy_range_through_client(struct afp_volume *volume,
                                         struct afp_file_info *fp_in,
                                         off_t off_in,
                                         struct afp_file_info *fp_out,
                                         off_t off_out, size_t len)
{
    unsigned long long quantum = __atomic_load_n(&volume->server->quantum,
                                                 __ATOMIC_RELAXED);
    size_t copied = 0;
    char *buf;
    int eof = 0;
    int ret = 0;
    /* The length stays within INT_MAX, inside the 32-bit count of the
     * caller's reply. */
    len = min(len, min((unsigned long long) INT_MAX,
                       AFP_COPY_QUANTA_PER_CALL * quantum));

    if ((buf = malloc(min(len, quantum))) == NULL) {
        return -ENOMEM;
    }

    while (copied < len && !eof) {
        ret = ml_read(volume, buf, min(len - copied, quantum),
                      off_in + (off_t) copied, fp_in, &eof);

        if (ret <= 0) {
            break;
        }

        ret = ml_write(volume, buf, (size_t) ret, off_out + (off_t) copied,
                       0, fp_out);

        if (ret <= 0) {
            break;
        }

        copied += (size_t) ret;
    }

    free(buf);
    return copied ? (ssize_t) copied : ret;
}

/*!
 * @brief Copy up to len bytes from one open fork to another, moving at most
 *        client_max of them through the client
 *
 * @param[in]     volume      volume of both forks
 * @param[in]     fp_in       the source's open fork
 * @param[in]     off_in      offset in the source
 * @param[in,out] fp_out      the destination's open fork, opened for writing
 * @param[in]     off_out     offset in the destination
 * @param[in]     len         the cap on bytes to copy
 * @param[in]     client_max  the most bytes a copy through the client moves
 * @param[out]    tail        the target form's tail, or NULL for the path
 *                            form's copy by the delete and FPCopyFile
 * @returns the bytes copied, 0 at the source's end, -EOPNOTSUPP for a
 *          pseudo-file other than a resource fork, or another negative errno
 */
static ssize_t copy_range(struct afp_volume *volume,
                          struct afp_file_info *fp_in, off_t off_in,
                          struct afp_file_info *fp_out, off_t off_out,
                          size_t len, size_t client_max,
                          struct ml_tail *tail)
{
    ssize_t copied;

    /* Pseudo-files other than a resource fork have no fork to copy. Linux
     * copies them itself. */
    if (fp_in->resource > AFP_META_RESOURCE
            || fp_out->resource > AFP_META_RESOURCE) {
        return -EOPNOTSUPP;
    }

    if (!fp_out->writable || volume_is_readonly(volume)) {
        return -EBADF;
    }

    if (len == 0) {
        return 0;
    }

    copied = copy_range_on_server(volume, fp_in, off_in, fp_out, off_out,
                                  len, tail);

    if (copied == 0) {
        copied = copy_range_through_client(volume, fp_in, off_in, fp_out,
                                           off_out, min(len, client_max));
    }

    /* A copy into an O_SYNC or O_DSYNC file ends with a flush, as the
     * kernel's writes to one do. */
    if (copied > 0 && fp_out->sync) {
        int rc = ml_fsync(volume, fp_out);

        if (rc < 0) {
            return rc;
        }
    }

    return copied;
}

/*!
 * @brief Copy up to len bytes from one open fork to another, moving at most
 *        client_max of them through the client
 *
 * A qualifying whole data fork copies with FPCopyFile onto the deleted
 * destination, which takes the source's metadata.
 *
 * @param[in]     volume      volume of both forks
 * @param[in]     fp_in       the source's open fork
 * @param[in]     off_in      offset in the source
 * @param[in,out] fp_out      the destination's open fork, opened for writing
 * @param[in]     off_out     offset in the destination
 * @param[in]     len         the cap on bytes to copy
 * @param[in]     client_max  the most bytes a copy through the client moves
 * @returns the bytes copied, 0 at the source's end, -EOPNOTSUPP for a
 *          pseudo-file other than a resource fork, or another negative errno
 */
ssize_t ml_copy_range_within(struct afp_volume *volume,
                             struct afp_file_info *fp_in, off_t off_in,
                             struct afp_file_info *fp_out, off_t off_out,
                             size_t len, size_t client_max)
{
    return copy_range(volume, fp_in, off_in, fp_out, off_out, len, client_max,
                      NULL);
}

/*!
 * @brief Give a converted link target back the server's separators
 *
 * convert_path_to_unix() converts one name and turns a '/' in it into ':'.
 * No composition takes a ':' or a '/', so the conversion keeps a valid
 * target's ':' and '/' in their order, and the k-th ':' of dest, which
 * stands for the k-th ':' or '/' of src, takes back the '/' it stood for.
 * A malformed sequence can take a separator into its replacement; dest
 * then has fewer ':' than src has separators and keeps them all.
 *
 * @param[in,out] dest  the converted target
 * @param[in]     src   the target as the server holds it
 */
static void restore_link_separators(char *dest, const char *src)
{
    size_t colons = 0;
    size_t separators = 0;

    for (const char *d = dest; *d; d++) {
        colons += *d == ':';
    }

    for (const char *s = src; *s; s++) { //NOSONAR c:S3519: src ends in its buffer: ml_readlink_at() reads at most size bytes into size + 1 zeroed ones
        separators += *s == ':' || *s == '/';
    }

    if (colons != separators) {
        return;
    }

    for (char *d = dest; *d; d++) {
        if (*d != ':') {
            continue;
        }

        while (*src && *src != ':' && *src != '/') {
            src++;
        }

        if (*src == '/') {
            *d = '/';
        }

        if (*src) {
            src++;
        }
    }
}

/*!
 * @brief Read the target of a resolved symbolic link
 *
 * afpd reads a link's target whole, so one longer than buf fails; one whose
 * precomposed UTF-8 form fills buf gives its last byte to the terminator.
 *
 * @param[in]  vol   volume of the link
 * @param[in]  t     the link's directory and name
 * @param[in]  node  its node ID, or 0
 * @param[out] buf   receives the target with its terminator
 * @param[in]  size  capacity of buf, at least 1
 * @returns 0, or a negative errno, -ENAMETOOLONG for a size of 0 or above
 *          INT_MAX
 */
int ml_readlink_at(struct afp_volume *vol, const struct ml_target *t,
                   uint32_t node, char *buf, size_t size)
{
    int rc, ret;
    struct afp_file_info fp;
    struct afp_rx_buffer buffer;
    char *link_path;

    if (size == 0 || size == SIZE_MAX || size > INT_MAX) {
        return -ENAMETOOLONG;
    }

    link_path = calloc(size + 1U, 1U);

    if (!link_path) {
        return -ENOMEM;
    }

    memset(buf, 0, size);
    memset(&fp, 0, sizeof(fp));
    fork_now_named(&fp, t);
    fp.cnid = node;
    buffer.data = link_path;
    buffer.maxsize = size;
    buffer.size = 0;
    /* Open the fork to read it: a read-only volume refuses a write open. */
    rc = ll_open_fork(vol, &fp, AFP_OPENFORK_ALLOWREAD, kFPNodeIDBit);
    ret = ll_openfork_errno(rc);

    /* No link holds the name, or a folder does: the record goes. */
    if (ret == ENOENT || ret == EISDIR) {
        dir_cache_remove(vol, t->did, t->name);
    }

    if (ret) {
        goto error;
    }

    afpc_point(AFPC_POINT_SHORT_FORK, vol);

    if (vol->server->using_version->av_number < 30) {
        rc = afp_read(vol, fork_number(vol, &fp), 0, (uint32_t) size, &buffer);
    } else {
        rc = afp_readext(vol, fork_number(vol, &fp), 0, size, &buffer);
    }

    switch (rc) {
    case kFPAccessDenied:
        ret = EACCES;
        goto close_error;

    case kFPLockErr:
        ret = EBUSY;
        goto close_error;

    case kFPEOFErr:
    case kFPNoErr:
        break;

    case kFPMiscErr:
    case kFPParamErr:
    default:
        /* A request not sent or not answered is never a success either. */
        ret = EIO;
        goto close_error;
    }

    switch (close_fork(vol, &fp, 0)) {
    case kFPNoErr:
        break;

    default:
    case kFPParamErr:
    case kFPMiscErr:
        ret = EIO;
        fork_closed(vol, &fp);
        goto error;
    }

    fork_closed(vol, &fp);
    convert_path_to_unix(vol->path_encoding,
                         buf, link_path, (int)size);

    if (!buf[0] && link_path[0]) {
        /* A target whose converted form fills buf gives its last byte to
         * the terminator, and a UTF-8 target the character the cut would
         * split. */
        size_t cut = size - 1;

        while (vol->path_encoding == kFPUTF8Name && cut > 0
                && ((unsigned char) link_path[cut] & 0xC0) == 0x80) {
            cut--;
        }

        link_path[cut] = '\0';
        convert_path_to_unix(vol->path_encoding,
                             buf, link_path, (int)size);
    }

    restore_link_separators(buf, link_path);
    free(link_path);
    return 0;
close_error:
    close_fork(vol, &fp, 0);
    fork_closed(vol, &fp);
error:
    free(link_path);
    return -ret;
}

/*!
 * @brief Delete the empty directory at path with FPDelete
 *
 * @param[in] vol   volume of the directory
 * @param[in] path  UTF-8 path of the directory
 * @returns 0, or a negative errno: -ENOTDIR for a name that is no directory,
 *          the lookups' errno when they fail, -ENOTEMPTY for a directory
 *          with entries, -EROFS for a read-only filesystem, -EPERM for a
 *          locked directory, -EBUSY for one in use elsewhere, -EIO for an
 *          unexpected answer or a request without one
 */
int ml_rmdir(struct afp_volume * vol, const char *path)
{
    struct ml_target t;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = appledouble_rmdir(vol, path);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(vol, path, &t);
    return ret ? ret : ml_rmdir_at(vol, &t);
}

/*!
 * @brief Delete the empty directory at its parent and name with FPDelete
 *
 * @param[in] vol  volume of the directory
 * @param[in] t    the directory's parent and name
 * @returns 0, or a negative errno, as ml_rmdir()
 */
int ml_rmdir_at(struct afp_volume *vol, const struct ml_target *t)
{
    struct afp_dirent e;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    /* Fresh: FPDelete would delete a file put where a cached folder stood. */
    memset(&e, 0, sizeof(e));
    ret = read_entry(vol, t, ML_ENTRY_FRESH, &e);

    if (ret) {
        return ret;
    }

    if (!e.isdir) {
        return -ENOTDIR;
    }

    return delete_target(vol, t);
}

static int ml_truncate_at(struct afp_volume *vol, const struct ml_target *t,
                          uint32_t node, off_t offset);

/*!
 * @brief Set the length of the file at path
 *
 * The data fork opens for writing, takes the length and closes, flushed as
 * a write would be. The path of a resource fork sets that fork's length.
 *
 * @param[in] vol     volume of the file
 * @param[in] path    UTF-8 path of the file
 * @param[in] offset  the new length
 * @returns 0, or a negative errno, the open's when it fails, -EINVAL for a
 *          negative length
 */
int ml_truncate(struct afp_volume * vol, const char *path, off_t offset)
{
    struct ml_target t;
    int ret;

    if (offset < 0) {
        return -EINVAL;
    }

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = appledouble_truncate(vol, path, offset);

    if (ret != 0) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve(vol, path, &t);
    return ret ? ret : ml_truncate_at(vol, &t, 0, offset);
}

/*!
 * @brief Set the length of the file at its directory and name
 *
 * @param[in] vol     volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] node    the node ID the file must hold, which the open compares
 *                    before the truncation, or 0
 * @param[in] offset  the new length
 * @returns 0, or a negative errno, as ml_truncate(): -ENOENT for another
 *          object at the address
 */
static int ml_truncate_at(struct afp_volume *vol, const struct ml_target *t,
                          uint32_t node, off_t offset)
{
    struct afp_file_info *fp;
    int close_ret;
    int ret;

    if (offset < 0) {
        return -EINVAL;
    }

    ret = volume_is_readonly(vol) ? -EROFS
          : open_record_at(vol, t, O_WRONLY, NULL, node, &fp);

    if (ret) {
        return ret;
    }

    ret = ml_ftruncate(vol, fp, offset);
    close_ret = ml_close(vol, fp);
    fork_record_put(fp);
    return ret ? ret : close_ret;
}

/*!
 * @brief Set the length of an open handle's fork or AppleDouble pseudo-file
 *
 * A fork is then dirty, as after a write; appledouble_ftruncate() sets a
 * pseudo-file's.
 *
 * @param[in]     vol     volume of the fork
 * @param[in,out] fp      the open fork
 * @param[in]     offset  the new length
 * @returns 0, or a negative errno, -EIO for a handle without a fork, -EPERM
 *          for the server icon, -EINVAL for a negative length
 */
int ml_ftruncate(struct afp_volume * vol, struct afp_file_info * fp,
                 off_t offset)
{
    int ret;

    if (offset < 0) {
        return -EINVAL;
    }

    ret = appledouble_ftruncate(vol, fp, offset);

    if (ret != 0) {
        return ret < 0 ? ret : 0;
    }

    if (__atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0) {
        return -EIO;
    }

    ret = -ll_setfork_size(vol, fp, offset);

    if (ret == 0) {
        __atomic_store_n(&fp->size, offset, __ATOMIC_RELAXED);
        __atomic_store_n(&fp->dirty, 1, __ATOMIC_RELAXED);
    }

    return ret;
}


/*!
 * @brief Set the modification time of a file or a directory
 *
 * @param[in] vol      volume of the object
 * @param[in] path     UTF-8 path of the object
 * @param[in] timebuf  the times, of which the modification time is set
 * @returns 0, or a negative errno, as ml_setattr()
 */
int ml_utime(struct afp_volume * vol, const char *path,
             struct utimbuf * timebuf)
{
    return ml_setattr(vol, path, ML_SET_MTIME, 0, 0, 0, timebuf->modtime);
}


/*!
 * @brief Create a symbolic link that points to path1
 *
 * The link is a file whose data fork holds the target and whose Finder
 * information carries type slnk and creator rhap. AFP 2 has no links.
 *
 * @param[in] vol    volume of the link
 * @param[in] path1  the link's target
 * @param[in] t      the new link's directory and name
 * @returns 0, or a negative errno, -ENOSYS below AFP 3
 */
int ml_symlink_at(struct afp_volume *vol, const char *path1,
                  const struct ml_target *t)
{
    int ret;
    struct afp_file_info fp;
    struct afp_dirent marker;
    uint64_t written;
    size_t converted_path1_len;
    int rc;
    int created = 0;
    char *converted_path1 = NULL;

    if (vol->server->using_version->av_number < 30) {
        return -ENOSYS;
    }

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    if (ll_wait_out_reconnect(vol) != 0) {
        return -EIO;
    }

    memset(&fp, 0, sizeof(fp));
    /* The target is stored as the server reads a path. */
    ret = convert_path_to_afp_alloc(vol->path_encoding, path1,
                                    &converted_path1);

    if (ret) {
        return ret;
    }

    converted_path1_len = strlen(converted_path1);
    ret = -ll_createfile(vol, t->did, t->name, t->afp_name);

    if (ret) {
        goto error;
    }

    created = 1;
    fork_now_named(&fp, t);
    rc = ll_open_fork(vol, &fp, ll_write_access(vol), 0);
    ret = ll_openfork_errno(rc);

    /* The server may still open the fork, and a deny conflict means another
     * client holds the file open, so the link's file stays. */
    if (ret == ETIMEDOUT || ret == EBUSY) {
        created = 0;
    }

    if (ret) {
        goto error;
    }

    rc = afp_writeext(vol, fork_number(vol, &fp), 0, 0, converted_path1_len,
                      converted_path1, &written);

    switch (rc) {
    case kFPNoErr:
        if (written != converted_path1_len) {
            ret = EIO;
            goto close_error;
        }

        break;

    case kFPAccessDenied:
        ret = EACCES;
        goto close_error;

    case kFPDiskFull:
        ret = ENOSPC;
        goto close_error;

    case kFPObjectNotFound:
        ret = ENOENT;
        goto close_error;

    default:
        ret = EIO;
        goto close_error;
    }

    rc = close_fork(vol, &fp, 0);
    fork_closed(vol, &fp);

    if (rc != kFPNoErr) {
        ret = EIO;
        goto error;
    }

    memset(&marker, 0, sizeof(marker));
    memcpy(marker.finderinfo, ML_SYMLINK_FINDERINFO, 8);
    ret = -set_parameters(vol, t->did, t->afp_name, kFPFinderInfoBit,
                          &marker);
error:

    /* A link the steps after the create could not finish leaves no file
     * in its name, unless its open went unanswered or another client holds
     * the file open. */
    if (ret && created) {
        afp_delete(vol, t->did, t->afp_name);
    }

    /* The name holds the link, another object, or nothing again. */
    dir_cache_remove(vol, t->did, t->name);
    free(converted_path1);
    return -ret;
close_error:
    close_fork(vol, &fp, 0);
    fork_closed(vol, &fp);
    afp_delete(vol, t->did, t->afp_name);
    dir_cache_remove(vol, t->did, t->name);
    free(converted_path1);
    return -ret;
}

/*!
 * @brief Map the answer of an FPMoveAndRename to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0, EACCES for a locked object, EROFS for a name the server cannot
 *          change, EINVAL for a move into itself, or ll_answer_errno()'s
 */
static int move_errno(int rc)
{
    switch (rc) {
    case kFPObjectLocked:
        return EACCES;

    case kFPCantRename:
        return EROFS;

    case kFPCantMove:
        return EINVAL;

    default:
        return ll_answer_errno(rc);
    }
}

/*!
 * @brief Carry a rename into the open forks and the cache
 *
 * The forks go first, so a write answered meanwhile forgets the new name.
 *
 * @param[in,out] vol    volume of the object
 * @param[in]     from   the directory and name the object had
 * @param[in]     to     the directory and name it has
 * @param[in]     cnid   its node ID the cache held before the move, or 0
 * @param[in]     sent   dir_cache_changes() before the move was sent
 * @param[in]     marks  1 where to is a hidden name, which the forks take as
 *                       their mark
 * @returns the fork records renamed
 */
static unsigned int rename_done(struct afp_volume *vol,
                                const struct ml_target *from,
                                const struct ml_target *to, unsigned int cnid,
                                uint64_t sent, int marks)
{
    unsigned int renamed = rename_opened_forks(vol, from, to, cnid, marks);
    dir_cache_rename(vol, from->did, from->name, to->did, to->name, cnid,
                     sent);
    return renamed;
}

/* The hidden names a hide tries before it answers EBUSY, as libfuse's */
#define ML_HIDE_TRIES 10U

static pthread_once_t hidden_once = PTHREAD_ONCE_INIT;
static unsigned int hidden_count;

/*!
 * @brief Start the hidden names' counter at a random value, once a process
 */
static void seed_hidden(void)
{
    unsigned int seed = (unsigned int) getpid() ^ (unsigned int) time(NULL);
    unsigned int drawn;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

    if (fd >= 0) {
        if (read(fd, &drawn, sizeof(drawn)) == (ssize_t) sizeof(drawn)) {
            seed = drawn;
        }

        close(fd);
    }

    hidden_count = seed;
}

/*!
 * @brief Give the next hidden name in a file's folder, in libfuse's form
 *
 * The counter starts at a random value in each process, so a name an earlier
 * process left behind is not met again.
 *
 * @param[in]  t     the file's directory and name
 * @param[in]  cnid  its node ID, or 0
 * @param[out] h     receives the hidden name, in t's directory
 */
static void hidden_name(const struct ml_target *t, unsigned int cnid,
                        struct ml_target *h)
{
    pthread_once(&hidden_once, seed_hidden);
    h->did = t->did;
    snprintf(h->name, sizeof(h->name), ".fuse_hidden%08x%08x", cnid,
             __atomic_add_fetch(&hidden_count, 1, __ATOMIC_RELAXED));
    /* A dot and hexadecimal: every volume's encoding holds it as it is. */
    snprintf(h->afp_name, sizeof(h->afp_name), "%s", h->name);
}

/*!
 * @brief Start a change's tail: nothing to do after the answer
 *
 * @param[out] tail    the tail
 * @param[in]  volume  the change's volume
 */
static void tail_init(struct ml_tail *tail, struct afp_volume *volume)
{
    tail->volume = volume;
    tail->kind = ML_TAIL_NONE;
    tail->holds = 0;
    tail->sent = 0;
    tail->fp = NULL;
}

/*!
 * @brief Send a hidden file's FPDelete before the change lets open_lock go,
 *        its answer taken by the tail after the kernel's
 *
 * On a server that does not run a session's requests in order the change's
 * write hold lasts until that answer, which the tail lets go.
 *
 * @param[in,out] vol   volume of the file
 * @param[in]     h     the hidden file's directory and names
 * @param[out]    tail  receives the delete
 */
static void tail_delete(struct afp_volume *vol, const struct ml_target *h,
                        struct ml_tail *tail)
{
    afpc_point(AFPC_POINT_HIDDEN_DELETE, vol);
    tail->hidden = *h;
    tail->kind = ML_TAIL_DELETE;
    tail->sent = afp_delete_ask(vol, h->did, h->afp_name, &tail->call) == 0;
    tail->holds = tail->sent && !afp_server_runs_requests_in_order(vol->server);
}

/*!
 * @brief Leave a change whose requests met a connection's end to the
 *        connection's-end routine, the change's write hold kept for it
 *
 * @param[out] tail    the tail
 * @param[in]  change  an ML_CHANGE_* kind
 * @param[in]  from    the rename's source, a swap's first name, or NULL
 * @param[in]  to      its destination, the unlinked file, or a swap's second
 *                     name
 * @param[in]  h       the hidden name
 * @param[in]  moved   the source's node ID, or a swap's first's, or 0
 * @param[in]  hidden  the node ID the hide moves, or a swap's second's, or 0
 * @param[in]  hide_rc the hide's result
 */
static void tail_ended(struct ml_tail *tail, unsigned char change,
                       const struct ml_target *from,
                       const struct ml_target *to,
                       const struct ml_target *h, unsigned int moved,
                       unsigned int hidden, int hide_rc)
{
    tail->kind = ML_TAIL_ENDED;
    tail->change = change;
    tail->holds = 1;
    tail->ids[0] = moved;
    tail->ids[1] = hidden;
    tail->hide_rc = hide_rc;

    if (from) {
        tail->from = *from;
    }

    tail->to = *to;
    tail->hidden = *h;
}

/*!
 * @brief Whether a change's requests met a connection's end
 *
 * @param[in] results  the requests' results
 * @param[in] n        how many
 * @returns 1 where the server may have done any of them unanswered
 */
static int change_ended(const int *results, unsigned int n)
{
    int left = 0;
    int unanswered = 0;

    for (unsigned int i = 0; i < n; i++) {
        left |= results[i] != AFP_NEVER_LEFT;
        unanswered |= afpc_dsi_unanswered(results[i]);
    }

    return left && unanswered;
}

/*!
 * @brief Send an FPMoveAndRename of the connection's-end routine, for
 *        afp_send_again()
 *
 * @param[in] volume  volume of the object
 * @param[in] arg     two struct ml_target pointers: the object's name, then
 *                    the name it takes
 * @returns afp_moveandrename()'s result
 */
static int send_move(struct afp_volume *volume, void *arg)
{
    const struct ml_target *const *names = arg;
    return afp_moveandrename(volume, names[0]->did, names[1]->did,
                             names[0]->afp_name, NULL, names[1]->afp_name);
}

/*! @brief The names the connection's-end routine reads, with their answers */
struct read_back_names {
    unsigned int dids[3];
    const char *names[3];
    unsigned int count;
    struct afp_dirent seen[3];
    int results[3];
};

/*!
 * @brief Read the node IDs at a change's names together, for
 *        afp_send_again()
 *
 * @param[in]     volume  volume of the names
 * @param[in,out] arg     the struct read_back_names
 * @returns the first read's result
 */
static int send_reads(struct afp_volume *volume, void *arg)
{
    struct read_back_names *r = arg;
    memset(r->seen, 0, sizeof(r->seen));
    afp_getfiledirparms_all(volume, r->dids, kFPNodeIDBit, kFPNodeIDBit,
                            r->names, r->count, r->seen, r->results);
    return r->results[0];
}

/*!
 * @brief Log a hidden name a change may have left on the server
 *
 * @param[in] vol  the volume
 * @param[in] h    the hidden name and its folder
 */
static void log_hidden_left(const struct afp_volume *vol,
                            const struct ml_target *h)
{
    log_for_client(NULL, AFPFSD, LOG_INFO,
                   "Volume %s: hidden file %s in folder %u may be left on the "
                   "server", vol->volume_name_printable, h->name, h->did);
}

/*!
 * @brief Carry a swap of two names into the open forks and the cache
 *
 * The forks take the moves in their order, through the hidden name, as a
 * fork with no node ID matches by name.
 *
 * @param[in,out] vol   the volume
 * @param[in]     a     the first name, whose object took the second
 * @param[in]     b     the second name, whose object took the first
 * @param[in]     h     the hidden name the first object went through
 * @param[in]     ids   the node IDs at a and b before the moves
 * @param[in]     sent  dir_cache_changes() before the moves were sent
 */
static void swap_done(struct afp_volume *vol, const struct ml_target *a,
                      const struct ml_target *b, const struct ml_target *h,
                      const unsigned int ids[2], uint64_t sent)
{
    const unsigned int dids[2] = { a->did, b->did };
    const char *const names[2] = { a->name, b->name };
    rename_opened_forks(vol, a, h, ids[0], 0);
    rename_opened_forks(vol, b, a, ids[1], 0);
    rename_opened_forks(vol, h, b, ids[0], 0);
    dir_cache_swap(vol, dids, names, ids, sent);
}

/*!
 * @brief Whether a name the connection's-end routine read holds a node ID
 *
 * @param[in] r   the reads
 * @param[in] i   the name's place in them
 * @param[in] id  the node ID
 * @returns 1 where the read found the object with that ID
 */
static int holds_id(const struct read_back_names *r, unsigned int i,
                    unsigned int id)
{
    return r->results[i] == kFPNoErr && id != 0 && r->seen[i].cnid == id;
}

/*!
 * @brief Finish or undo a swap a connection's end left unanswered, from the
 *        node IDs at its names
 *
 * A finished swap takes its success path, the moves found done move back in
 * reverse, and any other state, another session's, is logged.
 *
 * @param[in,out] tail  the swap's tail
 * @param[in]     r     the reads of the second name, the hidden name and the
 *                      first name, in that order
 */
static void swap_read_back(struct ml_tail *tail,
                           const struct read_back_names *r)
{
    struct afp_volume *vol = tail->volume;
    const struct ml_target *back[2];
    int third = holds_id(r, 0, tail->ids[0]);
    int first = holds_id(r, 1, tail->ids[0]);
    int second = holds_id(r, 2, tail->ids[1]);
    int ok = first || (!second && !third);

    if (third && second) {
        swap_done(vol, &tail->from, &tail->to, &tail->hidden, tail->ids,
                  dir_cache_changes(vol));
        return;
    }

    if (first && second) {
        back[0] = &tail->from;
        back[1] = &tail->to;
        ok = afp_send_again(vol, send_move, back) == kFPNoErr;
    }

    if (ok && first) {
        back[0] = &tail->hidden;
        back[1] = &tail->from;
        ok = afp_send_again(vol, send_move, back) == kFPNoErr;
    }

    if (!ok) {
        log_hidden_left(vol, &tail->hidden);
    }

    dir_cache_remove(vol, tail->from.did, tail->from.name);
    dir_cache_remove(vol, tail->to.did, tail->to.name);
}

/*!
 * @brief Find out what the server did of a change a connection's end left
 *        unanswered, and finish or undo it
 *
 * The node IDs come from the server, as the cache holds what the requests left.
 * Lets go the change's write hold of open_lock, which no reconnect step takes.
 *
 * @param[in,out] tail  the change's tail
 */
static void read_back(struct ml_tail *tail)
{
    struct afp_volume *vol = tail->volume;
    struct read_back_names r;
    const struct ml_target *back[2];
    int rename = tail->change == ML_CHANGE_RENAME;
    int hidden;
    int moved = 0;
    int ok = 1;
    r.count = tail->change == ML_CHANGE_UNLINK ? 2 : 3;
    r.dids[0] = tail->to.did;
    r.names[0] = tail->to.afp_name;
    r.dids[1] = tail->hidden.did;
    r.names[1] = tail->hidden.afp_name;
    r.dids[2] = tail->from.did;
    r.names[2] = tail->from.afp_name;
    /* Another thread's reconnect that fails sends no read: unanswered. */
    memset(r.seen, 0, sizeof(r.seen));

    for (unsigned int i = 0; i < 3; i++) {
        r.results[i] = AFP_NEVER_LEFT;
    }

    afpc_point(AFPC_POINT_READ_BACK, vol);
    (void) afp_send_again(vol, send_reads, &r);

    for (unsigned int i = 0; i < r.count; i++) {
        ok &= !afpc_dsi_unanswered(r.results[i]);
    }

    if (!ok) {
        log_hidden_left(vol, &tail->hidden);
        goto done;
    }

    if (tail->change == ML_CHANGE_SWAP) {
        swap_read_back(tail, &r);
        goto done;
    }

    hidden = r.results[1] == kFPNoErr && !r.seen[1].isdir
             && tail->ids[1] != 0 && r.seen[1].cnid == tail->ids[1];

    if (rename) {
        moved = r.results[0] == kFPNoErr && tail->ids[0] != 0
                && r.seen[0].cnid == tail->ids[0];
    }

    if (hidden && (moved || !rename)) {
        uint64_t sent = dir_cache_changes(vol);

        if (rename_done(vol, &tail->to, &tail->hidden, tail->ids[1], sent, 1)
                == 0) {
            fork_hidden_deleted(vol, &tail->hidden, AFP_NEVER_LEFT);
        }

        if (rename) {
            rename_done(vol, &tail->from, &tail->to, tail->ids[0], sent, 0);
        }

        goto done;
    }

    if (moved) {
        back[0] = &tail->to;
        back[1] = &tail->from;
        ok = afp_send_again(vol, send_move, back) == kFPNoErr;
    }

    /* The hidden name is new: a hide not refused moved whatever it holds. */
    if (ok && r.results[1] == kFPNoErr
            && (tail->hide_rc == kFPNoErr
                || afpc_dsi_unanswered(tail->hide_rc))) {
        back[0] = &tail->hidden;
        back[1] = &tail->to;
        ok = afp_send_again(vol, send_move, back) == kFPNoErr;
    }

    if (!ok) {
        log_hidden_left(vol, &tail->hidden);
    }

    dir_cache_remove(vol, tail->to.did, tail->to.name);
    dir_cache_remove(vol, tail->hidden.did, tail->hidden.name);

    if (rename) {
        dir_cache_remove(vol, tail->from.did, tail->from.name);
    }

done:
    pthread_rwlock_unlock(&vol->open_lock); //NOSONAR c:S5489: the change's own write hold: tail_init() alone sets tail->volume
}

/*!
 * @brief Reopen a server copy's destination into its handle, for
 *        afp_send_again(), in the session the copy's fork was given in
 *
 * @param[in]     volume  volume of the file
 * @param[in,out] arg     the copy's struct ml_tail
 * @returns afp_openfork()'s result, or kFPMiscErr in a new session
 */
static int send_reopen(struct afp_volume *volume, void *arg)
{
    struct ml_tail *tail = arg;

    if (afp_server_session_generation(volume->server) != tail->session) {
        return kFPMiscErr;
    }

    return afp_openfork(volume, 0, tail->to.did, tail->fp->fork_access,
                        AFP_COPY_REOPEN_BITMAP, tail->to.afp_name, tail->fp);
}

/*!
 * @brief Close a server copy's old fork and delete its hidden file, after the
 *        caller's answer
 *
 * The close goes before the delete in the old fork's session, as a server may
 * refuse to delete an open file; a new session sends the delete alone.
 *
 * @param[in,out] tail  the copy's tail
 */
static void copy_tail(struct ml_tail *tail)
{
    struct afp_volume *vol = tail->volume;
    int results[2] = { AFP_NEVER_LEFT, AFP_NEVER_LEFT };

    if (afp_server_session_generation(vol->server) == tail->session) {
        afp_closefork_delete(vol, tail->forkid, tail->session,
                             tail->hidden.did, tail->hidden.afp_name,
                             results);
    }

    fork_hidden_deleted(vol, &tail->hidden, results[1]);

    if (tail->holds) {
        pthread_rwlock_unlock(&vol->open_lock); //NOSONAR c:S5489: the change's own write hold: tail_init() alone sets tail->volume
    }
}

/*!
 * @brief Do a change's work after the kernel's answer
 *
 * Every caller of a change's target form makes this call once, after its
 * answer; it lets go any write hold of open_lock the change kept.
 *
 * @param[in,out] tail  the change's tail
 */
void ml_tail_run(struct ml_tail *tail)
{
    struct afp_volume *vol = tail->volume;

    switch (tail->kind) {
    case ML_TAIL_DELETE: {
        int rc = tail->sent ? afp_call_wait(&tail->call) : AFP_NEVER_LEFT;

        if (tail->holds) {
            pthread_rwlock_unlock(&vol->open_lock); //NOSONAR c:S5489: the change's own write hold: tail_init() alone sets tail->volume
        }

        fork_hidden_deleted(vol, &tail->hidden, rc);
        break;
    }

    case ML_TAIL_ENDED:
        read_back(tail);
        break;

    case ML_TAIL_COPY:
        copy_tail(tail);
        break;

    default:
        break;
    }

    tail->kind = ML_TAIL_NONE;
    tail->holds = 0;
}

/*!
 * @brief Copy the source onto the empty destination by FPCopyFile to a
 *        hidden name and FPExchangeFiles of the destination with the copy
 *
 * The destination keeps its node ID. The caller holds open_lock for writing.
 *
 * @param[in]     volume  volume of both files
 * @param[in,out] fp_out  the destination's open data fork, reopened here
 * @param[in]     in      the source's directory and names
 * @param[in]     out     the destination's
 * @param[in]     src     the source's parameters
 * @param[in,out] dst     the destination's parameters, whose mode and time
 *                        the copy takes
 * @param[out]    tail    receives the old fork's close and the hidden
 *                        file's delete
 * @returns the bytes copied, 0 for a copy through the client, or -EIO for
 *          a connection's end or a handle left without a fork
 */
static ssize_t copy_by_exchange(struct afp_volume *volume,
                                struct afp_file_info *fp_out,
                                const struct ml_target *in,
                                const struct ml_target *out,
                                const struct afp_dirent *src,
                                struct afp_dirent *dst, struct ml_tail *tail)
{
    int results[2];
    hidden_name(out, dst->cnid, &tail->hidden);
    tail->fp = fp_out;
    tail->to = *out;
    tail->forkid = __atomic_load_n(&fp_out->forkid, __ATOMIC_RELAXED);
    tail->session = __atomic_load_n(&fp_out->session, __ATOMIC_RELAXED);
    afp_copy_exchange(volume, in->did, in->afp_name, out->did,
                      tail->hidden.afp_name, out->afp_name, results);

    /* The tail deletes the hidden file a copy made or may have made. */
    if (change_ended(results, 2)
            && (results[0] == kFPNoErr || afpc_dsi_unanswered(results[0]))) {
        tail->kind = ML_TAIL_COPY;
        tail->holds = 1;

        /* Before the answer, after which the kernel may release the handle;
         * the tail's later steps name no record. */
        if (afp_send_again(volume, send_reopen, tail) != kFPNoErr
                && afp_server_session_generation(volume->server)
                == tail->session) {
            return copy_lost_fork(volume, fp_out);
        }

        /* The exchange may have given the name the copy. */
        dir_cache_remove(volume, out->did, out->name);
        return -EIO;
    }

    if (results[0] != kFPNoErr) {
        /* A taken name's file the exchange swapped in goes back; where refused,
         * or the exchange unanswered, the fork may be on the hidden name. */
        if (results[0] == kFPObjectExists
                && (afpc_dsi_unanswered(results[1])
                    || (results[1] == kFPNoErr
                        && afp_exchangefiles(volume, out->did, out->did,
                                             tail->hidden.afp_name,
                                             out->afp_name) != kFPNoErr))) {
            log_hidden_left(volume, &tail->hidden);
            close_fork(volume, fp_out, 0);
            return copy_lost_fork(volume, fp_out);
        }

        return 0;
    }

    if (results[1] != kFPNoErr) {
        fork_hidden_deleted(volume, &tail->hidden,
                            afp_delete(volume, tail->hidden.did,
                                       tail->hidden.afp_name));
        return 0;
    }

    /* The set gives the copy the destination's mode and the copy's time,
     * then the reopen gives the handle a fork of it. */
    afp_setfiledirparms_open(volume, out->did, out->afp_name,
                             copy_params(dst, 1), dst, fp_out->fork_access,
                             AFP_COPY_REOPEN_BITMAP, fp_out, results);
    tail->kind = ML_TAIL_COPY;
    dir_cache_remove(volume, out->did, out->name);

    if (results[1] != kFPNoErr) {
        return copy_lost_fork(volume, fp_out);
    }

    if (results[0] != kFPNoErr) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "copy to %s kept the server's mode or date",
                       out->afp_name);
    }

    __atomic_store_n(&fp_out->dirty, 1, __ATOMIC_RELAXED);
    return (ssize_t) src->size;
}

/*!
 * @brief Copy up to len bytes from one open fork to another, moving at most
 *        client_max of them through the client
 *
 * As ml_copy_range_within(), but by exchange, which keeps the destination's
 * node ID, where the server runs requests in order and has FPExchangeFiles.
 *
 * @param[in]     volume      volume of both forks
 * @param[in]     fp_in       the source's open fork
 * @param[in]     off_in      offset in the source
 * @param[in,out] fp_out      the destination's open fork, opened for writing
 * @param[in]     off_out     offset in the destination
 * @param[in]     len         the cap on bytes to copy
 * @param[in]     client_max  the most bytes a copy through the client moves
 * @param[out]    tail        receives the old fork's close and the hidden
 *                            file's delete, for ml_tail_run() after the answer
 * @returns ml_copy_range_within()'s result, or -EIO for another thread's
 *          reconnect that failed
 */
ssize_t ml_copy_range_at(struct afp_volume *volume,
                         struct afp_file_info *fp_in, off_t off_in,
                         struct afp_file_info *fp_out, off_t off_out,
                         size_t len, size_t client_max, struct ml_tail *tail)
{
    tail_init(tail, volume);

    /* The exchange's requests go by the files' names, tied to no fork. */
    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    return copy_range(volume, fp_in, off_in, fp_out, off_out, len, client_max,
                      tail);
}

/*!
 * @brief Give a name's node ID: the cache's, else the server's
 *
 * @param[in] volume  volume of the name
 * @param[in] t       its directory and name
 * @returns the node ID, or 0 where none is known
 */
unsigned int ml_node_id(struct afp_volume *volume, const struct ml_target *t)
{
    unsigned int cnid = dir_cache_node_id(volume, t->did, t->name);
    struct afp_dirent e;

    if (cnid != 0) {
        return cnid;
    }

    memset(&e, 0, sizeof(e));
    return afp_getfiledirparms(volume, t->did, kFPNodeIDBit, kFPNodeIDBit,
                               t->afp_name, &e) == kFPNoErr
           && (e.valid & kFPNodeIDBit) ? e.cnid : 0;
}

/* The most folders a rename's walk climbs to the root */
#define ML_WALK_MAX 1024U

/*!
 * @brief The parent of the folder a cache record of its node ID holds
 *
 * A record that a reply by the folder's own ID stored is keyed by the folder
 * itself: its parent is the one the reply carried.
 *
 * @param[in] node  the folder's node ID
 * @param[in] key   the record's directory, as dir_cache_find_node() gives it
 * @param[in] e     the record's parameters
 * @returns the parent's ID, or 0 where the record does not hold it
 */
static unsigned int record_parent(uint32_t node, unsigned int key,
                                  const struct afp_dirent *e)
{
    if (key != node) {
        return key;
    }

    return (e->valid & kFPParentDirIDBit) ? e->parent_did : 0;
}

/*!
 * @brief Whether a folder is another or lies below it
 *
 * @param[in] vol     the volume
 * @param[in] did     the folder the walk starts from
 * @param[in] folder  the folder sought
 * @returns 1 where folder is did or one of its parents, else 0, or a negative
 *          errno: -ENOENT for a folder gone, -EIO for no root in ML_WALK_MAX
 */
static int folder_within(struct afp_volume *vol, unsigned int did,
                         unsigned int folder)
{
    for (unsigned int steps = 0; did >= AFP_ROOT_DID; steps++) {
        uint32_t parent;
        int ret;

        if (did == folder) {
            return 1;
        }

        if (did == AFP_ROOT_DID) {
            return 0;
        }

        if (steps == ML_WALK_MAX) {
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "rename: no root within %u folders above %u",
                           ML_WALK_MAX, did);
            return -EIO;
        }

        ret = ml_parent_node(vol, did, &parent);

        if (ret != 0) {
            return ret == -ESTALE ? -ENOENT : ret;
        }

        did = parent;
    }

    return 0;
}

/*!
 * @brief Move objects back in sequence after a change met what it did not
 *        expect
 *
 * @param[in,out] vol    the volume
 * @param[in]     moves  the moves back, in their order
 * @param[in]     count  how many
 * @param[in]     h      the hidden name, logged where a move back fails
 * @returns kFPNoErr once all are back, else the failed move's result
 */
static int move_back(struct afp_volume *vol, const struct afp_move *moves,
                     unsigned int count, const struct ml_target *h)
{
    for (unsigned int i = 0; i < count; i++) {
        int rc = afp_moveandrename(vol, moves[i].from_did, moves[i].to_did,
                                   moves[i].from_name, NULL, moves[i].to_name);

        if (rc != kFPNoErr) {
            log_hidden_left(vol, h);
            return rc;
        }
    }

    return kFPNoErr;
}

/*!
 * @brief Forget a change's names in the cache, after an answer that leaves
 *        them uncertain
 *
 * @param[in,out] vol   the volume
 * @param[in]     from  one name
 * @param[in]     to    the other
 */
static void forget_names(struct afp_volume *vol, const struct ml_target *from,
                         const struct ml_target *to)
{
    dir_cache_remove(vol, from->did, from->name);
    dir_cache_remove(vol, to->did, to->name);
}

/*!
 * @brief Rename a file over a file by the hide pair
 *
 * A hidden file no fork holds goes by the tail's delete, one a fork holds at
 * its last close. The caller holds open_lock for writing.
 *
 * @param[in,out] vol       volume of both files
 * @param[in]     from      the source's directory and names
 * @param[in]     to        the destination's
 * @param[in]     moved     the source's node ID, or 0
 * @param[in]     replaced  the destination's node ID, or 0
 * @param[out]    tail      receives the hidden file's delete, or the
 *                          connection's-end routine
 * @returns 0, or a positive errno: EISDIR or ENOTDIR for a folder the hide or
 *          the move met, EBUSY, EIO, or the refused move's
 */
static int rename_over(struct afp_volume *vol, const struct ml_target *from,
                       const struct ml_target *to, unsigned int moved,
                       unsigned int replaced, struct ml_tail *tail)
{
    int in_order = afp_server_runs_requests_in_order(vol->server);

    for (unsigned int i = 0; i < ML_HIDE_TRIES; i++) {
        struct afp_move moves[2];
        struct afp_read reads[2];
        struct afp_dirent seen;
        struct afp_dirent arrived;
        struct ml_target h;
        unsigned int dest = replaced;
        int results[4];
        uint64_t sent;
        int hid;
        hidden_name(to, replaced, &h);
        moves[0] = (struct afp_move) {
            to->did, to->afp_name, to->did, h.afp_name
        };
        moves[1] = (struct afp_move) {
            from->did, from->afp_name, to->did, to->afp_name
        };
        reads[0] = (struct afp_read) {
            h.did, h.afp_name, &seen
        };
        reads[1] = (struct afp_read) {
            to->did, to->afp_name, &arrived
        };
        memset(&seen, 0, sizeof(seen));
        memset(&arrived, 0, sizeof(arrived));
        sent = dir_cache_changes(vol);

        if (in_order) {
            afp_moves_read(vol, moves, 2, reads, 2, results);
        } else {
            /* Each after the answer before it: the reads read the move. */
            afp_moves_read(vol, moves, 1, NULL, 0, results);
            results[1] = results[0];

            if (!afpc_dsi_unanswered(results[0])) {
                afp_moves_read(vol, &moves[1], 1, NULL, 0, &results[1]);
            }

            results[2] = results[3] = results[1];

            if (!afpc_dsi_unanswered(results[1])) {
                afp_moves_read(vol, NULL, 0, reads, 2, &results[2]);
            }
        }

        if (change_ended(results, 4)) {
            tail_ended(tail, ML_CHANGE_RENAME, from, to, &h, moved, replaced,
                       results[0]);
            return EIO;
        }

        hid = results[0] == kFPNoErr;

        /* A folder another client put at either name since the cache's
         * records: back in sequence, the source first. */
        if (hid && ((results[2] == kFPNoErr && seen.isdir)
                    || (results[1] == kFPNoErr && results[3] == kFPNoErr
                        && arrived.isdir))) {
            const struct afp_move back[2] = {
                { to->did, to->afp_name, from->did, from->afp_name },
                { h.did, h.afp_name, to->did, to->afp_name },
            };
            int moved_back = results[1] == kFPNoErr
                             ? move_back(vol, back, 2, &h)
                             : move_back(vol, &back[1], 1, &h);
            forget_names(vol, from, to);
            return moved_back ? EIO : seen.isdir ? EISDIR : ENOTDIR;
        }

        /* Another file there is the change's destination. */
        if (hid && results[2] == kFPNoErr && (seen.valid & kFPNodeIDBit)) {
            dest = seen.cnid;
        }

        if (results[1] == kFPNoErr) {
            /* The cache carries the source alone: a removal the hide stamped
             * would refuse its carry, and the hidden name needs no record. */
            unsigned int marked = hid
                                  ? rename_opened_forks(vol, to, &h, dest, 1)
                                  : 0;
            rename_done(vol, from, to, moved, sent, 0);

            if (hid && marked == 0) {
                tail_delete(vol, &h, tail);
            }

            return 0;
        }

        if (hid) {
            /* A refused move: the hidden file goes back. */
            const struct afp_move back = {
                h.did, h.afp_name, to->did, to->afp_name
            };

            if (move_back(vol, &back, 1, &h) != 0) {
                /* Its forks follow it, unmarked: the source stayed. */
                rename_done(vol, to, &h, dest, sent, 0);
                dir_cache_remove(vol, from->did, from->name);
                return EIO;
            }

            forget_names(vol, from, to);
            return move_errno(results[1]);
        }

        /* A taken hidden name meets the move at the taken name too. */
        if (results[0] == kFPObjectExists && results[1] == kFPObjectExists) {
            continue;
        }

        forget_names(vol, from, to);
        /* With no destination the move's answer stands. */
        return move_errno(results[0] == kFPObjectNotFound ? results[1]
                          : results[0]);
    }

    forget_names(vol, from, to);
    return EBUSY;
}

/*!
 * @brief Rename a file over a file whose cached attributes allow the hide
 *        pair
 *
 * afpd tests delete-inhibit at the hidden name's delete, not at the move,
 * and rename-inhibit refuses the hide, so neither is sent.
 *
 * @param[in,out] vol    volume of both files
 * @param[in]     from   the source's directory and names
 * @param[in]     to     the destination's
 * @param[in]     moved  the source's node ID, or 0
 * @param[in]     dst    the destination's cached parameters
 * @param[out]    tail   as rename_over() fills it
 * @returns 0, or a positive errno: EPERM for delete-inhibit, EACCES for
 *          rename-inhibit, else rename_over()'s
 */
static int over_file(struct afp_volume *vol, const struct ml_target *from,
                     const struct ml_target *to, unsigned int moved,
                     const struct afp_dirent *dst, struct ml_tail *tail)
{
    if (dst->attributes & kFPDeleteInhibitBit) {
        return EPERM;
    }

    if (dst->attributes & kFPRenameInhibitBit) {
        return EACCES;
    }

    return rename_over(vol, from, to, moved, dst->cnid, tail);
}

/*!
 * @brief Replace an empty folder with a folder by the hide pair and a delete
 *
 * The delete is the emptiness test. The caller has walked the new parent's
 * folders and holds open_lock for writing.
 *
 * @param[in,out] vol       volume of both folders
 * @param[in]     from      the source's directory and names
 * @param[in]     to        the destination's
 * @param[in]     moved     the node ID the cache held at the source's name
 * @param[in]     replaced  the destination's node ID, or 0
 * @param[out]    tail      receives the connection's-end routine
 * @returns 0, or a positive errno: ENOTEMPTY for a destination with entries,
 *          EBUSY, EIO, or the refused move's or delete's
 */
static int replace_folder(struct afp_volume *vol, const struct ml_target *from,
                          const struct ml_target *to, unsigned int moved,
                          unsigned int replaced, struct ml_tail *tail)
{
    int in_order = afp_server_runs_requests_in_order(vol->server);

    /* The source's own folder holds it. */
    if (from->did == replaced) {
        return ENOTEMPTY;
    }

    for (unsigned int i = 0; i < ML_HIDE_TRIES; i++) {
        struct afp_move moves[2];
        struct ml_target h;
        int results[2];
        uint64_t sent;
        int ret;
        hidden_name(to, replaced, &h);
        moves[0] = (struct afp_move) {
            to->did, to->afp_name, h.did, h.afp_name
        };
        moves[1] = (struct afp_move) {
            from->did, from->afp_name, to->did, to->afp_name
        };
        sent = dir_cache_changes(vol);

        if (in_order) {
            afp_moves_read(vol, moves, 2, NULL, 0, results);
        } else {
            afp_moves_read(vol, moves, 1, NULL, 0, results);
            results[1] = results[0];

            if (!afpc_dsi_unanswered(results[0])) {
                afp_moves_read(vol, &moves[1], 1, NULL, 0, &results[1]);
            }
        }

        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "ml_rename: replace, hide rc=%d move rc=%d", results[0],
                       results[1]);

        if (change_ended(results, 2)) {
            tail_ended(tail, ML_CHANGE_RENAME, from, to, &h, moved, replaced,
                       results[0]);
            return EIO;
        }

        if (results[0] == kFPNoErr) {
            /* Back in sequence, the source first where both moved. */
            const struct afp_move back[2] = {
                { to->did, to->afp_name, from->did, from->afp_name },
                { h.did, h.afp_name, to->did, to->afp_name },
            };
            int both = results[1] == kFPNoErr;
            int refused;

            if (both) {
                int rc = afp_delete(vol, h.did, h.afp_name);

                if (afpc_dsi_unanswered(rc)) {
                    rc = afp_send_again(vol, send_delete, &h);
                }

                /* kFPObjectNotFound: a re-sent delete found the first done */
                if (rc == kFPNoErr || rc == kFPObjectNotFound) {
                    rename_done(vol, from, to, moved, sent, 0);
                    fork_hidden_deleted(vol, &h, rc);
                    return 0;
                }

                refused = delete_errno(rc);
            } else {
                refused = move_errno(results[1]);
            }

            ret = both ? move_back(vol, back, 2, &h)
                  : move_back(vol, &back[1], 1, &h);

            if (afpc_dsi_unanswered(ret)) {
                tail_ended(tail, ML_CHANGE_RENAME, from, to, &h, moved,
                           replaced, results[0]);
                return EIO;
            }

            forget_names(vol, from, to);
            return ret ? EIO : refused;
        }

        /* The move found the name free: a plain move. */
        if (results[1] == kFPNoErr) {
            rename_done(vol, from, to, moved, sent, 0);
            return 0;
        }

        /* A taken hidden name meets the move at the taken name too. */
        if (results[0] == kFPObjectExists && results[1] == kFPObjectExists) {
            continue;
        }

        forget_names(vol, from, to);
        /* With no destination the move's answer stands. */
        return move_errno(results[0] == kFPObjectNotFound ? results[1]
                          : results[0]);
    }

    forget_names(vol, from, to);
    return EBUSY;
}

/*!
 * @brief Go on with a move to a name the cache held free that met an object
 *
 * Where nothing holds the name the server refused it, as Netatalk answers
 * kFPObjectExists for a vetoed name. The caller holds open_lock for writing.
 *
 * @param[in,out] vol    volume of both objects
 * @param[in]     from   the source's directory and names
 * @param[in]     to     the name it was to take
 * @param[in]     moved  the node ID the cache held at the source's name
 * @param[out]    tail   as rename_over() fills it
 * @returns 0, or a positive errno: EINVAL for a refused name or a move into
 *          itself, EISDIR or ENOTDIR where the kinds differ, else the change's
 */
static int rename_met(struct afp_volume *vol, const struct ml_target *from,
                      const struct ml_target *to, unsigned int moved,
                      struct ml_tail *tail)
{
    struct afp_dirent dst;
    struct afp_dirent src;
    int ret;
    memset(&dst, 0, sizeof(dst));
    memset(&src, 0, sizeof(src));
    ret = read_entry(vol, to, ML_ENTRY_FRESH, &dst);

    if (ret == -ENOENT) {
        return EINVAL;
    }

    ret = ret ? ret : read_entry(vol, from, ML_ENTRY_CACHED, &src);

    if (ret != 0) {
        return -ret;
    }

    if (!src.isdir != !dst.isdir) {
        return src.isdir ? ENOTDIR : EISDIR;
    }

    if (src.valid & kFPNodeIDBit) {
        moved = src.cnid;
    }

    if (!dst.isdir) {
        return over_file(vol, from, to, moved, &dst, tail);
    }

    /* A move the server would refuse sends nothing. */
    ret = folder_within(vol, to->did, src.cnid);

    if (ret != 0) {
        return ret == 1 ? EINVAL : -ret;
    }

    return replace_folder(vol, from, to, moved, dst.cnid, tail);
}

/*!
 * @brief Move a file the mount holds open to a hidden name, for its unlink
 *
 * A hide that marked no fork, the last closed since the test, deletes the
 * hidden file by the tail. The caller holds open_lock for writing.
 *
 * @param[in,out] vol   volume of the file
 * @param[in]     t     the file's directory and names
 * @param[in]     cnid  its node ID, or 0
 * @param[out]    tail  receives the hidden file's delete, or the
 *                      connection's-end routine
 * @returns 0, or a positive errno: EPERM for a locked file, EISDIR for a
 *          folder the hide met, EBUSY, EIO, or delete_errno()'s
 */
static int unlink_hide(struct afp_volume *vol, const struct ml_target *t,
                       unsigned int cnid, struct ml_tail *tail)
{
    int in_order = afp_server_runs_requests_in_order(vol->server);

    for (unsigned int i = 0; i < ML_HIDE_TRIES; i++) {
        struct afp_dirent seen;
        struct afp_move move;
        struct afp_read hidden_read;
        struct ml_target h;
        int results[2];
        uint64_t sent;
        int locked;
        hidden_name(t, cnid, &h);
        move = (struct afp_move) {
            t->did, t->afp_name, h.did, h.afp_name
        };
        hidden_read = (struct afp_read) {
            h.did, h.afp_name, &seen
        };
        memset(&seen, 0, sizeof(seen));
        sent = dir_cache_changes(vol);

        if (in_order) {
            afp_moves_read(vol, &move, 1, &hidden_read, 1, results);
        } else {
            /* After the move's answer, the read reads the move. */
            afp_moves_read(vol, &move, 1, NULL, 0, results);
            results[1] = results[0];

            if (!afpc_dsi_unanswered(results[0])) {
                afp_moves_read(vol, NULL, 0, &hidden_read, 1, &results[1]);
            }
        }

        if (change_ended(results, 2)) {
            tail_ended(tail, ML_CHANGE_UNLINK, NULL, t, &h, 0, cnid,
                       results[0]);
            return EIO;
        }

        /* A taken hidden name: the next */
        if (results[0] == kFPObjectExists) {
            continue;
        }

        if (results[0] != kFPNoErr) {
            dir_cache_remove(vol, t->did, t->name);
            return delete_errno(results[0]);
        }

        locked = (seen.attributes & kFPDeleteInhibitBit) != 0;

        /* Another object than the open one, or a delete-inhibited file:
         * back, and the unlink answers as an FPDelete of the name would. */
        if (results[1] == kFPNoErr
                && (seen.isdir || locked
                    || (cnid != 0 && (seen.valid & kFPNodeIDBit)
                        && seen.cnid != cnid))) {
            const struct afp_move back = {
                h.did, h.afp_name, t->did, t->afp_name
            };
            int ret = move_back(vol, &back, 1, &h);

            if (ret == 0 && !seen.isdir && !locked) {
                return -delete_target(vol, t);
            }

            dir_cache_remove(vol, t->did, t->name);
            return ret ? EIO : seen.isdir ? EISDIR : EPERM;
        }

        if (rename_done(vol, t, &h, cnid, sent, 1) == 0) {
            tail_delete(vol, &h, tail);
        }

        return 0;
    }

    return EBUSY;
}

/*!
 * @brief Delete a file, or hide it where the mount holds it open
 *
 * open_lock is held for writing from the open forks' test past the last send:
 * every open is listed before the test or reaches the server after the change.
 *
 * @param[in]  vol   volume of the file
 * @param[in]  t     the file's directory and name
 * @param[out] tail  receives the work after the answer, which the caller
 *                   does with ml_tail_run()
 * @returns 0, or a negative errno, as ml_unlink(); -EPERM for an open file
 *          that inhibits its delete or its rename, or -EBUSY
 */
int ml_unlink_at(struct afp_volume *vol, const struct ml_target *t,
                 struct ml_tail *tail)
{
    struct afp_dirent e;
    unsigned int cnid;
    int ret;
    int rc;
    tail_init(tail, vol);

    if (volume_is_readonly(vol)) {
        return -EROFS;
    }

    ret = ll_wait_out_reconnect(vol);
    ret = ret ? ret : unlinked_file(vol, t, &e);

    if (ret) {
        return ret;
    }

    cnid = (e.valid & kFPNodeIDBit) ? e.cnid : 0;
    afpc_point(AFPC_POINT_RENAME_LOCK, vol);
    pthread_rwlock_wrlock(&vol->open_lock);

    if (fork_of_file(vol, cnid, t)) {
        /* A protected file is never left hidden. */
        if (e.attributes & (kFPDeleteInhibitBit | kFPRenameInhibitBit)) {
            pthread_rwlock_unlock(&vol->open_lock);
            return -EPERM;
        }

        afpc_point(AFPC_POINT_HIDE_TESTED, vol);
        ret = -unlink_hide(vol, t, cnid, tail);

        if (!tail->holds) {
            pthread_rwlock_unlock(&vol->open_lock);
        }

        return ret;
    }

    rc = delete_under_hold(vol, t->did, t->afp_name);
    /* As delete_target(), whatever the answer */
    dir_cache_remove(vol, t->did, t->name);
    return -delete_errno(rc);
}

/*!
 * @brief Rename or move a file or folder with FPMoveAndRename, for rename(2)
 *
 * A file destination is replaced; a rename done moves the entry and forks,
 * any other answer forgets the names.
 *
 * @param[in]  vol     volume of both objects
 * @param[in]  source  the object's directory and name
 * @param[in]  dest    the directory and name it takes
 * @param[in]  flags   ML_RENAME_EXCL to refuse a taken name, ML_RENAME_REPLACE
 *                     to replace an empty folder, 0 for afpsld's move into one
 * @param[out] tail    receives the work after the answer, which the caller
 *                     does with ml_tail_run()
 * @returns 0, or a negative errno, rename(2)'s but -EACCES for a read-only
 *          volume, and -EPERM or -EACCES for an inhibiting destination
 */
int ml_rename_flags_at(struct afp_volume *vol, const struct ml_target *source,
                       const struct ml_target *dest, unsigned int flags,
                       struct ml_tail *tail)
{
    int excl = (flags & ML_RENAME_EXCL) != 0;
    int ret, rc;
    int dst_ret;
    int replace;
    /* The folder a move into a directory takes the object to, or 0 */
    unsigned int into = 0;
    /* The node ID the cache holds at the source's name, or 0 */
    unsigned int moved = 0;
    /* The count of changes before the move was sent */
    uint64_t sent;
    struct afp_dirent dst_info;
    struct ml_target from = *source;
    struct ml_target to = *dest;
    tail_init(tail, vol);

    if (volume_is_readonly(vol)) {
        return -EACCES;
    }

    if (ll_wait_out_reconnect(vol) != 0 || behind_drain_name(vol, &from) != 0
            || behind_drain_name(vol, &to) != 0) {
        return -EIO;
    }

    memset(&dst_info, 0, sizeof(dst_info));
    /* The destination from the cache; an exclusive rename's move finds out
     * itself. */
    dst_ret = excl ? -ENOENT : read_entry(vol, &to, ML_ENTRY_CACHED,
                                          &dst_info);

    /* Another session may have taken the folder away. */
    if (dst_ret == 0 && dst_info.isdir) {
        dst_ret = read_entry(vol, &to, ML_ENTRY_FRESH, &dst_info);
    }

    replace = (flags & ML_RENAME_REPLACE) && dst_ret == 0 && dst_info.isdir;

    /* A move the server would refuse sends nothing. */
    if (replace) {
        struct afp_dirent src_info;
        memset(&src_info, 0, sizeof(src_info));
        ret = read_entry(vol, &from, ML_ENTRY_CACHED, &src_info);

        if (ret == 0 && !src_info.isdir) {
            ret = -EISDIR;
        } else if (ret == 0) {
            ret = folder_within(vol, to.did, src_info.cnid);
            ret = ret == 1 ? -EINVAL : ret;
        }

        if (ret < 0) {
            return ret;
        }
    }

    /* A folder over a file: the hide would move it onto the file's name. */
    if (dst_ret == 0 && !dst_info.isdir) {
        struct afp_dirent src_info;
        memset(&src_info, 0, sizeof(src_info));
        ret = read_entry(vol, &from, ML_ENTRY_CACHED, &src_info);

        if (ret == 0 && src_info.isdir) {
            ret = -ENOTDIR;
        }

        if (ret < 0) {
            return ret;
        }
    }

    /* After the source's reads, which put a record a miss lacked */
    moved = dir_cache_node_id(vol, from.did, from.name);

    /* The destination's name holds the source itself, as another case of its
     * name does on a volume that folds case: the move alone renames it. */
    if (dst_ret == 0 && moved != 0 && dst_info.cnid == moved) {
        replace = 0;
        dst_ret = -ENOENT;
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "ml_rename: from dirid=%u name=%s  to dirid=%u name=%s "
                   "dst=%d dst_isdir=%u", from.did, from.afp_name, to.did,
                   to.afp_name, dst_ret, dst_info.isdir);
    /* Held to the forks' walk: an open before it has listed its fork, and
     * one after sees the new names. */
    afpc_point(AFPC_POINT_RENAME_LOCK, vol);
    pthread_rwlock_wrlock(&vol->open_lock);
    sent = dir_cache_changes(vol);

    if (replace) {
        ret = replace_folder(vol, &from, &to, moved, dst_info.cnid, tail);
        goto done;
    }

    if (dst_ret == 0 && !dst_info.isdir) {
        ret = over_file(vol, &from, &to, moved, &dst_info, tail);
        goto done;
    }

    if (dst_ret == 0) {
        /* Into the directory, under the source's own name */
        into = dst_info.cnid;
        rc = afp_moveandrename(vol, from.did, to.did, from.afp_name,
                               to.afp_name, from.afp_name);
    } else {
        rc = afp_moveandrename(vol, from.did, to.did, from.afp_name, NULL,
                               to.afp_name);
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "ml_rename: afp_moveandrename rc=%d", rc);
    ret = move_errno(rc);

    if (rc == kFPObjectExists && excl) {
        ret = EEXIST;
    } else if (rc == kFPObjectExists) {
        /* The name inside the folder refused the move into it, so that name
         * goes and the move may go over the folder. */
        if (into) {
            dir_cache_remove(vol, into, from.name);
        }

        ret = rename_met(vol, &from, &to, moved, tail);
        goto done;
    }

    if (ret == 0 && !into) {
        rename_done(vol, &from, &to, moved, sent, 0);
        goto done;
    }

    /* The folder's ID is the cache's and may be stale, so the cache forgets
     * the names; the forks take the ID, which the copy offload checks. */
    if (ret == 0) {
        struct ml_target inside = from;
        inside.did = into;
        rename_opened_forks(vol, &from, &inside, moved, 0);
    }

    forget_names(vol, &from, &to);

    if (into) {
        dir_cache_remove(vol, into, from.name);
    }

done:

    /* A tail that keeps the hold lets it go after the answer. */
    if (!tail->holds) {
        pthread_rwlock_unlock(&vol->open_lock);
    }

    return -ret;
}

/*!
 * @brief Rename or move a file or folder with FPMoveAndRename
 *
 * @param[in] vol        volume of both paths
 * @param[in] path_from  UTF-8 path of the object
 * @param[in] path_to    UTF-8 path it takes
 * @returns 0, or a negative errno, as ml_rename_flags_at()
 */
int ml_rename(struct afp_volume * vol,
              const char *path_from, const char *path_to)
{
    struct ml_target from;
    struct ml_target to;
    struct ml_tail tail;
    int ret;

    if (volume_is_readonly(vol)) {
        return -EACCES;
    }

    ret = ml_resolve(vol, path_from, &from);

    if (ret < 0) {
        return ret;
    }

    ret = ml_resolve(vol, path_to, &to);

    if (ret < 0) {
        return ret;
    }

    ret = ml_rename_flags_at(vol, &from, &to, 0, &tail);
    ml_tail_run(&tail);
    return ret;
}

/*!
 * @brief Make a swap's three moves through a hidden name, and undo in reverse
 *        every move done where one is refused
 *
 * Each move takes the name the one before it frees. The caller holds
 * open_lock for writing.
 *
 * @param[in,out] vol   volume of both objects
 * @param[in]     a     the first object's directory and names
 * @param[in]     b     the second's
 * @param[in]     ids   their node IDs
 * @param[out]    tail  receives the connection's-end routine
 * @returns 0, or a positive errno: EBUSY, EIO, or move_errno()'s for the first
 *          move refused
 */
static int swap_moves(struct afp_volume *vol, const struct ml_target *a,
                      const struct ml_target *b, const unsigned int ids[2],
                      struct ml_tail *tail)
{
    int in_order = afp_server_runs_requests_in_order(vol->server);

    for (unsigned int i = 0; i < ML_HIDE_TRIES; i++) {
        int results[3] = { AFP_NEVER_LEFT, AFP_NEVER_LEFT, AFP_NEVER_LEFT };
        struct afp_move moves[3];
        struct afp_move back[3];
        unsigned int refused = 3;
        unsigned int asked = 3;
        unsigned int undo = 0;
        struct ml_target h;
        uint64_t sent;
        hidden_name(a, ids[0], &h);
        moves[0] = (struct afp_move) {
            a->did, a->afp_name, h.did, h.afp_name
        };
        moves[1] = (struct afp_move) {
            b->did, b->afp_name, a->did, a->afp_name
        };
        moves[2] = (struct afp_move) {
            h.did, h.afp_name, b->did, b->afp_name
        };
        sent = dir_cache_changes(vol);

        if (in_order) {
            afp_moves_read(vol, moves, 3, NULL, 0, results);
        } else {
            for (asked = 0; asked < 3
                    && (asked == 0 || results[asked - 1] == kFPNoErr);
                    asked++) {
                afp_moves_read(vol, &moves[asked], 1, NULL, 0,
                               &results[asked]);
            }
        }

        if (change_ended(results, asked)) {
            tail_ended(tail, ML_CHANGE_SWAP, a, b, &h, ids[0], ids[1],
                       results[0]);
            return EIO;
        }

        for (unsigned int m = 3; m-- > 0;) {
            if (results[m] != kFPNoErr) {
                refused = m;
            }
        }

        if (refused == 3) {
            swap_done(vol, a, b, &h, ids, sent);
            return 0;
        }

        /* Pipelined moves can see a later one done after one refused. */
        for (unsigned int m = 3; m-- > 0;) {
            if (results[m] == kFPNoErr) {
                back[undo].from_did = moves[m].to_did;
                back[undo].from_name = moves[m].to_name;
                back[undo].to_did = moves[m].from_did;
                back[undo].to_name = moves[m].from_name;
                undo++;
            }
        }

        if (undo > 0) {
            forget_names(vol, a, b);

            if (move_back(vol, back, undo, &h) != 0) {
                return EIO;
            }
        }

        if (results[0] != kFPObjectExists) {
            return move_errno(results[refused]);
        }
    }

    return EBUSY;
}

/*!
 * @brief Swap two objects' names, for macOS's RENAME_SWAP, by three
 *        FPMoveAndRename through a hidden name
 *
 * Each object keeps its node ID under the other's name, as the kernel swaps
 * the two inodes' names.
 *
 * @param[in]  vol   volume of both objects
 * @param[in]  a     the first object's directory and names
 * @param[in]  b     the second's
 * @param[out] tail  receives the connection's-end routine, which the caller
 *                   runs with ml_tail_run() after its answer
 * @returns 0, or a negative errno: -EACCES for a read-only volume, -ENOENT
 *          for a name with no object, else swap_moves()'s
 */
int ml_swap_at(struct afp_volume *vol, const struct ml_target *a,
               const struct ml_target *b, struct ml_tail *tail)
{
    unsigned int ids[2];
    int ret;
    tail_init(tail, vol);

    if (volume_is_readonly(vol)) {
        return -EACCES;
    }

    if (ll_wait_out_reconnect(vol) != 0 || behind_drain_name(vol, a) != 0
            || behind_drain_name(vol, b) != 0) {
        return -EIO;
    }

    /* Held to the forks' walk, as a rename's */
    pthread_rwlock_wrlock(&vol->open_lock);
    ids[0] = ml_node_id(vol, a);
    ids[1] = ids[0] ? ml_node_id(vol, b) : 0;
    ret = ids[1] ? swap_moves(vol, a, b, ids, tail) : ENOENT;

    if (!tail->holds) {
        pthread_rwlock_unlock(&vol->open_lock);
    }

    return -ret;
}

/*!
 * @brief Arm a sent ask's finish, or none for a caller that waits
 *
 * @param[in,out] a       the ask, sent
 * @param[in]     finish  the caller's finish, or NULL
 * @param[in]     owner   its argument
 * @returns ML_ASK_ARMED once the finish is armed or has run, else
 *          ML_ASK_SENT: no finish, or one the connection refused
 */
static int ask_arm(struct ml_ask *a, void (*finish)(void *owner),
                   void *owner)
{
    return finish && afp_call_arm_finish(&a->call, finish, owner) == 0
           ? ML_ASK_ARMED : ML_ASK_SENT;
}

/*!
 * @brief Ask for a volume's size and free space with FPGetVolParms, into the
 *        ask's record
 *
 * @param[in]     vol     the volume
 * @param[out]    a       the ask, in the caller's record
 * @param[in]     finish  the caller's finish, or NULL to wait
 * @param[in]     owner   its argument
 * @returns ML_ASK_ARMED or ML_ASK_SENT, or -EIO for a reconnect waited out
 *          that failed or a send that failed
 */
int ml_statfs_ask(struct afp_volume *vol, struct ml_ask *a,
                  void (*finish)(void *owner), void *owner)
{
    unsigned short flags = vol->server->using_version->av_number < 30
                           ? kFPVolBytesFreeBit | kFPVolBytesTotalBit
                           : kFPVolExtBytesFreeBit | kFPVolExtBytesTotalBit
                           | kFPVolBlockSizeBit;
    a->volume = vol;

    if (ll_wait_out_reconnect(vol) != 0
            || afp_getvolparms_ask(vol, flags, &a->call, &a->vp) != 0) {
        return -EIO;
    }

    return ask_arm(a, finish, owner);
}

/*!
 * @brief Answer a statfs from its ask's reply
 *
 * @param[in,out] a     the ask, done
 * @param[out]    stat  receives the figures
 * @returns 0, or -EIO for an error answer or a request without one
 */
int ml_statfs_answer(struct ml_ask *a, struct statvfs *stat)
{
    const struct statvfs *v = &a->vp.stat;
    memset(stat, 0, sizeof(*stat));

    if (afp_call_wait(&a->call) != kFPNoErr) {
        return -EIO;
    }

    stat->f_blocks = v->f_blocks;
    stat->f_bfree = v->f_bfree;
    stat->f_bsize = v->f_bsize;
    stat->f_frsize = v->f_frsize;
    stat->f_bavail = v->f_bfree;
    stat->f_namemax = 255;
    return 0;
}

/*!
 * @brief Read a volume's size and free space for statfs(2)
 *
 * @param[in]  vol   the volume
 * @param[in]  path  unused
 * @param[out] stat  receives the figures
 * @returns 0, or -EIO for an error answer, a request without one, or a
 *          failed reconnect waited out
 */
int ml_statfs(struct afp_volume * vol, const char *path _U_,
              struct statvfs *stat)
{
    struct ml_ask a;
    int ret = ml_statfs_ask(vol, &a, NULL, NULL);

    if (ret < 0) {
        memset(stat, 0, sizeof(*stat));
        return ret;
    }

    return ml_statfs_answer(&a, stat);
}

/*!
 * @brief Read a name's record from the cache alone
 *
 * Holds nothing while a write behind is taken, so the request goes to its
 * worker, whose read lands a file's writes first or shows them in its length.
 *
 * @param[in]  volume  the volume
 * @param[in]  t       the name's folder and names
 * @param[out] e       receives the record
 * @returns 0 with the record, -ENOENT for a name known to hold nothing, or 1
 *          where the server must answer
 */
int ml_entry_cached(struct afp_volume *volume, const struct ml_target *t,
                    struct afp_dirent *e)
{
    memset(e, 0, sizeof(*e));
    return rings_behind_taken(volume->server) > 0 ? 1
           : cached_entry(volume, t, ML_ENTRY_CACHED, e, NULL);
}

/*!
 * @brief Ask for a name's record with FPGetFileDirParms, by its folder's ID
 *        and the name, its finish the caller's
 *
 * A lookup's folder is a folder by the kernels' own rule, so its number is
 * its directory ID: no record of the folder's and no fallback.
 *
 * @param[in]  volume  the volume
 * @param[in]  t       the name's folder and names
 * @param[out] a       the ask, in the caller's record
 * @param[in]  finish  the caller's finish, or NULL to wait
 * @param[in]  owner   its argument
 * @returns ML_ASK_ARMED, ML_ASK_SENT or ML_ASK_ANSWERED, or -EIO for a
 *          reconnect waited out that failed or a send that failed
 */
int ml_entry_ask(struct afp_volume *volume, const struct ml_target *t,
                 struct ml_ask *a, void (*finish)(void *owner), void *owner)
{
    unsigned int filebitmap, dirbitmap;
    a->volume = volume;
    a->t = *t;
    a->answered = 0;
    memset(&a->e, 0, sizeof(a->e));

    if (rings_behind_taken(volume->server) > 0) {
        a->answered = 1;
        a->result = ml_lookup_at(volume, t, &a->e);
        return ML_ASK_ANSWERED;
    }

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    a->sent = dir_cache_changes(volume);

    if (afp_getfiledirparms_ask(volume, t->did, filebitmap, dirbitmap,
                                t->afp_name, &a->call, &a->e) != 0) {
        return -EIO;
    }

    return ask_arm(a, finish, owner);
}

/*!
 * @brief Take a name's record from its ask's reply, into the cache as a
 *        fetch stores it
 *
 * A folder that is gone is "gone", not the name's absence, which stays
 * unstored under its ID.
 *
 * @param[in,out] a  the ask, done or answered
 * @param[out]    e  receives the record
 * @returns 0 with the record, -ENOENT for no object at the name, -ESTALE for
 *          a folder that is gone, or another negative errno
 */
int ml_entry_answer(struct ml_ask *a, struct afp_dirent *e)
{
    int rc;

    if (a->answered) {
        *e = a->e;
        return a->result;
    }

    rc = afp_call_wait(&a->call);
    *e = a->e;
    return dir_cache_fetched(a->volume, a->t.did, a->t.name, e, a->sent,
                             rc == kFPDirNotFound ? -ESTALE
                             : ll_entry_errno(rc));
}

/* Extended Attributes (AFP 3.2+) */

/*!
 * @brief Check a set's create or replace flag against the attribute's state
 *
 * @param[in] flags       the set's flags
 * @param[in] exists_ret  the attribute's read: its length, -EFBIG for one past
 *                        INT_MAX bytes, -ENOATTR for none, or another error
 * @returns 0, -EINVAL for both flags, -EEXIST or -ENOATTR where the flags
 *          refuse the set, or the read's other error
 */
static int validate_special_xattr_flags(int flags, int exists_ret)
{
    int exists;

    if ((flags & kXAttrCreate) && (flags & kXAttrReplace)) {
        return -EINVAL;
    }

    if (exists_ret < 0 && exists_ret != -ENOATTR && exists_ret != -EFBIG) {
        return exists_ret;
    }

    exists = exists_ret >= 0 || exists_ret == -EFBIG;

    if ((flags & kXAttrCreate) && exists) {
        return -EEXIST;
    }

    if ((flags & kXAttrReplace) && !exists) {
        return -ENOATTR;
    }

    return 0;
}

/*!
 * @brief Check that a set's flags are kXAttrCreate, kXAttrReplace or neither
 *
 * @param[in] flags  the flags
 * @returns 0, or -EINVAL
 */
static int validate_xattr_flags(int flags)
{
    const int supported = kXAttrCreate | kXAttrReplace;

    if ((flags & ~supported) != 0
            || (flags & kXAttrCreate && flags & kXAttrReplace)) {
        return -EINVAL;
    }

    return 0;
}

/*!
 * @brief Add a name to a listxattr(2) list, under user. off macOS
 *
 * Without a list or a size, the name is only counted.
 *
 * @param[out]    list  the list
 * @param[in]     size  capacity of list
 * @param[in,out] used  the list's length, grown by the name's
 * @param[in]     name  the AFP name
 * @returns 0, -ENAMETOOLONG for a name past AFP_XATTR_NAME_MAX, -EOVERFLOW
 *          for a length past SIZE_MAX, or -ERANGE for a list too small
 */
static int append_listed_xattr_name(char *list, size_t size, size_t *used,
                                    const char *name)
{
    size_t namelen = strnlen(name, AFP_XATTR_NAME_MAX + 1U);
#ifdef __APPLE__
    size_t output_namelen = namelen;
#else
    size_t output_namelen = namelen + sizeof("user.") - 1U;
#endif

    if (namelen > AFP_XATTR_NAME_MAX) {
        return -ENAMETOOLONG;
    }

    if (output_namelen > SIZE_MAX - 1U
            || *used > SIZE_MAX - output_namelen - 1U) {
        return -EOVERFLOW;
    }

    if (list && size > 0) {
        if (*used + output_namelen + 1U > size) {
            return -ERANGE;
        }

#ifdef __APPLE__
        memcpy(list + *used, name, namelen + 1U);
#else
        memcpy(list + *used, "user.", sizeof("user.") - 1U);
        memcpy(list + *used + sizeof("user.") - 1U, name, namelen + 1U);
#endif
    }

    *used += output_namelen + 1U;
    return 0;
}

/*!
 * @brief Read the record of a resolved file's resource fork
 *
 * The cache answers a length question for a file it shows without a fork;
 * a held fork, a read, and a check before a change ask the server.
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[in]  node    the node ID the file must hold, or 0
 * @param[in]  fresh   1 to ask the server
 * @param[out] e       receives the record
 * @returns 0, -ENOATTR for an empty fork, -ENOENT for another object at the
 *          address, or a negative errno
 */
static int resource_fork_entry(struct afp_volume *volume,
                               const struct ml_target *t, uint32_t node,
                               int fresh, struct afp_dirent *e)
{
    int ret;
    memset(e, 0, sizeof(*e));
    ret = read_entry(volume, t, fresh ? ML_ENTRY_FRESH : ML_ENTRY_FORK, e);

    if (ret == 0 && node && e->cnid && e->cnid != node) {
        return -ENOENT;
    }

    return ret == 0 && e->resourcesize == 0 ? -ENOATTR : ret;
}

static int ml_getresourcefork_at(struct afp_volume *volume,
                                 const struct ml_target *t, uint32_t node,
                                 void *value, size_t size, off_t position);
static int ml_setresourcefork_flags_at(struct afp_volume *volume,
                                       const struct ml_target *t,
                                       uint32_t node, const void *value,
                                       size_t size, off_t position, int flags);
static int ml_removeresourcefork_at(struct afp_volume *volume,
                                    const struct ml_target *t, uint32_t node);
static int ml_getfinderinfo_at(struct afp_volume *volume,
                               const struct ml_target *t, void *value,
                               size_t size);
static int ml_setfinderinfo_at(struct afp_volume *volume,
                               const struct ml_target *t, const void *value,
                               size_t size);
static int ml_setfinderinfo_flags_at(struct afp_volume *volume,
                                     const struct ml_target *t,
                                     const void *value, size_t size, int flags);

/*!
 * @brief Read the resource fork of path, or its length
 *
 * @param[in]  volume    volume of the file
 * @param[in]  path      UTF-8 path of the file
 * @param[out] value     receives the bytes, or NULL
 * @param[in]  size      capacity of value; 0 asks for the length alone
 * @param[in]  position  offset in the fork of the first byte read
 * @returns as ml_getresourcefork_at()
 */
int ml_getresourcefork(struct afp_volume * volume, const char *path,
                       void *value, size_t size, off_t position)
{
    struct ml_target t;
    int ret;

    if (!volume || !path || (!value && size > 0)) {
        return -EINVAL;
    }

    ret = ml_resolve_cached(volume, path, &t);
    return ret ? ret
           : ml_getresourcefork_at(volume, &t, 0, value, size, position);
}

/*!
 * @brief Read a resolved file's resource fork, or its length
 *
 * @param[in]  volume    volume of the file
 * @param[in]  t         the file's directory and name
 * @param[in]  node      the node ID the file must hold, or 0
 * @param[out] value     receives the bytes, or NULL
 * @param[in]  size      capacity of value; 0 asks for the length alone
 * @param[in]  position  offset in the fork of the first byte read
 * @returns the length or the count of bytes read, -ENOATTR for an empty fork,
 *          -ENOENT for another object at the address, or a negative errno
 */
static int ml_getresourcefork_at(struct afp_volume *volume,
                                 const struct ml_target *t, uint32_t node,
                                 void *value, size_t size, off_t position)
{
    struct afp_dirent e;
    struct afp_file_info fp;
    size_t total = 0;
    uint64_t remaining;
    int ret;

    if (!volume || !t || (!value && size > 0)) {
        return -EINVAL;
    }

    ret = resource_fork_entry(volume, t, node, size > 0, &e);

    if (ret < 0) {
        return ret;
    }

    if (size == 0) {
        return e.resourcesize > INT_MAX ? -EFBIG : (int) e.resourcesize;
    }

    if (position < 0 || (uint64_t) position >= e.resourcesize) {
        return 0;
    }

    memset(&fp, 0, sizeof(fp));
    fp.resource = AFP_META_RESOURCE;
    fp.cnid = node;
    fork_now_named(&fp, t);
    ret = ll_open(volume, NULL, O_RDONLY, &fp);

    if (ret < 0) {
        return ret;
    }

    remaining = e.resourcesize - (uint64_t) position;

    while (total < size && remaining > 0) {
        int eof = 0;
        size_t amount_read = 0;
        size_t chunk = min(size - total, remaining);
        ret = appledouble_read(volume, &fp, (char *)value + total, chunk,
                               position + total, &amount_read, &eof);

        if (ret < 0) {
            appledouble_close(volume, &fp);
            return ret;
        }

        if (ret != 1) {
            appledouble_close(volume, &fp);
            return -EIO;
        }

        if (amount_read == 0) {
            break;
        }

        total += amount_read;
        remaining -= amount_read;

        if (eof) {
            break;
        }
    }

    appledouble_close(volume, &fp);
    return total > INT_MAX ? -EFBIG : (int) total;
}

/*!
 * @brief Write a resolved file's resource fork
 *
 * At position 0, a write of nothing or of the whole fork leaves no tail of
 * the old fork; a flush_on_close mount flushes the fork before the return.
 *
 * @param[in] volume    volume of the file
 * @param[in] t         the file's directory and name
 * @param[in] node      the node ID the file must hold, or 0
 * @param[in] value     bytes to write, or NULL when size is 0
 * @param[in] size      length of value
 * @param[in] position  offset in the fork to write at
 * @param[in] whole     1 when a value at position 0 is the whole fork
 * @returns 0, or a negative errno: -ENOENT for another object at the address
 */
static int write_resource_fork(struct afp_volume * volume,
                               const struct ml_target *t, uint32_t node,
                               const void *value, size_t size, off_t position,
                               int whole)
{
    struct afp_file_info fp = { 0 };
    size_t written = 0;
    int ret;

    if (!volume || !t || (!value && size > 0) || position < 0) {
        return -EINVAL;
    }

    if ((uint64_t)position > INT_MAX
            || size > (size_t)(INT_MAX - (uint64_t)position)) {
        return -EFBIG;
    }

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    ret = appledouble_open_meta_at(volume, t, AFP_META_RESOURCE, O_RDWR, node,
                                   &fp);

    if (ret < 0) {
        return ret;
    }

    if (size > 0) {
        ret = appledouble_write(volume, &fp, value, size, position, &written);

        if (ret < 0) {
            appledouble_close(volume, &fp);
            return ret;
        }

        if (ret != 1 || written != size) {
            appledouble_close(volume, &fp);
            return -EIO;
        }
    }

    if (position == 0 && (size == 0 || whole)) {
        ret = ml_ftruncate(volume, &fp, (off_t)size);

        if (ret < 0) {
            appledouble_close(volume, &fp);
            return ret;
        }
    }

    ret = appledouble_close(volume, &fp);

    if (ret < 0) {
        return ret;
    }

    return 0;
}

/*!
 * @brief Write the resource fork of path at a position
 *
 * A write of nothing at position 0 empties the fork.
 *
 * @param[in] volume    volume of the file
 * @param[in] path      UTF-8 path of the file
 * @param[in] value     bytes to write, or NULL when size is 0
 * @param[in] size      length of value
 * @param[in] position  offset in the fork to write at
 * @returns 0, or a negative errno
 */
int ml_setresourcefork(struct afp_volume * volume, const char *path,
                       const void *value, size_t size, off_t position)
{
    struct ml_target t;
    int ret = ml_resolve(volume, path, &t);
    return ret ? ret : write_resource_fork(volume, &t, 0, value, size,
                                           position, 0);
}

/*!
 * @brief Set the resource fork of path as its extended attribute
 *
 * A value written at position 0 is the whole fork.
 *
 * @param[in] volume    volume of the file
 * @param[in] path      UTF-8 path of the file
 * @param[in] value     bytes to write, or NULL when size is 0
 * @param[in] size      length of value
 * @param[in] position  offset in the fork to write at
 * @param[in] flags     kXAttrCreate, kXAttrReplace or 0
 * @returns 0, or a negative errno
 */
static int ml_setresourcefork_flags(struct afp_volume * volume,
                                    const char *path, const void *value,
                                    size_t size, off_t position, int flags)
{
    struct ml_target t;
    int ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_setresourcefork_flags_at(volume, &t, 0, value, size,
                                                   position, flags);
}

/*!
 * @brief Set a resolved file's resource fork as its extended attribute
 *
 * @param[in] volume    volume of the file
 * @param[in] t         the file's directory and name
 * @param[in] node      the node ID the file must hold, or 0
 * @param[in] value     bytes to write, or NULL when size is 0
 * @param[in] size      length of value
 * @param[in] position  offset in the fork to write at
 * @param[in] flags     kXAttrCreate, kXAttrReplace or 0
 * @returns 0, or a negative errno: -ENOENT for another object at the address
 */
static int ml_setresourcefork_flags_at(struct afp_volume *volume,
                                       const struct ml_target *t,
                                       uint32_t node, const void *value,
                                       size_t size, off_t position, int flags)
{
    int ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    if (flags & (kXAttrCreate | kXAttrReplace)) {
        struct afp_dirent e;
        ret = validate_special_xattr_flags(flags,
                                           resource_fork_entry(volume, t, node,
                                                               1, &e));

        if (ret < 0) {
            return ret;
        }
    }

    return write_resource_fork(volume, t, node, value, size, position, 1);
}

/*!
 * @brief Set the length of the resource fork of path
 *
 * The fork is dirty afterwards, so a flush_on_close mount flushes it before
 * the call returns.
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @param[in] size    the new length
 * @returns 0, or a negative errno
 */
int ml_truncateresourcefork(struct afp_volume * volume, const char *path,
                            uint64_t size)
{
    struct ml_target t;
    int ret;

    if (!volume || !path) {
        return -EINVAL;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_truncateresourcefork_at(volume, &t, 0, size);
}

/*!
 * @brief Set the length of a resolved file's resource fork
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] node    the node ID the file must hold, or 0
 * @param[in] size    the new length
 * @returns 0, or a negative errno: -ENOENT for another object at the address
 */
int ml_truncateresourcefork_at(struct afp_volume *volume,
                               const struct ml_target *t, uint32_t node,
                               uint64_t size)
{
    struct afp_file_info fp = { 0 };
    int ret;
    int close_ret;

    if (!volume || !t) {
        return -EINVAL;
    }

    if (size > INT64_MAX) {
        return -EFBIG;
    }

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    ret = appledouble_open_meta_at(volume, t, AFP_META_RESOURCE, O_RDWR, node,
                                   &fp);

    if (ret < 0) {
        return ret;
    }

    ret = ml_ftruncate(volume, &fp, (off_t) size);
    close_ret = appledouble_close(volume, &fp);

    if (ret != 0) {
        return ret;
    }

    return close_ret < 0 ? close_ret : 0;
}

/*!
 * @brief Remove the resource fork of path, which leaves it empty
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @returns 0, -ENOATTR for a fork already empty, or a negative errno
 */
int ml_removeresourcefork(struct afp_volume * volume, const char *path)
{
    struct ml_target t;
    int ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_removeresourcefork_at(volume, &t, 0);
}

/*!
 * @brief Remove a resolved file's resource fork, which leaves it empty
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] node    the node ID the file must hold, or 0
 * @returns 0, -ENOATTR for a fork already empty, -ENOENT for another object
 *          at the address, or a negative errno
 */
static int ml_removeresourcefork_at(struct afp_volume *volume,
                                    const struct ml_target *t, uint32_t node)
{
    struct afp_dirent e;
    int ret = resource_fork_entry(volume, t, node, 1, &e);
    return ret < 0 ? ret : write_resource_fork(volume, t, node, NULL, 0, 0, 0);
}

/*!
 * @brief Read the record of an object's Finder info
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the object's directory and name
 * @param[in]  fresh   1 to ask the server, 0 to take the cache's record
 *                     while its parameters hold
 * @param[out] e       receives the record
 * @returns 0, -ENOATTR when the Finder info is all zero, or a negative
 *          errno
 */
static int finderinfo_entry(struct afp_volume *volume,
                            const struct ml_target *t, int fresh,
                            struct afp_dirent *e)
{
    static const char empty_finderinfo[32] = {0};
    int ret;
    memset(e, 0, sizeof(*e));
    ret = read_entry(volume, t, fresh ? ML_ENTRY_FRESH : ML_ENTRY_CACHED, e);
    return ret == 0 && memcmp(e->finderinfo, empty_finderinfo,
                              sizeof(e->finderinfo)) == 0 ? -ENOATTR : ret;
}

/*!
 * @brief Read the Finder info of the object at path
 *
 * @param[in]  volume  volume of the object
 * @param[in]  path    UTF-8 path of the object
 * @param[out] value   receives the Finder info, or NULL
 * @param[in]  size    capacity of value; 0 asks for the length alone
 * @returns as ml_getfinderinfo_at()
 */
int ml_getfinderinfo(struct afp_volume * volume, const char *path,
                     void *value, size_t size)
{
    struct ml_target t;
    int ret;

    if (!volume || !path) {
        return -EINVAL;
    }

    ret = ml_resolve_cached(volume, path, &t);
    return ret ? ret : ml_getfinderinfo_at(volume, &t, value, size);
}

/*!
 * @brief Read the Finder info of an object at its directory and name
 *
 * The cache answers the length; a read asks the server, as a set reads the
 * bytes and writes them back.
 *
 * @param[in]  volume  volume of the object
 * @param[in]  t       the object's directory and name
 * @param[out] value   receives the Finder info, or NULL
 * @param[in]  size    capacity of value; 0 asks for the length alone
 * @returns 32, -ENOATTR when the Finder info is all zero, -ERANGE when
 *          value is too small, or another negative errno
 */
static int ml_getfinderinfo_at(struct afp_volume *volume,
                               const struct ml_target *t, void *value,
                               size_t size)
{
    struct afp_dirent e;
    int ret;

    if (!volume || !t) {
        return -EINVAL;
    }

    ret = finderinfo_entry(volume, t, size != 0, &e);

    if (ret < 0) {
        return ret;
    }

    if (size == 0) {
        return sizeof(e.finderinfo);
    }

    if (!value || size < sizeof(e.finderinfo)) {
        return -ERANGE;
    }

    memcpy(value, e.finderinfo, sizeof(e.finderinfo));
    return sizeof(e.finderinfo);
}

/*!
 * @brief Set a file's Finder information as its extended attribute
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @param[in] value   the 32 bytes
 * @param[in] size    length of value, 32
 * @returns 0, or a negative errno: -EINVAL for another length, -EROFS on a
 *          read-only volume
 */
int ml_setfinderinfo(struct afp_volume * volume, const char *path,
                     const void *value, size_t size)
{
    struct ml_target t;
    int ret;

    if (!volume || !path) {
        return -EINVAL;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_setfinderinfo_at(volume, &t, value, size);
}

/*!
 * @brief Set the Finder information of a file at its directory and name
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] value   the 32 bytes
 * @param[in] size    length of value, 32
 * @returns 0, or a negative errno: -EINVAL for another length, -EROFS on a
 *          read-only volume
 */
static int ml_setfinderinfo_at(struct afp_volume *volume,
                               const struct ml_target *t, const void *value,
                               size_t size)
{
    struct afp_file_info fp;
    size_t written = 0;
    int ret;

    if (!volume || !t || (!value && size > 0) || size != 32) {
        return -EINVAL;
    }

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    ret = appledouble_open_meta_at(volume, t, AFP_META_FINDERINFO, O_RDWR, 0,
                                   &fp);

    if (ret < 0) {
        return ret;
    }

    ret = appledouble_write(volume, &fp, value, size, 0, &written);
    appledouble_close(volume, &fp);

    if (ret < 0) {
        return ret;
    }

    if (ret != 1 || written != size) {
        return -EIO;
    }

    return 0;
}

/*!
 * @brief Set the Finder info of path as setxattr(2) asks
 *
 * @param[in] volume  volume of the object
 * @param[in] path    UTF-8 path of the object
 * @param[in] value   the 32 bytes
 * @param[in] size    length of value
 * @param[in] flags   kXAttrCreate, kXAttrReplace or 0
 * @returns 0, -EEXIST or -ENOATTR where the flags refuse the set, -EINVAL
 *          for flags it does not take, or another negative errno
 */
static int ml_setfinderinfo_flags(struct afp_volume * volume, const char *path,
                                  const void *value, size_t size, int flags)
{
    struct ml_target t;
    int ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret
           : ml_setfinderinfo_flags_at(volume, &t, value, size, flags);
}

/*!
 * @brief Set a resolved object's Finder info as setxattr(2) asks
 *
 * @param[in] volume  volume of the object
 * @param[in] t       the object's directory and name
 * @param[in] value   the 32 bytes
 * @param[in] size    length of value
 * @param[in] flags   kXAttrCreate, kXAttrReplace or 0
 * @returns 0, -EEXIST or -ENOATTR where the flags refuse the set, -EINVAL
 *          for flags it does not take, or another negative errno
 */
static int ml_setfinderinfo_flags_at(struct afp_volume *volume,
                                     const struct ml_target *t,
                                     const void *value, size_t size, int flags)
{
    int ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    if (flags & (kXAttrCreate | kXAttrReplace)) {
        struct afp_dirent e;
        ret = validate_special_xattr_flags(flags,
                                           finderinfo_entry(volume, t, 1,
                                                            &e));

        if (ret < 0) {
            return ret;
        }
    }

    return ml_setfinderinfo_at(volume, t, value, size);
}

/*!
 * @brief Clear a file's FinderInfo to 32 zero bytes
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @returns ml_setfinderinfo()'s result
 */
int ml_removefinderinfo(struct afp_volume * volume, const char *path)
{
    char finderinfo[32];
    memset(finderinfo, 0, sizeof(finderinfo));
    return ml_setfinderinfo(volume, path, finderinfo, sizeof(finderinfo));
}

/*!
 * @brief Clear a resolved file's Finder info to 32 zero bytes
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @returns ml_setfinderinfo_at()'s result
 */
static int ml_removefinderinfo_at(struct afp_volume *volume,
                                  const struct ml_target *t)
{
    char finderinfo[32];
    memset(finderinfo, 0, sizeof(finderinfo));
    return ml_setfinderinfo_at(volume, t, finderinfo, sizeof(finderinfo));
}

/*!
 * @brief Whether a target names the volume's root
 *
 * @param[in] t  the target
 * @returns 1 when it does
 */
static int is_root(const struct ml_target *t)
{
    return t->did == AFP_ROOT_DID && t->name[0] == '\0'; //NOSONAR c:S836: a caller's t is set: choose_node() answers above 0 only after node_address() fills it, and ll_wait_out_reconnect() gives 0 or -EIO
}

/*!
 * @brief Answer what a getxattr answers before its object, or let it through
 *
 * @param[in]  volume       the volume
 * @param[in]  name         the attribute's name, with or without user.
 * @param[in]  root         1 for the volume's root
 * @param[out] afp_name     receives the attribute's AFP name
 * @param[out] afp_namelen  receives its length
 * @returns 1 to ask the object, else the answer: -ENOATTR, or the name's
 *          negative errno
 */
static int getxattr_first(struct afp_volume *volume, const char *name,
                          int root, const char **afp_name,
                          unsigned short *afp_namelen)
{
    int ret;

    if (!(volume->attributes & kSupportsExtAttrs)
            || is_netatalk_meta_xattr(name) || root) {
        return -ENOATTR;
    }

    ret = normalize_xattr_name(name, afp_name, afp_namelen);
    return ret < 0 ? ret : 1;
}

static int getxattr_named(struct afp_volume *volume, const struct ml_target *t,
                          const char *afp_name, unsigned short afp_namelen,
                          void *value, size_t size);
static int xattr_from_reply(struct afp_volume *volume,
                            const struct ml_target *t, const char *afp_name,
                            int rc, const struct afp_extattr_info *info,
                            uint64_t sent, void *value, size_t size);

/*!
 * @brief Answer what a setxattr answers before its object, or let it through
 *
 * A set that stores nothing succeeds, so a copy goes on.
 *
 * @param[in]  volume       the volume
 * @param[in]  name         the attribute's name, with or without user.
 * @param[in]  root         1 for the volume's root
 * @param[out] afp_name     receives the attribute's AFP name
 * @param[out] afp_namelen  receives its length
 * @returns 1 to ask the object, else the answer: 0, -EROFS, or the name's
 *          negative errno
 */
static int setxattr_first(struct afp_volume *volume, const char *name,
                          int root, const char **afp_name,
                          unsigned short *afp_namelen)
{
    int ret;

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    if (!(volume->attributes & kSupportsExtAttrs)
            || is_netatalk_meta_xattr(name) || root) {
        return 0;
    }

    ret = normalize_xattr_name(name, afp_name, afp_namelen);
    return ret < 0 ? ret : 1;
}

static int setxattr_named(struct afp_volume *volume, const struct ml_target *t,
                          const char *afp_name, unsigned short afp_namelen,
                          const void *value, size_t size, int flags);

/*!
 * @brief Answer what a removexattr answers before its object, or let it through
 *
 * @param[in]  volume       the volume
 * @param[in]  name         the attribute's name, with or without user.
 * @param[in]  root         1 for the volume's root
 * @param[out] afp_name     receives the attribute's AFP name
 * @param[out] afp_namelen  receives its length
 * @returns 1 to ask the object, else the answer: -EROFS, -ENOATTR, -EACCES,
 *          or the name's negative errno
 */
static int removexattr_first(struct afp_volume *volume, const char *name,
                             int root, const char **afp_name,
                             unsigned short *afp_namelen)
{
    int ret;

    if (volume_is_readonly(volume)) {
        return -EROFS;
    }

    if (!(volume->attributes & kSupportsExtAttrs)) {
        return -ENOATTR;
    }

    if (is_netatalk_meta_xattr(name) || root) {
        return -EACCES;
    }

    ret = normalize_xattr_name(name, afp_name, afp_namelen);
    return ret < 0 ? ret : 1;
}

static int removexattr_named(struct afp_volume *volume,
                             const struct ml_target *t, const char *afp_name,
                             unsigned short afp_namelen);
static int listxattr_named(struct afp_volume *volume,
                           const struct ml_target *t, char *list,
                           size_t size);
static int names_from_reply(struct afp_volume *volume,
                            const struct ml_target *t, int rc,
                            struct afp_extattr_info *info, char *list,
                            size_t size);

/*!
 * @brief Read an extended attribute of a file
 *
 * Netatalk's metadata attribute reads as absent.
 *
 * @param[in]  volume  volume of the file
 * @param[in]  path    UTF-8 path of the file
 * @param[in]  name    the attribute's name, with or without user.
 * @param[out] value   receives the value
 * @param[in]  size    capacity of value, or 0 to ask the value's length
 * @returns the value's length, the bytes read of the resource fork, or a
 *          negative errno
 */
int ml_getxattr(struct afp_volume * volume, const char *path,
                const char *name, void *value, size_t size)
{
    struct ml_target t;
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !path || !name) {
        return -EINVAL;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_getresourcefork(volume, path, value, size, 0);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_getfinderinfo(volume, path, value, size);
    }

    ret = getxattr_first(volume, name, strcmp(path, "/") == 0, &afp_name,
                         &afp_namelen);

    if (ret != 1) {
        return ret;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : getxattr_named(volume, &t, afp_name, afp_namelen,
                                      value, size);
}

/*!
 * @brief Read an extended attribute of a file at its directory and name
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[in]  node    the node ID the resource fork's file must hold, or 0
 * @param[in]  name    the attribute's name, with or without user.
 * @param[out] value   receives the value
 * @param[in]  size    capacity of value, or 0 to ask the value's length
 * @returns as ml_getxattr()
 */
static int ml_getxattr_at(struct afp_volume *volume, const struct ml_target *t,
                          uint32_t node, const char *name, void *value,
                          size_t size)
{
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !t || !name) {
        return -EINVAL;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_getresourcefork_at(volume, t, node, value, size, 0);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_getfinderinfo_at(volume, t, value, size);
    }

    ret = getxattr_first(volume, name, is_root(t), &afp_name, &afp_namelen);
    return ret != 1 ? ret : getxattr_named(volume, t, afp_name, afp_namelen,
                                           value, size);
}

/*!
 * @brief Read an attribute that getxattr_first() let through
 *
 * @param[in]  volume       volume of the file
 * @param[in]  t            the file's directory and name
 * @param[in]  afp_name     the attribute's AFP name
 * @param[in]  afp_namelen  its length
 * @param[out] value        receives the value
 * @param[in]  size         capacity of value, or 0 to ask the value's length
 * @returns as ml_getxattr()
 */
static int getxattr_named(struct afp_volume *volume, const struct ml_target *t,
                          const char *afp_name, unsigned short afp_namelen,
                          void *value, size_t size)
{
    struct afp_extattr_info info;
    uint64_t sent;
    int ret;
    /* The kernel asks the length, then the value. */
    ret = dir_cache_get_xattr(volume, t->did, t->name, afp_name, value, size);

    if (ret >= 0 || ret == -ERANGE) {
        return ret;
    }

    sent = dir_cache_changes(volume);
    /* Time Capsule rejects small MaxReplySize values.  The reply buffer is
     * fixed-size, so cap the request at the storage we actually have. */
    info.maxsize = AFP_EXTATTR_DATA_MAX;
    info.size = 0;
    info.copied = 0;
    ret = afp_getextattr(volume, t->did, 0, info.maxsize,
                         t->afp_name, afp_namelen, afp_name, &info);
    return xattr_from_reply(volume, t, afp_name, ret, &info, sent, value,
                            size);
}

/*!
 * @brief Take an attribute's value or length from its FPGetExtAttr reply
 *
 * @param[in]  volume    volume of the file
 * @param[in]  t         the file's directory and name
 * @param[in]  afp_name  the attribute's AFP name
 * @param[in]  rc        the request's result
 * @param[in]  info      its reply
 * @param[in]  sent      dir_cache_changes() before the request
 * @param[out] value     receives the value
 * @param[in]  size      capacity of value, or 0 for the value's length
 * @returns as ml_getxattr()
 */
static int xattr_from_reply(struct afp_volume *volume,
                            const struct ml_target *t, const char *afp_name,
                            int rc, const struct afp_extattr_info *info,
                            uint64_t sent, void *value, size_t size)
{
    switch (rc) {
    case kFPNoErr:

        /* Kept for the value question that follows. */
        if (size == 0 && info->copied == info->size) {
            dir_cache_set_xattr(volume, t->did, t->name, afp_name, info->data,
                                info->size, sent);
        }

        break;

    case kFPItemNotFound:
    case kFPMiscErr:
    case kFPParamErr:
        /* "Attribute not found": kFPMiscErr in AFP 3.2/3.3, kFPItemNotFound
         * in AFP 3.4, kFPParamErr from Apple AFP servers. */
        return -ENOATTR;

    case kFPAccessDenied:
        return -EACCES;

    case kFPObjectNotFound:
        dir_cache_remove(volume, t->did, t->name);
        return -ENOENT;

    default:
        return -EIO;
    }

    /* If size is 0, just return the size needed */
    if (size == 0) {
        return info->size;
    }

    /* Check if buffer is too small */
    if (size < info->size) {
        return -ERANGE;
    }

    if (info->copied < info->size) {
        return -ERANGE;
    }

    /* Copy data to user buffer */
    if (value && info->size > 0) {
        memcpy(value, info->data, info->size);
    }

    return info->size;
}

/*!
 * @brief Set an extended attribute of a file
 *
 * Apart from the resource fork and the Finder info, a set at the root, on a
 * volume without extended attributes or of Netatalk's metadata stores nothing.
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @param[in] name    the attribute's name, with or without user.
 * @param[in] value   the value
 * @param[in] size    length of value
 * @param[in] flags   kXAttrCreate or kXAttrReplace, or 0
 * @returns 0, or a negative errno
 */
int ml_setxattr(struct afp_volume * volume, const char *path,
                const char *name, const void *value, size_t size, int flags)
{
    struct ml_target t;
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !path || !name) {
        return -EINVAL;
    }

    ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_setresourcefork_flags(volume, path, value, size, 0, flags);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_setfinderinfo_flags(volume, path, value, size, flags);
    }

    ret = setxattr_first(volume, name, strcmp(path, "/") == 0, &afp_name,
                         &afp_namelen);

    if (ret != 1) {
        return ret;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : setxattr_named(volume, &t, afp_name, afp_namelen,
                                      value, size, flags);
}

/*!
 * @brief Set an extended attribute of a file at its directory and name
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] node    the node ID the resource fork's file must hold, or 0
 * @param[in] name    the attribute's name, with or without user.
 * @param[in] value   the value
 * @param[in] size    length of value
 * @param[in] flags   kXAttrCreate or kXAttrReplace, or 0
 * @returns as ml_setxattr()
 */
static int ml_setxattr_at(struct afp_volume *volume, const struct ml_target *t,
                          uint32_t node, const char *name, const void *value,
                          size_t size, int flags)
{
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !t || !name) {
        return -EINVAL;
    }

    ret = validate_xattr_flags(flags);

    if (ret < 0) {
        return ret;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_setresourcefork_flags_at(volume, t, node, value, size, 0,
                                           flags);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_setfinderinfo_flags_at(volume, t, value, size, flags);
    }

    ret = setxattr_first(volume, name, is_root(t), &afp_name, &afp_namelen);
    return ret != 1 ? ret : setxattr_named(volume, t, afp_name, afp_namelen,
                                           value, size, flags);
}

/*!
 * @brief Set an attribute that setxattr_first() let through
 *
 * @param[in] volume       volume of the file
 * @param[in] t            the file's directory and name
 * @param[in] afp_name     the attribute's AFP name
 * @param[in] afp_namelen  its length
 * @param[in] value        the value
 * @param[in] size         length of value
 * @param[in] flags        kXAttrCreate or kXAttrReplace, or 0
 * @returns as ml_setxattr()
 */
static int setxattr_named(struct afp_volume *volume, const struct ml_target *t,
                          const char *afp_name, unsigned short afp_namelen,
                          const void *value, size_t size, int flags)
{
    unsigned short bitmap = 0;
    int ret;

    /* Handle flags (create/replace semantics) */
    if (flags & kXAttrCreate) {
        bitmap |= kXAttrCreate;
    }

    if (flags & kXAttrReplace) {
        bitmap |= kXAttrReplace;
    }

    /* Set the extended attribute */
    ret = afp_setextattr(volume, t->did, bitmap, 0, t->afp_name,
                         afp_namelen, afp_name, size, value);
    dir_cache_forget_xattr(volume, t->did, t->name);

    switch (ret) {
    case kFPNoErr:
        return 0;

    case kFPAccessDenied:
        return -EACCES;

    case kFPObjectNotFound:
        dir_cache_remove(volume, t->did, t->name);
        return -ENOENT;

    case kFPObjectExists:
        return -EEXIST;  /* CREATE flag set but attr already exists */

    case kFPItemNotFound:
        return -ENOATTR; /* REPLACE flag set but attr does not exist */

    case kFPVolLocked:
        return -EROFS;

    case -E2BIG:
        return -E2BIG;

    case kFPMiscErr:
        return -EIO;

    default:
        return -EIO;
    }
}

/*!
 * @brief List the extended attributes of a file
 *
 * Off macOS every name is listed under user.; Netatalk's internal
 * attributes are left out.
 *
 * @param[in]  volume  volume of the file
 * @param[in]  path    UTF-8 path of the file
 * @param[out] list    receives the names, each NUL-terminated
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @returns the list's length, or a negative errno
 */
int ml_listxattr(struct afp_volume * volume, const char *path,
                 char *list, size_t size)
{
    struct ml_target t;
    int ret;

    if (!volume || !path) {
        return -EINVAL;
    }

    if (!(volume->attributes & kSupportsExtAttrs) || strcmp(path, "/") == 0) {
        return listxattr_named(volume, NULL, list, size);
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : listxattr_named(volume, &t, list, size);
}

/*!
 * @brief List the extended attributes of a file at its directory and name
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name
 * @param[out] list    receives the names, each NUL-terminated
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @returns as ml_listxattr()
 */
static int ml_listxattr_at(struct afp_volume *volume,
                           const struct ml_target *t, char *list, size_t size)
{
    if (!volume || !t) {
        return -EINVAL;
    }

    return listxattr_named(volume, (volume->attributes & kSupportsExtAttrs)
                           && !is_root(t) ? t : NULL, list, size);
}

/*!
 * @brief List the extended attributes of a file, or of none
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name, or NULL for an empty
 *                     list
 * @param[out] list    receives the names, each NUL-terminated
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @returns as ml_listxattr()
 */
static int listxattr_named(struct afp_volume *volume,
                           const struct ml_target *t, char *list,
                           size_t size)
{
    struct afp_extattr_info info;
    int rc = kFPNoErr;
    info.size = 0;
    info.copied = 0;

    if (t) {
        /* Fetch the complete raw AFP list. Namespace prefixes added below can
         * make the caller-visible list substantially larger. */
        info.maxsize = AFP_EXTATTR_LIST_MAX;
        rc = afp_listextattr(volume, t->did, 0, t->afp_name, &info);
    }

    return names_from_reply(volume, t, rc, &info, list, size);
}

/*!
 * @brief Take an object's attribute names from its FPListExtAttrs reply
 *
 * @param[in]  volume  volume of the file
 * @param[in]  t       the file's directory and name, or NULL for an empty
 *                     list
 * @param[in]  rc      the request's result
 * @param[in]  info    its reply
 * @param[out] list    receives the names, each NUL-terminated
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @returns as ml_listxattr()
 */
static int names_from_reply(struct afp_volume *volume,
                            const struct ml_target *t, int rc,
                            struct afp_extattr_info *info, char *list,
                            size_t size)
{
    size_t filtered_size = 0;
    int ret = 0;

    if (t) {
        switch (rc) {
        case kFPNoErr:
            break;

        case kFPAccessDenied:
            ret = -EACCES;
            goto out;

        case kFPObjectNotFound:
            dir_cache_remove(volume, t->did, t->name);
            ret = -ENOENT;
            goto out;

        case kFPParamErr:
            /* TC returns kFPParamErr when MaxReplySize is too small; treat as
             * empty list so callers see no attributes rather than a hard error. */
            info->size = 0;
            break;

        default:
            ret = -EIO;
            goto out;
        }
    }

    if (info->copied < info->size) {
        ret = -E2BIG;
        goto out;
    }

    /* Netatalk's internal attributes are left out; off macOS each name takes
     * the "user." prefix the kernel's interface requires. */
    const char *src = info->data;
    size_t remaining = info->copied;

    while (remaining > 0) {
        size_t namelen = strnlen(src, remaining);

        if (namelen == 0) {
            break;  /* End of list */
        }

        /* Ensure we have a null terminator within bounds */
        if (namelen == remaining) {
            /* No null terminator found - malformed data from server */
            ret = -EIO;
            goto out;
        }

        /* Only include this EA if it's not filtered */
        if (!IS_INTERNAL_SERVER_XATTR(src)) {
            ret = append_listed_xattr_name(list, size, &filtered_size, src);

            if (ret < 0) {
                goto out;
            }
        }

        src += namelen + 1;
        remaining -= namelen + 1;
    }

    ret = filtered_size > INT_MAX ? -E2BIG : (int)filtered_size;
out:
    return ret;
}

/*!
 * @brief Remove an extended attribute of a file
 *
 * The resource fork and the Finder info are cleared on a volume without
 * extended attributes too.
 *
 * @param[in] volume  volume of the file
 * @param[in] path    UTF-8 path of the file
 * @param[in] name    the attribute's name, with or without user.
 * @returns 0, -ENOATTR on a volume without extended attributes, -EACCES at
 *          the root or for Netatalk's metadata, or another negative errno
 */
int ml_removexattr(struct afp_volume * volume, const char *path,
                   const char *name)
{
    struct ml_target t;
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !path || !name) {
        return -EINVAL;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_removeresourcefork(volume, path);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_removefinderinfo(volume, path);
    }

    ret = removexattr_first(volume, name, strcmp(path, "/") == 0, &afp_name,
                            &afp_namelen);

    if (ret != 1) {
        return ret;
    }

    ret = ml_resolve(volume, path, &t);
    return ret ? ret : removexattr_named(volume, &t, afp_name, afp_namelen);
}

/*!
 * @brief Remove an extended attribute of a file at its directory and name
 *
 * @param[in] volume  volume of the file
 * @param[in] t       the file's directory and name
 * @param[in] node    the node ID the resource fork's file must hold, or 0
 * @param[in] name    the attribute's name, with or without user.
 * @returns as ml_removexattr()
 */
static int ml_removexattr_at(struct afp_volume *volume,
                             const struct ml_target *t, uint32_t node,
                             const char *name)
{
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (!volume || !t || !name) {
        return -EINVAL;
    }

    if (is_resourcefork_xattr(name)) {
        return ml_removeresourcefork_at(volume, t, node);
    }

    if (is_finderinfo_xattr(name)) {
        return ml_removefinderinfo_at(volume, t);
    }

    ret = removexattr_first(volume, name, is_root(t), &afp_name,
                            &afp_namelen);
    return ret != 1 ? ret : removexattr_named(volume, t, afp_name,
                                              afp_namelen);
}

/*!
 * @brief Remove an attribute that removexattr_first() let through
 *
 * @param[in] volume       volume of the file
 * @param[in] t            the file's directory and name
 * @param[in] afp_name     the attribute's AFP name
 * @param[in] afp_namelen  its length
 * @returns as ml_removexattr()
 */
static int removexattr_named(struct afp_volume *volume,
                             const struct ml_target *t, const char *afp_name,
                             unsigned short afp_namelen)
{
    int ret = afp_removeextattr(volume, t->did, 0, t->afp_name, afp_namelen,
                                afp_name);
    dir_cache_forget_xattr(volume, t->did, t->name);

    switch (ret) {
    case kFPNoErr:
        return 0;

    case kFPItemNotFound:
    case kFPMiscErr:
    case kFPParamErr:
        /* "Attribute not found": kFPMiscErr in AFP 3.2/3.3, kFPItemNotFound
         * in AFP 3.4, kFPParamErr from Apple AFP servers. */
        return -ENOATTR;

    case kFPAccessDenied:
        return -EACCES;

    case kFPObjectNotFound:
        dir_cache_remove(volume, t->did, t->name);
        return -ENOENT;

    case kFPVolLocked:
        return -EROFS;

    default:
        return -EIO;
    }
}

/* Where choose_node() found a node's address */
#define ML_NODE_FORK 1   /* the handle's fork, or an open fork of the node */
#define ML_NODE_LIVE 2   /* the cache's record, its identity holding */
#define ML_NODE_LAPSED 3 /* the cache's record, its identity lapsed */
#define ML_NODE_FOUND 4  /* the fallback's reply */

/*!
 * @brief Give a target an object's folder and name, without the wire form
 *
 * @param[in]  node    the object's node ID
 * @param[in]  e       its parameters, which tell its kind
 * @param[in]  parent  its parent's ID
 * @param[in]  name    its name, as dir_cache_resolve() gives it
 * @param[out] t       receives the folder and name
 */
static void node_names(uint32_t node, const struct afp_dirent *e,
                       unsigned int parent, const char *name,
                       struct ml_target *t)
{
    t->did = e->isdir ? node : parent;
    snprintf(t->name, sizeof(t->name), "%s", e->isdir ? "" : name);
}

/*!
 * @brief Give a target the address of an object a record or a reply holds
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the object's node ID
 * @param[in]  e       its parameters, which tell its kind
 * @param[in]  parent  its parent's ID
 * @param[in]  name    its name, as dir_cache_resolve() gives it
 * @param[out] t       receives the address, with its wire form
 * @returns 0, or ll_wire_name()'s negative errno
 */
static int node_address(struct afp_volume *volume, uint32_t node,
                        const struct afp_dirent *e, unsigned int parent,
                        const char *name, struct ml_target *t)
{
    node_names(node, e, parent, name, t);

    if (e->isdir) {
        t->afp_name[0] = '\0';
        return 0;
    }

    return ll_wire_name(volume, t->name, t->afp_name);
}

/*!
 * @brief Find a node's object by its number with the fallback's request
 *
 * FPGetFileDirParms with the number as the directory ID, the macOS client's
 * form; FPResolveID where the server refuses it, as Netatalk 3.1 does.
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[out] t       receives the object's address
 * @param[out] e       receives its parameters
 * @returns 0, -ESTALE where no object holds the number, or another negative
 *          errno
 */
static int find_node(struct afp_volume *volume, uint32_t node,
                     struct ml_target *t, struct afp_dirent *e)
{
    char name[AFPC_MAX_NAME_BYTES];
    unsigned int filebitmap, dirbitmap, names;
    uint64_t sent;
    int ret;
    int rc;
    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    names = (volume->attributes & kSupportsUTF8Names) ? kFPUTF8NameBit
            : kFPLongNameBit;
    filebitmap |= names;
    dirbitmap |= names;
    ret = ll_wait_out_reconnect(volume);

    if (ret) {
        return ret;
    }

    memset(e, 0, sizeof(*e));
    name[0] = '\0';
    sent = dir_cache_changes(volume);
    rc = afp_getfiledirparms_named(volume, node, filebitmap, dirbitmap, "",
                                   e, name, sizeof(name));

    if ((rc == kFPObjectTypeErr || rc == kFPObjectNotFound)
            && (volume->attributes & kSupportsFileIDs)) {
        memset(e, 0, sizeof(*e));
        name[0] = '\0';
        rc = afp_resolveid(volume, node, filebitmap, e, name, sizeof(name));

        if (rc == kFPIDNotFound || rc == kFPBadIDErr || rc == kFPParamErr) {
            return -ESTALE;
        }
    } else if (rc == kFPObjectNotFound) {
        return -ESTALE;
    }

    if (rc != kFPNoErr) {
        return -ll_answer_errno(rc);
    }

    /* Another node ID: a row whose name a change outside afpd gave to
     * another object. */
    if (!(e->valid & kFPNodeIDBit) || e->cnid != node) {
        return -ESTALE;
    }

    if (node == AFP_ROOT_DID) {
        dir_cache_upsert(volume, AFP_ROOT_DID, "", e, sent);
        return node_address(volume, node, e, 0, "", t);
    }

    if (!(e->valid & kFPParentDirIDBit) || name[0] == '\0') {
        return -EIO;
    }

    dir_cache_upsert(volume, e->parent_did, name, e, sent);
    return node_address(volume, node, e, e->parent_did, name, t);
}

/*!
 * @brief The address of a node's object the mount knows, sending nothing
 *
 * A request whose reply carries no node ID takes a live record alone: a
 * fork's name moves only with this client's renames.
 *
 * @param[in]  volume   the volume
 * @param[in]  node     the node ID
 * @param[in]  checked  1 where the request's reply carries the node ID,
 *                      which its caller compares
 * @param[out] t        receives the address
 * @param[out] e        receives the record's parameters, zeroed for a fork
 * @returns ML_NODE_FORK, ML_NODE_LIVE or ML_NODE_LAPSED, 0 where none holds
 *          the number, or node_address()'s negative errno
 */
static int known_address(struct afp_volume *volume, uint32_t node,
                         int checked, struct ml_target *t,
                         struct afp_dirent *e)
{
    char name[AFPC_MAX_NAME_BYTES];
    unsigned short forkid;
    unsigned int session;
    unsigned int parent;
    unsigned int found;
    int ret;
    memset(e, 0, sizeof(*e));

    if (checked && fork_of_node(volume, node, &forkid, &session, t)) {
        return ML_NODE_FORK;
    }

    found = dir_cache_find_node(volume, node, &parent, name, sizeof(name), e);

    if (!(found & DIR_CACHE_DID) && !((found & DIR_CACHE_LAPSED) && checked)) {
        return 0;
    }

    ret = node_address(volume, node, e, parent, name, t);
    return ret ? ret : (found & DIR_CACHE_DID) ? ML_NODE_LIVE : ML_NODE_LAPSED;
}

/*!
 * @brief Choose the address of a node's object for a read the cache may answer
 *
 * Waits out no reconnect for a known address: the read's fetch does.
 *
 * @param[in]  volume   the volume
 * @param[in]  node     the node ID
 * @param[in]  checked  as known_address() takes it
 * @param[out] t        receives the address
 * @param[out] e        receives the record's or the fallback's parameters,
 *                      or is zeroed for a fork
 * @returns ML_NODE_FORK, ML_NODE_LIVE, ML_NODE_LAPSED or ML_NODE_FOUND, or a
 *          negative errno: -ESTALE where no object holds the number
 */
static int choose_node_to_read(struct afp_volume *volume, uint32_t node,
                               int checked, struct ml_target *t,
                               struct afp_dirent *e)
{
    int src = known_address(volume, node, checked, t, e);

    if (src == 0) {
        src = find_node(volume, node, t, e);
        return src ? src : ML_NODE_FOUND;
    }

    return src;
}

/*!
 * @brief Choose the address of a node's object for a request
 *
 * @param[in]  volume   the volume
 * @param[in]  node     the node ID
 * @param[in]  checked  as known_address() takes it
 * @param[out] t        receives the address
 * @param[out] e        as choose_node_to_read() fills it
 * @returns as choose_node_to_read(), or -EIO for another thread's reconnect
 *          that failed
 */
static int choose_node(struct afp_volume *volume, uint32_t node, int checked,
                       struct ml_target *t, struct afp_dirent *e)
{
    int src = choose_node_to_read(volume, node, checked, t, e);
    /* The request at the address then names the IDs of the session another
     * thread's reconnect leaves. */
    return src > 0 && src != ML_NODE_FOUND && ll_wait_out_reconnect(volume)
           != 0 ? -EIO : src;
}

/*!
 * @brief Whether a request at a chosen address takes the fallback once
 *
 * @param[in] source  choose_node()'s answer
 * @param[in] ret     the request's answer
 * @returns 1 to find the node and ask again, else 0
 */
static int node_retries(int source, int ret)
{
    if (source == ML_NODE_FOUND || source < 0 || ret == 0) {
        return 0;
    }

    return ret == -ENOENT || ret == -ESTALE || ret == -EISDIR
           || ret == -ENOTDIR || (source == ML_NODE_LAPSED && ret < 0);
}

/*!
 * @brief The file bitmap of an FPGetForkParms on a fork of a kind
 *
 * afpd refuses a length of the other fork's kind on a fork.
 *
 * @param[in] volume    the fork's volume
 * @param[in] resource  1 for a resource fork
 * @returns the bitmap
 */
static unsigned short fork_bitmap(const struct afp_volume *volume,
                                  int resource)
{
    unsigned int filebitmap, dirbitmap;
    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    return (unsigned short)(filebitmap & (resource
                                          ? ~(unsigned int)(kFPDataForkLenBit
                                                            | kFPExtDataForkLenBit)
                                          : ~(unsigned int)(kFPRsrcForkLenBit
                                                            | kFPExtRsrcForkLenBit)));
}

/*!
 * @brief Read an open file's attributes from the cache's record of its node ID
 *
 * The node ID's record is the open file's at whatever name it sits; one
 * that holds after the drain was stored after the file's last answer.
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the file's node ID
 * @param[in]  t       the fork's folder and names
 * @param[out] stbuf   receives the attributes
 * @returns 0, -EIO for a drain whose reconnect failed, or 1 where no record
 *          of the node ID holds its parameters
 */
static int fork_record(struct afp_volume *volume, uint32_t node,
                       const struct ml_target *t, struct stat *stbuf)
{
    char name[AFPC_MAX_NAME_BYTES];
    struct afp_behind_copy copy;
    struct ml_target at;
    struct afp_dirent e;
    unsigned int parent;
    int drained = 0;
    copy.count = 0;
    memset(&e, 0, sizeof(e));

    if (!(dir_cache_find_node(volume, node, &parent, name, sizeof(name), &e)
            & DIR_CACHE_STAT)) {
        return 1;
    }

    if (rings_behind_taken(volume->server) > 0) {
        drained = behind_stat(volume, t, node, &copy);

        if (drained == AFP_DRAIN_RECONNECT_FAILED) {
            return -EIO;
        }

        memset(&e, 0, sizeof(e));

        if (!(dir_cache_find_node(volume, node, &parent, name, sizeof(name),
                                  &e) & DIR_CACHE_STAT)) {
            return 1;
        }
    }

    if (node_address(volume, node, &e, parent, name, &at) != 0) {
        return 1;
    }

    if (drained) {
        behind_raise(&copy, t->did, t->name, &e);
    }

    return ml_dirent_to_stat(volume, &at, &e, stbuf);
}

/*!
 * @brief Read an open fork's file's attributes by FPGetForkParms
 *
 * afpd answers from the fork's descriptor while the fork's folder exists.
 *
 * @param[in]  volume    the volume
 * @param[in]  node      the file's node ID
 * @param[in]  t         the fork's folder and names
 * @param[in]  forkid    the fork's number
 * @param[in]  session   the session that gave it
 * @param[in]  resource  1 for a resource fork
 * @param[out] stbuf     receives the attributes
 * @returns 0, -ESTALE for another node ID or no object, -EAGAIN for a fork
 *          closed meanwhile or a new session forgot, or a negative errno
 */
static int fork_attributes(struct afp_volume *volume, uint32_t node,
                           const struct ml_target *t, unsigned short forkid,
                           unsigned int session, int resource,
                           struct stat *stbuf)
{
    struct afp_behind_copy copy;
    struct afp_dirent e;
    uint64_t sent;
    int drained = 0;
    int rc;
    copy.count = 0;

    if (!resource && rings_behind_taken(volume->server) > 0) {
        drained = behind_stat(volume, t, node, &copy);

        if (drained == AFP_DRAIN_RECONNECT_FAILED) {
            return -EIO;
        }
    }

    memset(&e, 0, sizeof(e));
    sent = dir_cache_changes(volume);
    rc = afp_getforkparms(volume->server,
                          afpc_dsi_fork(volume->server, session, forkid),
                          fork_bitmap(volume, resource), &e);

    /* A close begun since the choice, or a new session that forgot the
     * fork, whose tied request never left: the file goes as no fork's. */
    if (rc == kFPParamErr || rc == AFP_NEVER_LEFT) {
        return -EAGAIN;
    }

    if (rc == kFPObjectNotFound) {
        return -ESTALE;
    }

    if (rc != kFPNoErr) {
        return -ll_answer_errno(rc);
    }

    if (!(e.valid & kFPNodeIDBit) || e.cnid != node) {
        return -ESTALE;
    }

    if (drained) {
        behind_raise(&copy, t->did, t->name, &e);
    } else if (!resource) {
        dir_cache_fork_parameters(volume, &e, sent);
    }

    /* The view's resource pseudo-file shows the fork's length. */
    if (resource) {
        e.kind = AFP_META_RESOURCE;
    }

    return ml_dirent_to_stat(volume, t, &e, stbuf);
}

/*!
 * @brief Choose the fork a getattr measures
 *
 * @param[in]  volume   the volume
 * @param[in]  node     the node ID
 * @param[in]  fh       the request's handle, or NULL
 * @param[out] forkid   receives the fork's number
 * @param[out] session  receives the session it was given in
 * @param[out] t        receives its folder and name
 * @returns 1 with a fork, else 0
 */
static int getattr_fork(struct afp_volume *volume, uint32_t node,
                        struct afp_file_info *fh, unsigned short *forkid,
                        unsigned int *session, struct ml_target *t)
{
    if (fh && (*forkid = __atomic_load_n(&fh->forkid, __ATOMIC_RELAXED)) != 0
            && fh->resource == AFP_META_NONE) {
        *session = __atomic_load_n(&fh->session, __ATOMIC_RELAXED);
        fork_names(volume, fh, t);
        return 1;
    }

    return fork_of_node(volume, node, forkid, session, t);
}

/*!
 * @brief Take a link from a node's attributes while its file is marked hidden
 *
 * @param[in]     volume  the volume
 * @param[in]     node    the node ID
 * @param[in]     ret     the answer: 0 with the attributes
 * @param[in,out] stbuf   the attributes
 * @returns ret
 */
static int hidden_nlink(struct afp_volume *volume, uint32_t node, int ret,
                        struct stat *stbuf)
{
    if (ret == 0 && stbuf->st_nlink > 0 && fork_node_hidden(volume, node)) {
        stbuf->st_nlink--;
    }

    return ret;
}

/*!
 * @brief Read the attributes of an object by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[in]  kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[in]  fh      the request's handle, or NULL
 * @param[out] stbuf   receives the attributes
 * @returns 0, or a negative errno: -ESTALE where no object holds the number
 */
int ml_getattr_node(struct afp_volume *volume, uint32_t node,
                    unsigned int kind, struct afp_file_info *fh,
                    struct stat *stbuf)
{
    struct ml_target t;
    struct afp_dirent e;
    unsigned short forkid = 0;
    unsigned int session = 0;
    int src;
    int ret;
    memset(&t, 0, sizeof(t));
    memset(stbuf, 0, sizeof(*stbuf));

    if (kind == AFP_META_APPLEDOUBLE || kind == AFP_META_SERVER_ICON) {
        return appledouble_getattr_kind(volume, &t, kind, stbuf);
    }

    if (kind == AFP_META_RESOURCE && fh && fh->resource == AFP_META_RESOURCE
            && (forkid = __atomic_load_n(&fh->forkid, __ATOMIC_RELAXED)) != 0) {
        session = __atomic_load_n(&fh->session, __ATOMIC_RELAXED);
        fork_names(volume, fh, &t);
        ret = fork_attributes(volume, node, &t, forkid, session, 1, stbuf);

        if (ret != -EAGAIN && ret != -ESTALE) {
            return ret;
        }
    }

    if (kind) {
        src = choose_node_to_read(volume, node, 0, &t, &e);
        ret = src < 0 ? src : appledouble_getattr_kind(volume, &t, kind, stbuf);

        if (node_retries(src, ret)) {
            ret = find_node(volume, node, &t, &e);
            ret = ret ? ret : appledouble_getattr_kind(volume, &t, kind, stbuf);
        }

        return ret;
    }

    if (getattr_fork(volume, node, fh, &forkid, &session, &t)) {
        ret = fork_record(volume, node, &t, stbuf);

        if (ret == 1) {
            ret = fork_attributes(volume, node, &t, forkid, session, 0, stbuf);

            if (ret == -ESTALE) {
                ret = find_node(volume, node, &t, &e);
                ret = ret ? ret : ml_dirent_to_stat(volume, &t, &e, stbuf);
            }
        }

        /* A fork closed since the choice goes as no fork. */
        if (ret != -EAGAIN) {
            return hidden_nlink(volume, node, ret, stbuf);
        }
    }

    src = choose_node_to_read(volume, node, 1, &t, &e);

    if (src == ML_NODE_FOUND) {
        return hidden_nlink(volume, node,
                            ml_dirent_to_stat(volume, &t, &e, stbuf), stbuf);
    }

    ret = src < 0 ? src : read_attributes_at(volume, &t, src == ML_NODE_LAPSED,
                                             stbuf);

    if (ret == 0 && (uint32_t) stbuf->st_ino != node) {
        ret = -ESTALE;
    }

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_dirent_to_stat(volume, &t, &e, stbuf);
    }

    return hidden_nlink(volume, node, ret, stbuf);
}

/*!
 * @brief Read an object's attributes by its node ID from the cache alone
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[in]  kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[out] stbuf   receives the attributes
 * @returns 0 with the attributes, or 1 where the server must answer
 */
int ml_getattr_cached(struct afp_volume *volume, uint32_t node,
                      unsigned int kind, struct stat *stbuf)
{
    char name[AFPC_MAX_NAME_BYTES];
    struct dir_cache_counts tally = { 0 };
    struct ml_target t;
    struct afp_dirent e;
    unsigned int parent;

    /* Parameters that hold are the node's whatever its record's identity, as
     * an open file's fork read them by node ID. */
    if (kind != 0 || rings_behind_taken(volume->server) > 0
            || !(dir_cache_find_node(volume, node, &parent, name, sizeof(name),
                                     &e) & DIR_CACHE_STAT)) {
        return 1;
    }

    /* The record's names alone: no request follows to take a wire form. */
    node_names(node, &e, parent, name, &t);

    if (ml_dirent_to_stat(volume, &t, &e, stbuf) != 0) {
        return 1;
    }

    /* Counted as the lookup of a name the cache answers */
    tally.hits = 1;
    tally.stat_hits = 1;
    dir_cache_add_tally(volume, &tally);
    return hidden_nlink(volume, node, 0, stbuf);
}

/*!
 * @brief Ask for an object's attributes by its node ID
 *
 * FPGetForkParms on an open fork or FPGetFileDirParms at a live record's
 * address; any other read answers on the worker.
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[in]  kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[in]  fh      the request's handle, or NULL
 * @param[out] a       the ask, in the caller's record
 * @param[in]  finish  the caller's finish, or NULL to wait
 * @param[in]  owner   its argument
 * @returns ML_ASK_ARMED, ML_ASK_SENT or ML_ASK_ANSWERED, or -EIO for a
 *          reconnect waited out that failed or a send that failed
 */
int ml_getattr_ask(struct afp_volume *volume, uint32_t node,
                   unsigned int kind, struct afp_file_info *fh,
                   struct ml_ask *a, void (*finish)(void *owner), void *owner)
{
    struct dir_cache_counts tally = { 0 };
    unsigned int filebitmap, dirbitmap;
    unsigned short forkid = 0;
    unsigned int session = 0;
    a->volume = volume;
    a->node = node;
    a->kind = kind;
    a->answered = 0;
    a->fork = 0;
    memset(&a->e, 0, sizeof(a->e));

    if (kind != 0 || rings_behind_taken(volume->server) > 0) {
        goto worker;
    }

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    a->fork = (unsigned char) getattr_fork(volume, node, fh, &forkid, &session,
                                           &a->t);

    if (a->fork) {
        a->sent = dir_cache_changes(volume);

        /* A request a new session refused unsent goes as no fork's, as the
         * worker's chooses again. */
        if (afp_getforkparms_ask(volume->server,
                                 afpc_dsi_fork(volume->server, session,
                                               forkid),
                                 fork_bitmap(volume, 0), &a->call, &a->e)
                != 0) {
            goto worker;
        }

        return ask_arm(a, finish, owner);
    }

    if (known_address(volume, node, 0, &a->t, &a->e) != ML_NODE_LIVE) {
        goto worker;
    }

    /* The address came from the cache, as a stat by path's walk counts. */
    tally.hits = 1;
    dir_cache_add_tally(volume, &tally);
    memset(&a->e, 0, sizeof(a->e));
    a->sent = dir_cache_changes(volume);

    if (afp_getfiledirparms_ask(volume, a->t.did, filebitmap, dirbitmap,
                                a->t.afp_name, &a->call, &a->e) != 0) {
        return -EIO;
    }

    return ask_arm(a, finish, owner);
worker:
    a->answered = 1;
    a->result = ml_getattr_node(volume, node, kind, fh, &a->st);
    return ML_ASK_ANSWERED;
}

/*!
 * @brief Answer a getattr from its ask's reply
 *
 * A finish sends nothing, so no object or another node ID answers -ESTALE
 * with no fallback; a fork's kFPParamErr is a close begun since its choice.
 *
 * @param[in,out] a      the ask, done or answered
 * @param[out]    stbuf  receives the attributes
 * @returns 0, or a negative errno
 */
int ml_getattr_answer(struct ml_ask *a, struct stat *stbuf)
{
    char name[AFPC_MAX_NAME_BYTES];
    unsigned int parent;
    int forked;
    int rc;

    if (a->answered) {
        *stbuf = a->st;
        return a->result;
    }

    rc = afp_call_wait(&a->call);
    /* The fork's own reply, whose parameters the node's records take */
    forked = a->fork && rc == kFPNoErr;

    if (a->fork && rc == kFPParamErr) {
        memset(&a->e, 0, sizeof(a->e));
        rc = dir_cache_find_node(a->volume, a->node, &parent, name,
                                 sizeof(name), &a->e) & DIR_CACHE_STAT
             ? kFPNoErr : kFPObjectNotFound;
    } else if (!a->fork) {
        /* The record, or the name's absence, as the worker's read stores */
        (void) dir_cache_fetched(a->volume, a->t.did, a->t.name, &a->e,
                                 a->sent, rc == kFPDirNotFound ? -ESTALE
                                 : ll_entry_errno(rc));
    }

    if (rc == kFPObjectNotFound || rc == kFPDirNotFound) {
        return -ESTALE;
    }

    if (rc != kFPNoErr) {
        return -ll_answer_errno(rc);
    }

    if (!(a->e.valid & kFPNodeIDBit) || a->e.cnid != a->node) {
        return -ESTALE;
    }

    if (forked) {
        dir_cache_fork_parameters(a->volume, &a->e, a->sent);
    }

    return hidden_nlink(a->volume, a->node,
                        ml_dirent_to_stat(a->volume, &a->t, &a->e, stbuf),
                        stbuf);
}

/*!
 * @brief Open a file's data fork, or a pseudo-file, by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[in]  kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[in]  flags   open(2) flags
 * @param[out] newfp   receives the open record of an open that succeeds,
 *                     which the caller releases after ml_close()
 * @returns 0, or a negative errno: -ESTALE where no object holds the number
 */
int ml_open_node(struct afp_volume *volume, uint32_t node, unsigned int kind,
                 int flags, struct afp_file_info **newfp)
{
    struct afp_file_info *fp;
    struct ml_target t;
    struct afp_dirent e;
    int src;
    int ret;
    memset(&t, 0, sizeof(t));

    if (kind) {
        if ((fp = fork_record_new()) == NULL) {
            return -ENOMEM;
        }

        /* The view's directory and the server icon stand for no object; a
         * resource fork's open compares its reply's node ID. */
        src = kind == AFP_META_APPLEDOUBLE || kind == AFP_META_SERVER_ICON
              ? ML_NODE_FOUND : choose_node(volume, node,
                                            kind == AFP_META_RESOURCE, &t, &e);
        fp->cnid = kind == AFP_META_RESOURCE ? node : 0;
        ret = src < 0 ? src : appledouble_open_kind(volume, &t, kind, flags, fp);

        if (node_retries(src, ret)) {
            fp->cnid = kind == AFP_META_RESOURCE ? node : 0;
            ret = find_node(volume, node, &t, &e);
            ret = ret ? ret : appledouble_open_kind(volume, &t, kind, flags, fp);
        }

        if (ret < 0) {
            fork_record_put(fp);
            return ret == -ENOENT && kind == AFP_META_RESOURCE ? -ESTALE : ret;
        }

        *newfp = fp;
        return 0;
    }

    if (writes_readonly(volume, flags)) {
        return -EROFS;
    }

    /* The open compares its reply's node ID before any truncation. */
    src = choose_node(volume, node, 1, &t, &e);
    ret = src < 0 ? src : open_record_at(volume, &t, flags, NULL, node, newfp);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : open_record_at(volume, &t, flags, NULL, node, newfp);
    }

    return ret == -ENOENT ? -ESTALE : ret;
}

/*!
 * @brief Set an object's mode, owner, group and modification time by node ID
 *
 * @param[in] volume  the volume
 * @param[in] node    the node ID
 * @param[in] which   ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
 * @param[in] mode    the mode, for ML_SET_MODE
 * @param[in] uid     the owner, for ML_SET_UID
 * @param[in] gid     the group, for ML_SET_GID
 * @param[in] mtime   the modification time, for ML_SET_MTIME
 * @returns 0, or a negative errno, as ml_setattr(); -ESTALE where no object
 *          holds the number
 */
int ml_setattr_node(struct afp_volume *volume, uint32_t node,
                    unsigned int which, mode_t mode, uid_t uid, gid_t gid,
                    time_t mtime)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src
              : ml_setattr_at(volume, &t, which, mode, uid, gid, mtime);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret
              : ml_setattr_at(volume, &t, which, mode, uid, gid, mtime);
    }

    return ret;
}

/*!
 * @brief Set the length of a file or a pseudo-file at its address
 *
 * @param[in] volume  the volume
 * @param[in] t       the file's directory and name
 * @param[in] kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[in] node    the node ID a fork's open compares
 * @param[in] offset  the new length
 * @returns 0, or a negative errno: -ENOENT for another object at the address
 */
static int truncate_kind_at(struct afp_volume *volume,
                            const struct ml_target *t, unsigned int kind,
                            uint32_t node, off_t offset)
{
    return kind ? appledouble_truncate_kind(volume, t, kind, node, offset)
           : ml_truncate_at(volume, t, node, offset);
}

/*!
 * @brief Set the length of a file, or of a pseudo-file, by its node ID
 *
 * @param[in] volume  the volume
 * @param[in] node    the node ID
 * @param[in] kind    the pseudo-file's AFP_META_* kind, or 0
 * @param[in] offset  the new length
 * @returns 0, or a negative errno, as ml_truncate(); -ESTALE where no object
 *          holds the number
 */
int ml_truncate_node(struct afp_volume *volume, uint32_t node,
                     unsigned int kind, off_t offset)
{
    struct ml_target t;
    struct afp_dirent e;
    int src;
    int ret;
    memset(&t, 0, sizeof(t));

    if (kind == AFP_META_APPLEDOUBLE || kind == AFP_META_SERVER_ICON) {
        return appledouble_truncate_kind(volume, &t, kind, 0, offset);
    }

    /* Each truncation opens a fork whose reply's node ID is compared, or
     * sends nothing, but a comment's, which goes by its name. */
    src = choose_node(volume, node, kind != AFP_META_COMMENT, &t, &e);
    ret = src < 0 ? src : truncate_kind_at(volume, &t, kind, node, offset);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : truncate_kind_at(volume, &t, kind, node, offset);
    }

    return ret == -ENOENT ? -ESTALE : ret;
}

/*!
 * @brief Read the target of a symbolic link by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the link's node ID
 * @param[out] buf     receives the target with its terminator
 * @param[in]  size    capacity of buf, at least 1
 * @returns 0, or a negative errno, as ml_readlink_at(); -ESTALE where no
 *          object holds the number
 */
int ml_readlink_node(struct afp_volume *volume, uint32_t node, char *buf,
                     size_t size)
{
    struct ml_target t;
    struct afp_dirent e;
    /* The link's open compares its reply's node ID. */
    int src = choose_node(volume, node, 1, &t, &e);
    int ret = src < 0 ? src : ml_readlink_at(volume, &t, node, buf, size);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_readlink_at(volume, &t, node, buf, size);
    }

    return ret;
}

/*!
 * @brief Read an extended attribute of an object by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[in]  name    the attribute's name, with or without user.
 * @param[out] value   receives the value
 * @param[in]  size    capacity of value, or 0 to ask the value's length
 * @returns as ml_getxattr(); -ESTALE where no object holds the number
 */
int ml_getxattr_node(struct afp_volume *volume, uint32_t node,
                     const char *name, void *value, size_t size)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src
              : ml_getxattr_at(volume, &t, node, name, value, size);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_getxattr_at(volume, &t, node, name, value, size);
    }

    return ret;
}

/*!
 * @brief Read an object's resource fork by its node ID, or its length
 *
 * @param[in]  volume    the volume
 * @param[in]  node      the node ID
 * @param[out] value     receives the bytes, or NULL
 * @param[in]  size      capacity of value; 0 asks for the length alone
 * @param[in]  position  offset in the fork of the first byte read
 * @returns as ml_getresourcefork_at(); -ESTALE where no object holds the
 *          number
 */
int ml_getresourcefork_node(struct afp_volume *volume, uint32_t node,
                            void *value, size_t size, off_t position)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src
              : ml_getresourcefork_at(volume, &t, node, value, size, position);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_getresourcefork_at(volume, &t, node, value, size,
                                                position);
    }

    return ret;
}

/*!
 * @brief Set an extended attribute of an object by its node ID
 *
 * @param[in] volume  the volume
 * @param[in] node    the node ID
 * @param[in] name    the attribute's name, with or without user.
 * @param[in] value   the value
 * @param[in] size    length of value
 * @param[in] flags   kXAttrCreate or kXAttrReplace, or 0
 * @returns as ml_setxattr(); -ESTALE where no object holds the number
 */
int ml_setxattr_node(struct afp_volume *volume, uint32_t node,
                     const char *name, const void *value, size_t size,
                     int flags)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src
              : ml_setxattr_at(volume, &t, node, name, value, size, flags);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_setxattr_at(volume, &t, node, name, value, size,
                                         flags);
    }

    return ret;
}

/*!
 * @brief Set an object's resource fork by its node ID as its extended attribute
 *
 * @param[in] volume    the volume
 * @param[in] node      the node ID
 * @param[in] value     bytes to write, or NULL when size is 0
 * @param[in] size      length of value
 * @param[in] position  offset in the fork to write at
 * @param[in] flags     kXAttrCreate, kXAttrReplace or 0
 * @returns as ml_setresourcefork_flags_at(); -ESTALE where no object holds
 *          the number
 */
int ml_setresourcefork_flags_node(struct afp_volume *volume, uint32_t node,
                                  const void *value, size_t size,
                                  off_t position, int flags)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src
              : ml_setresourcefork_flags_at(volume, &t, node, value, size,
                                            position, flags);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_setresourcefork_flags_at(volume, &t, node, value,
                                                      size, position, flags);
    }

    return ret;
}

/*!
 * @brief List the extended attributes of an object by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the node ID
 * @param[out] list    receives the names, each NUL-terminated
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @returns as ml_listxattr(); -ESTALE where no object holds the number
 */
static int ml_listxattr_node(struct afp_volume *volume, uint32_t node,
                             char *list, size_t size)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src : ml_listxattr_at(volume, &t, list, size);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_listxattr_at(volume, &t, list, size);
    }

    return ret;
}

/*!
 * @brief Answer an attribute's length query by node ID from the cache alone
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the object's node ID
 * @param[in]  name    the attribute's name, with or without user.
 * @param[out] answer  receives the value's length, or a negative errno
 * @returns 0 with the answer, or 1 where the server must answer
 */
int ml_getxattr_cached(struct afp_volume *volume, uint32_t node,
                       const char *name, int *answer)
{
    struct ml_target t;
    struct afp_dirent e;
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;

    if (is_resourcefork_xattr(name) || is_finderinfo_xattr(name)
            || known_address(volume, node, 0, &t, &e) <= 0) {
        return 1;
    }

    ret = getxattr_first(volume, name, is_root(&t), &afp_name, &afp_namelen);

    if (ret == 1) {
        ret = dir_cache_get_xattr(volume, t.did, t.name, afp_name, NULL, 0);

        if (ret == -1) {
            return 1;
        }
    }

    *answer = ret;
    return 0;
}

/*!
 * @brief Ask FPGetExtAttr for an attribute's length by its object's node ID
 *
 * The request goes at a live record's address, as its reply carries no node ID.
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the object's node ID
 * @param[in]  name    the attribute's name, with or without user.
 * @param[out] a       the ask, its info the caller's storage
 * @param[in]  finish  the caller's finish, or NULL to wait
 * @param[in]  owner   its argument
 * @returns ML_ASK_ARMED, ML_ASK_SENT or ML_ASK_ANSWERED, or -EIO for a
 *          reconnect waited out that failed or a send that failed
 */
int ml_getxattr_ask(struct afp_volume *volume, uint32_t node,
                    const char *name, struct ml_ask *a,
                    void (*finish)(void *owner), void *owner)
{
    const char *afp_name;
    unsigned short afp_namelen;
    int ret;
    a->volume = volume;
    a->node = node;
    a->answered = 0;

    if (is_resourcefork_xattr(name) || is_finderinfo_xattr(name)
            || known_address(volume, node, 0, &a->t, &a->e) <= 0) {
        a->answered = 1;
        a->result = ml_getxattr_node(volume, node, name, NULL, 0);
        return ML_ASK_ANSWERED;
    }

    /* A value stored since the cached test answers. */
    ret = getxattr_first(volume, name, is_root(&a->t), &afp_name,
                         &afp_namelen);
    ret = ret != 1 ? ret : dir_cache_get_xattr(volume, a->t.did, a->t.name,
                                               afp_name, NULL, 0);

    if (ret != -1) {
        a->answered = 1;
        a->result = ret;
        return ML_ASK_ANSWERED;
    }

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    /* The finish outlives the kernel's name. */
    a->xnamelen = afp_namelen;
    memcpy(a->xname, afp_name, afp_namelen);
    a->xname[afp_namelen] = '\0';
    /* The value comes with the length, for the value's question. */
    a->info->maxsize = AFP_EXTATTR_DATA_MAX;
    a->info->size = 0;
    a->info->copied = 0;
    a->sent = dir_cache_changes(volume);

    if (afp_getextattr_ask(volume, a->t.did, a->info->maxsize, a->t.afp_name,
                           a->xnamelen, a->xname, &a->call, a->info) != 0) {
        return -EIO;
    }

    return ask_arm(a, finish, owner);
}

/*!
 * @brief Answer an attribute's length query from its ask's reply
 *
 * A finish sends nothing, so no object answers -ESTALE with no fallback.
 *
 * @param[in,out] a  the ask, done or answered
 * @returns the value's length, or a negative errno
 */
int ml_getxattr_answer(struct ml_ask *a)
{
    int ret;

    if (a->answered) {
        return a->result;
    }

    ret = xattr_from_reply(a->volume, &a->t, a->xname,
                           afp_call_wait(&a->call), a->info, a->sent, NULL,
                           0);
    return ret == -ENOENT ? -ESTALE : ret;
}

/*!
 * @brief Ask FPListExtAttrs for an object's attribute names by its node ID
 *
 * The request goes at a live record's address, as its reply carries no node ID.
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the object's node ID
 * @param[out] list    receives the names where the worker answers
 * @param[in]  size    capacity of list, or 0 to ask the list's length
 * @param[out] a       the ask, its info the caller's storage
 * @param[in]  finish  the caller's finish, or NULL to wait
 * @param[in]  owner   its argument
 * @returns ML_ASK_ARMED, ML_ASK_SENT or ML_ASK_ANSWERED, or -EIO for a
 *          reconnect waited out that failed or a send that failed
 */
int ml_listxattr_ask(struct afp_volume *volume, uint32_t node, char *list,
                     size_t size, struct ml_ask *a,
                     void (*finish)(void *owner), void *owner)
{
    a->volume = volume;
    a->node = node;
    a->answered = 0;

    if (known_address(volume, node, 0, &a->t, &a->e) <= 0) {
        a->answered = 1;
        a->result = ml_listxattr_node(volume, node, list, size);
        return ML_ASK_ANSWERED;
    }

    if (!(volume->attributes & kSupportsExtAttrs) || is_root(&a->t)) {
        a->answered = 1;
        a->result = 0;
        return ML_ASK_ANSWERED;
    }

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    /* The whole list: the names' prefixes can make the kernel's larger. */
    a->info->maxsize = AFP_EXTATTR_LIST_MAX;
    a->info->size = 0;
    a->info->copied = 0;

    if (afp_listextattr_ask(volume, a->t.did, a->t.afp_name, &a->call,
                            a->info) != 0) {
        return -EIO;
    }

    return ask_arm(a, finish, owner);
}

/*!
 * @brief Answer an attribute list from its ask's reply
 *
 * A finish sends nothing, so no object answers -ESTALE with no fallback.
 *
 * @param[in,out] a     the ask, done or answered
 * @param[out]    list  receives the names, each NUL-terminated, the list
 *                      the ask was given
 * @param[in]     size  capacity of list, or 0 to ask the list's length
 * @returns the list's length, or a negative errno
 */
int ml_listxattr_answer(struct ml_ask *a, char *list, size_t size)
{
    int ret;

    if (a->answered) {
        return a->result;
    }

    ret = names_from_reply(a->volume, &a->t, afp_call_wait(&a->call), a->info,
                           list, size);
    return ret == -ENOENT ? -ESTALE : ret;
}

/*!
 * @brief Remove an extended attribute of an object by its node ID
 *
 * @param[in] volume  the volume
 * @param[in] node    the node ID
 * @param[in] name    the attribute's name, with or without user.
 * @returns as ml_removexattr(); -ESTALE where no object holds the number
 */
int ml_removexattr_node(struct afp_volume *volume, uint32_t node,
                        const char *name)
{
    struct ml_target t;
    struct afp_dirent e;
    int src = choose_node(volume, node, 0, &t, &e);
    int ret = src < 0 ? src : ml_removexattr_at(volume, &t, node, name);

    if (node_retries(src, ret)) {
        ret = find_node(volume, node, &t, &e);
        ret = ret ? ret : ml_removexattr_at(volume, &t, node, name);
    }

    return ret;
}

/*!
 * @brief The parent folder of a folder by its node ID
 *
 * @param[in]  volume  the volume
 * @param[in]  node    the folder's node ID
 * @param[out] parent  receives the parent's node ID
 * @returns 0, or a negative errno: -ESTALE where no folder holds the number
 */
int ml_parent_node(struct afp_volume *volume, uint32_t node, uint32_t *parent)
{
    char name[AFPC_MAX_NAME_BYTES];
    struct afp_dirent e;
    int rc;

    if (node == AFP_ROOT_DID) {
        *parent = AFP_ROOT_DID;
        return 0;
    }

    memset(&e, 0, sizeof(e));

    if ((dir_cache_find_node(volume, node, parent, name, sizeof(name), &e)
            & DIR_CACHE_DID)
            && (*parent = record_parent(node, *parent, &e)) >= AFP_ROOT_DID) {
        return 0;
    }

    if (ll_wait_out_reconnect(volume) != 0) {
        return -EIO;
    }

    memset(&e, 0, sizeof(e));
    rc = afp_getfiledirparms(volume, node, 0, kFPParentDirIDBit, "", &e);

    if (rc == kFPObjectNotFound || rc == kFPObjectTypeErr) {
        return -ESTALE;
    }

    if (rc != kFPNoErr) {
        return -ll_answer_errno(rc);
    }

    if (!(e.valid & kFPParentDirIDBit)) {
        return -EIO;
    }

    /* The root's parent is the volume's, which no object is. */
    *parent = e.parent_did < AFP_ROOT_DID ? AFP_ROOT_DID : e.parent_did;
    return 0;
}

/*!
 * @brief List a folder by its node ID
 *
 * A folder whose ID names nothing forgets its record and its parents', so
 * that a walk of its path asks the server for each folder again.
 *
 * @param[in]     volume  the volume
 * @param[in]     node    the folder's node ID
 * @param[in,out] l       the listing the entries join, zeroed by the caller;
 *                        empty when the listing fails
 * @returns 0, or a negative errno: -ESTALE where no folder holds the number
 */
int ml_list_node(struct afp_volume *volume, uint32_t node,
                 struct afp_listing *l)
{
    struct ml_target t;
    int ret;
    memset(&t, 0, sizeof(t));
    t.did = node;
    ret = ml_list_directory_at(volume, &t, l);

    if (ret != -ENOENT) {
        return ret;
    }

    for (unsigned int steps = 0; node > AFP_ROOT_DID && steps < ML_WALK_MAX;
            steps++) {
        char name[AFPC_MAX_NAME_BYTES];
        struct afp_dirent e;
        unsigned int parent;
        memset(&e, 0, sizeof(e));

        if (!dir_cache_find_node(volume, node, &parent, name, sizeof(name),
                                 &e)) {
            break;
        }

        dir_cache_remove(volume, parent, name);
        node = record_parent(node, parent, &e);
    }

    return -ESTALE;
}
