/*
    lowlevel.c: some functions that abstract common operations; used
	so the same code can be used between meta and normal files

    Copyright (C) 2008 Alex deVries <alexthepuffin@gmail.com>
    Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief Requests on a name in a directory or on an open data or resource fork
 *
 * The low level of libafpclient (ll_*).
 * Lanes: data, metadata, directory.
 * Northbound: the mid level.
 * Southbound: the protocol layer.
 */

#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <limits.h>
#include <time.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "ahead.h"
#include "behind.h"
#include "codepage.h"
#include "compat.h"
#include "did.h"
#include "dsi.h"
#include "forklist.h"
#include "lowlevel.h"
#include "resource.h"
#include "utils.h"

/*!
 * @brief The bitmap bit of a fork's length
 *
 * AFP 3 carries a length in 64 bits; AirPort Extreme 7.1.1 crashes on an
 * AFP 3 request with the 32-bit bit.
 *
 * @param[in] volume    volume of the fork
 * @param[in] resource  1 for the resource fork, 0 for the data fork
 * @returns kFPExtRsrcForkLenBit or kFPExtDataForkLenBit from AFP 3.0, the
 *          32-bit bits before it
 */
static unsigned int fork_length_bit(const struct afp_volume *volume,
                                    int resource)
{
    if (volume->server->using_version->av_number < 30) {
        return resource ? kFPRsrcForkLenBit : kFPDataForkLenBit;
    }

    return resource ? kFPExtRsrcForkLenBit : kFPExtDataForkLenBit;
}

/* A range another user holds is tried this many times, this far apart, as is
 * a deny-write volume's open for writing that a deny conflict refuses while
 * the volume holds another writer of the fork. */
#define AFP_LOCK_TRIES 10
#define AFP_LOCK_RETRY_NSEC 50000000L

/* Whether the calling thread's opens for writing deny other writers. */
static _Thread_local int thread_denies_writers;

/*!
 * @brief Lock or unlock a byte range of an open fork
 *
 * @param[in] volume  volume of the fork
 * @param[in] flag    ByteRangeLock_Lock or ByteRangeLock_Unlock
 * @param[in] forkid  the open fork
 * @param[in] offset  start of the range
 * @param[in] size    bytes of the range
 * @returns the server's AFP result, or afpc_dsi_send()'s error when the
 *          request fails
 */
static int byte_range(struct afp_volume * volume, unsigned char flag,
                      unsigned short forkid, uint64_t offset, uint64_t size)
{
    uint64_t generated_offset;

    if (volume->server->using_version->av_number < 30) {
        uint32_t generated_offset32;
        /* ll_write() refuses an AFP 2 range past AFP_MAX_AFP2_FILESIZE. */
        return afp_byterangelock(volume, flag, forkid, (uint32_t) offset,
                                 (uint32_t) size, &generated_offset32);
    }

    return afp_byterangelockext(volume, flag, forkid, offset, size,
                                &generated_offset);
}

/*!
 * @brief Unlock a byte range of an open fork
 *
 * @param[in] volume         volume of the fork
 * @param[in] fp             the open fork's record
 * @param[in] offset         start of the range
 * @param[in] sizetorequest  bytes of the range
 * @returns 0, or -EIO when the server does not release the range
 */
int ll_handle_unlocking(struct afp_volume * volume,
                        const struct afp_file_info *fp,
                        uint64_t offset, uint64_t sizetorequest)
{
    if (volume->extra_flags & VOLUME_EXTRA_FLAGS_NO_LOCKING) {
        return 0;
    }

    return byte_range(volume, ByteRangeLock_Unlock, fork_number(volume, fp),
                      offset, sizetorequest) == kFPNoErr ? 0 : -EIO;
}

/*!
 * @brief Lock a fork's byte range, retrying while another user holds any of it
 *
 * @param[in] volume         volume of the fork
 * @param[in] fp             the open fork's record
 * @param[in] offset         start of the range
 * @param[in] sizetorequest  bytes of the range
 * @returns 0, -EBUSY when the range stays held through every try, -ENOLCK
 *          when the server has no lock left, or -EIO for another answer or
 *          a request that fails
 */
int ll_handle_locking(struct afp_volume * volume,
                      const struct afp_file_info *fp,
                      uint64_t offset, uint64_t sizetorequest)
{
    struct timespec retry = { 0, AFP_LOCK_RETRY_NSEC };
    int result = 0;

    if (volume->extra_flags & VOLUME_EXTRA_FLAGS_NO_LOCKING) {
        return 0;
    }

    for (int tries = 0; tries < AFP_LOCK_TRIES; tries++) {
        if (tries > 0) {
            nanosleep(&retry, NULL);
        }

        switch (byte_range(volume, ByteRangeLock_Lock, fork_number(volume, fp),
                           offset, sizetorequest)) {
        case kFPNoErr:
            return 0;

        case kFPNoMoreLocks:
            result = -ENOLCK;
            break;

        /* Some or all of the range is locked by another user. */
        case kFPLockErr:
            result = -EBUSY;
            break;

        default:
            return -EIO;
        }
    }

    return result;
}




/*!
 * @brief Tell the cache and the windows that an open fork's file changed
 *
 * The file's node ID finds it under names another session's rename gave it;
 * without one, only the name its record holds is forgotten.
 *
 * @param[in,out] volume  volume of the fork
 * @param[in]     fp      the open fork
 */
void ll_fork_changed(struct afp_volume *volume,
                     const struct afp_file_info *fp)
{
    struct ml_target t;
    unsigned int cnid = fork_names(volume, fp, &t);
    dir_cache_invalidate(volume, t.did, t.name, cnid);
    read_ahead_changed(volume, t.did, t.name, cnid);
}

/*!
 * @brief Set an open fork's length with FPSetForkParms
 *
 * @param[in] volume  volume of the fork
 * @param[in] fp      the open fork
 * @param[in] size    the new length
 * @returns 0, or a positive errno
 */
int ll_setfork_size(struct afp_volume * volume, struct afp_file_info *fp,
                    uint64_t size)
{
    int resource = fp->resource == AFP_META_RESOURCE;
    unsigned int bitmap;
    int ret;

    if (volume->server->using_version->av_number < 30
            && size > AFP_MAX_AFP2_FILESIZE) {
        return EFBIG;
    }

    /* Bytes the file's forks hold would land after the change of length. */
    if (write_behind_drain_file(volume, fp)) {
        return EIO;
    }

    bitmap = fork_length_bit(volume, resource);
    ret = afp_setforkparms(volume, fork_number(volume, fp),
                           (unsigned short) bitmap, size);
    /* Forget whatever the answer, as afpd may refuse after cutting the fork. */
    ll_fork_changed(volume, fp);

    /* How far the data fork landed holds through a cut of the resource fork
     * or one the server refused. */
    if (!resource && (ret == kFPNoErr || afpc_dsi_unanswered(ret))) {
        write_behind_cut(volume, fp);
    }

    switch (ret) {
    case kFPNoErr:
        break;

    case kFPAccessDenied:
        ret = EACCES;
        break;

    case kFPVolLocked:
        ret = EROFS;
        break;

    case kFPLockErr:
        ret = EBUSY;
        break;

    case kFPDiskFull:
        ret = ENOSPC;
        break;

    default:
        ret = EIO;
    }

    return ret;
}


/*!
 * @brief Map the answer of a soft FPCreateFile to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0 for a file the create made, or a positive errno
 */
static int ll_createfile_errno(int rc)
{
    switch (rc) {
    /* afpd answers a directory at the name with kFPObjectTypeErr. */
    case kFPObjectExists:
    case kFPObjectTypeErr:
        return EEXIST;

    case kFPDiskFull:
        return ENOSPC;

    case kFPFileBusy:
        return EBUSY;

    default:
        return ll_answer_errno(rc);
    }
}

/*!
 * @brief Create a file with a soft FPCreateFile
 *
 * A soft create leaves a file at the name as it is, where a hard create
 * would empty it.
 *
 * @param[in] volume    volume of the file
 * @param[in] did       directory of the file
 * @param[in] basename  AFP name of the file in did
 * @returns 0 for a file this call made, -EEXIST for a name a file or a
 *          directory holds, or another negative errno
 */
int ll_createfile(struct afp_volume * volume, unsigned int did,
                  char *basename)
{
    return -ll_createfile_errno(afp_createfile(volume, kFPSoftCreate, did,
                                               basename));
}

/*!
 * @brief Map the answer of an FPOpenFork to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0 for kFPNoErr, or a positive errno: EACCES for a refused open,
 *          ENOENT, EPERM for a locked file, EROFS, EISDIR for a directory,
 *          EMFILE, EBUSY for a deny conflict, ETIMEDOUT for a request whose
 *          wait expired, or EIO for another answer or a failed request
 */
int ll_openfork_errno(int rc)
{
    switch (rc) {
    case kFPNoErr:
        return 0;

    /* afpd answers a write open that EACCES refuses with kFPLockErr. */
    case kFPAccessDenied:
    case kFPLockErr:
        return EACCES;

    case kFPObjectNotFound:
        return ENOENT;

    case kFPObjectLocked:
        return EPERM;

    case kFPVolLocked:
        return EROFS;

    case kFPObjectTypeErr:
        return EISDIR;

    case kFPTooManyFilesOpen:
        return EMFILE;

    case kFPDenyConflict:
        return EBUSY;

    /* A request whose wait expired may still be carried out. */
    case ETIMEDOUT:
        return ETIMEDOUT;

    default:
        return EIO;
    }
}

/*!
 * @brief Map an answer about a file or a directory to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0 for kFPNoErr, or a positive errno: EACCES, ENOENT, EROFS, or
 *          EIO for another answer or a request without one
 */
int ll_answer_errno(int rc)
{
    switch (rc) {
    case kFPNoErr:
        return 0;

    case kFPAccessDenied:
        return EACCES;

    case kFPObjectNotFound:
        return ENOENT;

    case kFPVolLocked:
        return EROFS;

    default:
        return EIO;
    }
}

/*!
 * @brief Map the answer to a write to an errno
 *
 * @param[in] rc  the answer, or the request's failure
 * @returns 0 for kFPNoErr, else a positive errno
 */
int ll_write_errno(int rc)
{
    switch (rc) {
    case kFPNoErr:
        return 0;

    case kFPAccessDenied:
        return EACCES;

    case kFPDiskFull:
        return ENOSPC;

    case kFPLockErr:
        return EBUSY;

    default:
        return EIO;
    }
}

/*!
 * @brief Make the calling thread's opens for writing deny other writers
 *
 * afpsld's command threads take their client's mode, as the volumes of a
 * session are every client's.
 *
 * @param[in] deny  1 to deny other writers, 0 not
 */
void ll_set_thread_deny_write(int deny)
{
    thread_denies_writers = deny;
}

/*!
 * @brief Give the access mode of a fork that is open for writing
 *
 * The fork opens for reading and writing, and refuses other opens for
 * writing when the volume or the calling thread asks for it.
 *
 * @param[in] volume  volume of the fork
 * @returns the access mode for afp_openfork()
 */
unsigned char ll_write_access(const struct afp_volume * volume)
{
    return AFP_OPENFORK_ALLOWREAD | AFP_OPENFORK_ALLOWWRITE
           | (((volume->extra_flags & VOLUME_EXTRA_FLAGS_DENY_WRITE)
               || thread_denies_writers) ? AFP_OPENFORK_DENYWRITE : 0);
}

/*!
 * @brief Take an open's answer into the fork's record and the volume's list
 *
 * The caller holds the volume's open lock.
 *
 * @param[in]     volume   volume of the fork
 * @param[in,out] fp       the fork's record, which an open that succeeded
 *                         fills in
 * @param[in]     bitmap   the parameters the open's reply carries
 * @param[in]     dsi_ret  the open's result, kFPNoErr for a fork to list
 * @returns dsi_ret, or kFPMiscErr for a fork whose session has ended since
 */
static int take_open(struct afp_volume *volume, struct afp_file_info *fp,
                     unsigned short bitmap, int dsi_ret)
{
    if (dsi_ret != kFPNoErr) {
        return dsi_ret;
    }

    if ((bitmap & kFPExtDataForkLenBit)
            && dir_cache_check_open(volume, fp->did, fp->name, fp->cnid,
                                    fp->size)) {
        fp->stale = 1;
    }

    return add_opened_fork(volume, fp) != 0 ? kFPMiscErr : kFPNoErr;
}

/*!
 * @brief Create the file fp names, sending its open with the create where it
 *        can
 *
 * The caller holds no lock of the volume.
 *
 * @param[in]     volume   volume of the file
 * @param[in,out] fp       the fork to open, its access set; an open sent with
 *                         the create fills it in and lists it
 * @param[in]     flags    open(2) flags
 * @param[in]     aflags   the open's access mode
 * @param[in]     bitmap   the parameters the open's reply carries
 * @param[out]    created  receives 1 for a file this call made, 0 otherwise
 * @param[out]    dsi_ret  receives the open's result, or -EAGAIN for an open
 *                         still to send
 * @returns 0 for a file made or, without O_EXCL, found, or the positive errno
 *          that fails the open(2)
 */
static int create_fork(struct afp_volume *volume, struct afp_file_info *fp,
                       int flags, unsigned char aflags, unsigned short bitmap,
                       int *created, int *dsi_ret)
{
    int results[2] = { 0, -EAGAIN };
    int rc;
    int failed;
    /* An open that denies writers follows the create's answer: a fork opened
     * behind a create left unanswered is one the client never learns of. */
    int flight = !fp->resource
                 && volume->server->using_version->av_number >= 30
                 && !(aflags & AFP_OPENFORK_DENYWRITE);

    if (!flight) {
        results[0] = afp_createfile(volume, kFPSoftCreate, fp->did,
                                    fp->basename);
    } else {
        pthread_rwlock_rdlock(&volume->open_lock);
        afp_createfile_open(volume, fp->did, fp->basename, aflags, bitmap,
                            fp, results);
    }

    rc = ll_createfile_errno(results[0]);
    failed = rc != 0 && (rc != EEXIST || (flags & O_EXCL));

    /* A taken name only ends a cached absence, as nothing changed; any
     * other answer may have put a new object there. */
    if (rc == EEXIST) {
        dir_cache_invalidate(volume, fp->did, fp->name, 0);
    } else {
        dir_cache_remove(volume, fp->did, fp->name);
    }

    if (flight) {
        /* A failed create leaves no fork: close the one its open opened. */
        if (results[1] == kFPNoErr && failed) {
            close_fork(volume, fp);
        } else if (results[1] == kFPObjectNotFound) {
            /* A server may carry the open out before its create. */
            results[1] = -EAGAIN;
        } else {
            results[1] = take_open(volume, fp, bitmap, results[1]);
        }

        pthread_rwlock_unlock(&volume->open_lock);
    }

    *created = rc == 0;
    *dsi_ret = results[1];
    return failed ? rc : 0;
}

/*!
 * @brief Open the data or resource fork that fp names
 *
 * O_CREAT's soft create fails O_EXCL for a name taken; an open the server
 * refuses removes the file it made, but for a deny conflict, which leaves it
 * to the client that holds it open, and one finding no file, or a folder,
 * forgets the name. An open for writing takes the access mode
 * ll_write_access() gives.
 * On a volume that denies a second writer and holds another fork of the
 * file's kind open for writing, whose release may still be on its way, an
 * open for writing that a deny conflict refuses is tried again, as a lock
 * is; otherwise the conflict is another client's, and the refusal is final.
 *
 * @param[in]     volume  volume of the file
 * @param[in]     path    unused
 * @param[in]     flags   open(2) flags
 * @param[in,out] fp      the fork to open with its directory, name, and fork
 *                        type set, and the open fills in the rest
 * @returns 0, or a negative errno
 */
int ll_open(struct afp_volume * volume,
            const char *path _U_, int flags,
            struct afp_file_info *fp)
{
    int ret;
    int dsi_ret = -EAGAIN;
    int rc;
    int created = 0;
    unsigned int resource = fp->resource;
    unsigned short bitmap = 0;
    unsigned char aflags = 0;
    struct timespec retry = { 0, AFP_LOCK_RETRY_NSEC };
    int open_tries = 1;
    /* O_RDONLY is 0, so we need to check access mode bits properly */
    int access_mode = flags & O_ACCMODE;

    if (access_mode == O_RDONLY) {
        aflags |= AFP_OPENFORK_ALLOWREAD;
    } else if (access_mode == O_WRONLY) {
        /* Always request read+write even for O_WRONLY. macOS AFP always opens
         * forks with AccessMode=0x0003 (Read|Write) when writing; Time Capsule
         * returns kFPMiscErr on FPWriteExt if the fork was opened write-only. */
        aflags |= ll_write_access(volume);
    } else if (access_mode == O_RDWR) {
        aflags |= ll_write_access(volume);
    }

    if ((aflags & AFP_OPENFORK_ALLOWWRITE) &&
            (volume_is_readonly(volume))) {
        ret = EROFS;
        goto error;
    }

    /* The open reports the data fork's length, which bounds a flush's wait,
     * and the node ID that server copies, windows and writes behind go by. */
    if (!resource && afp_server_reports_fork_length(volume->server)) {
        bitmap = kFPExtDataForkLenBit;
    }

    if (!resource && (afp_server_copies_files(volume->server)
                      || volume->readahead >= 1 || volume->writebehind >= 1)) {
        bitmap |= kFPNodeIDBit;
    }

    /* add_opened_fork() counts a writable fork as it lists it. */
    fp->sync = (flags & O_SYNC) != 0;
    fp->writable = (aflags & AFP_OPENFORK_ALLOWWRITE) ? 1 : 0;
    fp->fork_access = aflags;
    fp->dirty = 0;

    /* O_NONBLOCK, O_ASYNC, O_APPEND and O_NOATIME need nothing of the open:
     * each write says whether it appends, and AFP keeps no access time. */
    if (flags & O_CREAT) {
        ret = create_fork(volume, fp, flags, aflags, bitmap, &created,
                          &dsi_ret);

        if (ret != 0) {
            goto error;
        }
    }

    if (volume->server->using_version->av_number < 30) {
        struct afp_dirent entry;
        rc = afp_getfiledirparms(volume, fp->did, kFPNodeIDBit
                                 | fork_length_bit(volume, resource), 0,
                                 fp->basename, &entry);
        ret = ll_answer_errno(rc);

        if (!ret && entry.isdir) {
            ret = EISDIR;
        }

        if (ret) {
            goto error;
        }

        /* The read's AFP 2 bound weighs size, which a truncation keeps for
         * either fork. */
        fp->size = resource ? entry.resourcesize : entry.size;
        fp->cnid = entry.cnid;

        if (!resource && dir_cache_check_open(volume, fp->did, fp->name,
                                              fp->cnid, fp->size)) {
            fp->stale = 1;
        }
    }

    /* The kernel sends a file's release after its close(2) returns, so an
     * open for writing on a mount that denies a second writer can meet the
     * deny-write mode of the mount's own writer of the file, listed until
     * its close is answered. */
    if ((aflags & AFP_OPENFORK_ALLOWWRITE)
            && (volume->extra_flags & VOLUME_EXTRA_FLAGS_DENY_WRITE)
            && other_writer_open(volume, fp)) {
        open_tries = AFP_LOCK_TRIES;
    }

    for (int tries = 0; tries < open_tries; tries++) {
        if (tries > 0) {
            nanosleep(&retry, NULL);
        } else if (dsi_ret != -EAGAIN) {
            /* The open went with the create. */
            break;
        }

        pthread_rwlock_rdlock(&volume->open_lock);
        dsi_ret = take_open(volume, fp, bitmap,
                            afp_openfork(volume, resource ? 1 : 0, fp->did,
                                         aflags, bitmap, fp->basename, fp));
        pthread_rwlock_unlock(&volume->open_lock);

        if (dsi_ret != kFPDenyConflict) {
            break;
        }
    }

    ret = ll_openfork_errno(dsi_ret);

    if (ret) {
        goto error;
    }

    /* A file this open created is empty already. */
    if ((flags & O_TRUNC) && !created) {
        ret = ll_setfork_size(volume, fp, 0);

        if (ret != 0) {
            /* The caller frees the record: the fork closes and the record
             * leaves the list first. */
            close_fork(volume, fp);
            remove_opened_fork(volume, fp);
            goto error;
        }

        /* A truncation changes the fork as a write does. */
        fp->size = 0;
        fp->dirty = 1;
    }

    fp->created = created != 0;
    return 0;
error:
    /* The server may still open an unanswered fork, and a deny conflict
     * leaves the file to the client that holds it open: the file stays. */
    fp->created = created && (ret == ETIMEDOUT || ret == EBUSY);

    if (ret == ENOENT || ret == EISDIR) {
        /* No file holds the name, or a folder does: the record goes, and
         * FPDelete would remove what another client put there. */
        dir_cache_remove(volume, fp->did, fp->name);
    } else if (created && !fp->created) {
        afp_delete(volume, fp->did, fp->basename);
        dir_cache_remove(volume, fp->did, fp->name);
    }

    return -ret;
}


/*!
 * @brief Whether an AFP 2 fork reaches past an offset
 *
 * A held length that ends by the offset is asked again, as another client can
 * grow the fork; afpd's 0xFFFFFFFF stands for that length or more.
 *
 * @param[in] volume  volume of the fork
 * @param[in] fp      the open fork, whose directory and name the query names
 * @param[in] offset  the offset
 * @returns 1 when the fork reaches past offset, 0 when it ends at or before
 *          it, or a negative errno when the query fails
 */
static int afp2_fork_reaches(struct afp_volume * volume,
                             struct afp_file_info * fp, uint64_t offset)
{
    struct afp_dirent now;
    uint64_t length = fp->size;
    int ret;

    if (length <= offset && length < UINT32_MAX) {
        struct ml_target t;
        (void) fork_names(volume, fp, &t);
        memset(&now, 0, sizeof(now));
        ret = afp_getfiledirparms(volume, t.did,
                                  fork_length_bit(volume, fp->resource), 0,
                                  t.afp_name, &now);

        if (ret != kFPNoErr) {
            return -ll_answer_errno(ret);
        }

        length = fp->resource ? now.resourcesize : now.size;
    }

    return length > offset || length >= UINT32_MAX;
}

/*!
 * @brief Read from an open fork, a quantum per request
 *
 * Flushes the file's other dirty forks of its kind first on an Apple server.
 * Only kFPEOFErr marks the end, or on AFP 2 the fork's length past the bound.
 *
 * @param[in]     volume  volume of the fork
 * @param[out]    buf     receives the bytes
 * @param[in]     size    capacity of buf, of which the read uses up to
 *                        INT_MAX
 * @param[in]     offset  byte offset to read from
 * @param[in,out] fp      the open fork
 * @param[out]    eof     set to 1 when the read reaches the end of the fork
 * @returns bytes read, or a negative errno, -EIO for a handle without a fork
 *          or a request that fails otherwise, -EOVERFLOW for an AFP 2 read
 *          that starts past AFP_MAX_AFP2_FILESIZE in a longer fork
 */
int ll_read(struct afp_volume * volume,
            char *buf, size_t size, off_t offset,
            struct afp_file_info *fp, int *eof)
{
    size_t totalsize = 0;
    int ret = 0;
    int rc;
    unsigned int quantum = volume->server->quantum;
    struct afp_rx_buffer buffer;
    *eof = 0;

    if (!fp) {
        return -EBADF;
    }

    /* Fork 0: a server-side copy keeps the handle's fork closed, or leaves
     * the handle without one. */
    if (__atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0) {
        return -EIO;
    }

    if (size == 0) {
        return 0;
    }

    if (size > (size_t)INT_MAX) {
        size = INT_MAX;
    }

    if (offset < 0) {
        return -EINVAL;
    }

    /* As a compatibility measure for Apple servers, Time Capsule included, a
     * read first flushes the file's other dirty forks of this kind. */
    if (afp_server_is_apple(volume->server)) {
        flush_dirty_forks_for_file(volume, fp);
    }

    if (quantum == 0) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "ll_read: quantum is 0, cannot read");
        return -EIO;
    }

    /* No AFP 2 request passes the bound: a read stops there, and one past
     * it fails in a fork that reaches further. */
    if (volume->server->using_version->av_number < 30) {
        if ((uint64_t) offset > AFP_MAX_AFP2_FILESIZE) {
            ret = afp2_fork_reaches(volume, fp, (uint64_t) offset);

            if (ret < 0) {
                return ret;
            }

            *eof = !ret;
            return ret ? -EOVERFLOW : 0;
        }

        if (size > AFP_MAX_AFP2_FILESIZE - (uint64_t) offset + 1) {
            size = (size_t)(AFP_MAX_AFP2_FILESIZE - (uint64_t) offset + 1);
        }
    }

    while (totalsize < size) {
        size_t remaining = size - totalsize;
        size_t chunksize = min((size_t)quantum, remaining);
        uint64_t read_offset = (uint64_t)offset + totalsize;
        buffer.data = buf + totalsize;
        buffer.maxsize = (unsigned int)chunksize;
        buffer.size = 0;
        buffer.errorcode = 0;

        if (volume->server->using_version->av_number < 30) {
            rc = afp_read(volume, fork_number(volume, fp),
                          (uint32_t)read_offset, (uint32_t)chunksize,
                          &buffer);
        } else {
            rc = afp_readext(volume, fork_number(volume, fp), read_offset,
                             (uint64_t)chunksize, &buffer);
        }

        switch (rc) {
        case kFPAccessDenied:
            ret = EACCES;
            goto error;

        case kFPLockErr:
            ret = EBUSY;
            goto error;

        case kFPEOFErr:
            *eof = 1;
            totalsize += buffer.size;
            goto done;

        case kFPNoErr:
            break;

        default:
            /* Any other error, or a request that timed out or never left,
             * reads nothing. A short count would read as the file's end. */
            ret = EIO;
            goto error;
        }

        if (buffer.size == 0) {
            break;
        }

        /* A short successful AFP read is not EOF.  In particular, Classic
         * Mac OS AFP servers may cap a kFPNoErr reply below the requested
         * count. Continue from the returned offset; only an explicit
         * kFPEOFErr above establishes EOF. */
        totalsize += buffer.size;
    }

done:
    return (int)totalsize;
error:
    return -ret;
}




/*!
 * @brief The parameters a lookup and a listing read for each object
 *
 * The same bits for both, so a listing's entry fills the cache as a
 * lookup's reply does.
 *
 * @param[in]  volume      volume of the objects
 * @param[out] filebitmap  receives the file bitmap
 * @param[out] dirbitmap   receives the directory bitmap
 */
static void ll_entry_bitmaps(const struct afp_volume *volume,
                             unsigned int *filebitmap,
                             unsigned int *dirbitmap)
{
    *filebitmap = kFPAttributeBit | kFPParentDirIDBit | kFPCreateDateBit
                  | kFPModDateBit | kFPFinderInfoBit | kFPNodeIDBit;
    *dirbitmap = *filebitmap | kFPOffspringCountBit;
    *filebitmap |= fork_length_bit(volume, 0) | fork_length_bit(volume, 1);

    if (volume->extra_flags & VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX) {
        *filebitmap |= kFPUnixPrivsBit;
        *dirbitmap |= kFPUnixPrivsBit;
    } else {
        *dirbitmap |= kFPOwnerIDBit | kFPGroupIDBit;
    }
}

/*!
 * @brief Convert a name to the volume's wire form, within its limits
 *
 * @param[in]  volume    volume of the name
 * @param[in]  name      the name, in the UNIX form
 * @param[out] afp_name  receives the wire form, AFPC_MAX_NAME_BYTES long
 * @returns 0, -EINVAL for a name the volume's encoding does not hold, a
 *          Mac Roman one past 255 bytes included,
 *          -ENAMETOOLONG for one the volume refuses or whose wire form
 *          outgrows afp_name, or -ENOMEM
 */
int ll_wire_name(const struct afp_volume *volume, const char *name,
                 char *afp_name)
{
    if (convert_path_to_afp(volume->path_encoding, afp_name, name,
                            AFPC_MAX_NAME_BYTES) < 0) {
        /* A name that converts in the room of four bytes a byte is too
         * long for the record, not malformed. */
        size_t size = strlen(name) * 4U + 1U;
        char *wide = malloc(size);
        int ret;

        if (wide == NULL) {
            return -ENOMEM;
        }

        ret = convert_path_to_afp(volume->path_encoding, wide, name,
                                  (int) size) < 0
              ? -EINVAL : -ENAMETOOLONG;
        free(wide);
        return ret;
    }

    return invalid_filename(volume, afp_name) ? -ENAMETOOLONG : 0;
}

/*!
 * @brief Read one object's record with FPGetFileDirParms
 *
 * AFP 2 addresses the volume's root as a file of the volume's name in
 * directory 1.
 *
 * @param[in]  volume      volume of the object
 * @param[in]  parent_did  its directory
 * @param[in]  name        its name, in the UNIX form
 * @param[out] e           receives the record
 * @returns 0, ll_wire_name()'s error, -ENOENT for a name that holds
 *          nothing or a directory that is gone, or a negative errno, as
 *          ll_answer_errno() gives it
 */
int ll_fetch_entry(struct afp_volume *volume, unsigned int parent_did,
                   const char *name, struct afp_dirent *e)
{
    char afp_name[AFPC_MAX_NAME_BYTES];
    unsigned int filebitmap, dirbitmap;
    int rc = ll_wire_name(volume, name, afp_name);

    if (rc) {
        return rc;
    }

    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);

    if (volume->server->using_version->av_number < 30
            && parent_did == AFP_ROOT_DID && name[0] == '\0') {
        parent_did = 1;
        snprintf(afp_name, sizeof(afp_name), "%s", volume->volume_name);
    }

    rc = afp_getfiledirparms(volume, parent_did, filebitmap, dirbitmap,
                             afp_name, e);
    return rc == kFPDirNotFound ? -ENOENT : -ll_answer_errno(rc);
}

/*!
 * @brief Read the records of several names, each in its own directory
 *
 * The lookups go together, and stop before a later name the volume refuses.
 *
 * @param[in]  volume   volume of the objects
 * @param[in]  dids     the directory each name is in
 * @param[in]  names    the names, in the UNIX form
 * @param[in]  count    how many names, 1 to AFP_LOOKUPS_TOGETHER
 * @param[out] entries  receives each record asked for
 * @param[out] results  receives each lookup's result, as ll_fetch_entry()
 *                      gives it
 * @returns how many names were asked for, from the first on, or
 *          ll_wire_name()'s error for the first
 */
int ll_fetch_entries(struct afp_volume *volume, const unsigned int *dids,
                     const char *const *names, unsigned int count,
                     struct afp_dirent *entries, int *results)
{
    char afp_names[AFP_LOOKUPS_TOGETHER][AFPC_MAX_NAME_BYTES];
    const char *pathnames[AFP_LOOKUPS_TOGETHER];
    unsigned int filebitmap, dirbitmap;
    unsigned int n;

    for (n = 0; n < count; n++) {
        int rc = ll_wire_name(volume, names[n], afp_names[n]);

        if (rc && n == 0) {
            return rc;
        }

        if (rc) {
            break;
        }

        pathnames[n] = afp_names[n];
    }

    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    n = afp_getfiledirparms_all(volume, dids, filebitmap, dirbitmap,
                                pathnames, n, entries, results);

    for (unsigned int i = 0; i < n; i++) {
        results[i] = results[i] == kFPDirNotFound
                     ? -ENOENT : -ll_answer_errno(results[i]);
    }

    return (int) n;
}

/*!
 * @brief Set an object's privileges and read its record back, together
 *
 * @param[in]  volume    volume of the object
 * @param[in]  did       its directory
 * @param[in]  afp_name  its AFP name in did
 * @param[in]  privs     the privileges, in unixprivs
 * @param[out] e         receives the record read
 * @returns the set's AFP result, as afp_setfiledirparms_read() gives it
 */
int ll_set_privs_read(struct afp_volume *volume, unsigned int did,
                      const char *afp_name, const struct afp_dirent *privs,
                      struct afp_dirent *e)
{
    unsigned int filebitmap, dirbitmap;
    int results[2];
    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);
    afp_setfiledirparms_read(volume, did, afp_name, kFPUnixPrivsBit, privs,
                             filebitmap, dirbitmap, e, results);
    return results[0];
}

/*!
 * @brief Give the errno of a listing's refused page
 *
 * @param[in] rc  the page's result
 * @returns EACCES, ENOENT, ENOTDIR or ENOMEM for the results that name
 *          them, or EIO for any other, a request not answered among them
 */
static int listing_errno(int rc)
{
    switch (rc) {
    case kFPAccessDenied:
        return EACCES;

    case kFPDirNotFound:
        return ENOENT;

    case kFPObjectTypeErr:
        return ENOTDIR;

    case -ENOMEM:
        return ENOMEM;

    default:
        return EIO;
    }
}

/*! The most bytes of a listing's reply one entry takes: its name, with the
 * parameters, the other names and the padding around it */
#define LISTING_ENTRY_MAX (AFPC_MAX_NAME_BYTES + 256U)

/*! The pages a large listing asks for ahead at first */
#define LISTING_PAGES_FIRST 2U

/*! How a listing goes on after the pages asked for ahead */
enum listing_after {
    LISTING_ON,       /*!< from the entry after the last full page */
    LISTING_REPEATS,  /*!< after a short page, whose next may repeat entries */
    LISTING_ENDED     /*!< not at all: the directory's end */
};

/*!
 * @brief List a large directory on, its pages asked for ahead
 *
 * Pages of stride entries wait in a queue, and one goes out as a reply
 * leaves it a place: LISTING_PAGES_FIRST at first, one more per full page.
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       the directory's parent
 * @param[in]     afp_name    the directory's AFP name in dirid
 * @param[in]     filebitmap  parameters of each file
 * @param[in]     dirbitmap   parameters of each directory
 * @param[in,out] startindex  the first entry not yet listed, 1 when the
 *                            listing starts again
 * @param[in]     stride      the entries each page asks for
 * @param[in]     budget      the bytes of the largest reply so far
 * @param[in]     entries     the entries the directory's record counts,
 *                            at or past startindex
 * @param[in,out] l           the listing the entries join
 * @param[in]     serial      the listing's serial in the cache
 * @param[out]    after       receives how the listing goes on
 * @returns 0, or a positive errno
 */
static int listing_ahead(struct afp_volume *volume, unsigned int dirid,
                         const char *afp_name, unsigned int filebitmap,
                         unsigned int dirbitmap, unsigned long *startindex,
                         unsigned short stride, uint32_t budget,
                         unsigned int entries, struct afp_listing *l,
                         uint64_t serial, enum listing_after *after)
{
    unsigned long pages = (entries - *startindex + stride) / stride;
    unsigned long asked = 0, taken = 0;
    uint64_t sent[AFP_LISTING_PAGES];
    unsigned int places = LISTING_PAGES_FIRST;
    int more = 1, stop = 0, cut = 0, lost = 0;
    int ret = 0;
    struct afp_listing_queue *q;
    *after = LISTING_ON;
    q = afp_enumerateext2_queue(volume, dirid, filebitmap, dirbitmap, stride,
                                *startindex, afp_name);

    if (q == NULL) {
        return ENOMEM;
    }

    for (;;) {
        struct afp_listing page;
        uint32_t before = l->count;
        uint32_t got, size;
        int rc = 0;

        while (more && rc == 0 && asked < pages && asked - taken < places) {
            sent[asked % AFP_LISTING_PAGES] = dir_cache_changes(volume);
            rc = afp_enumerateext2_ask(q);
            asked += rc == 0;
        }

        if (rc == -EAGAIN) {
            /* The page waits for a reply to leave it a place; one page
             * at a time saves no round trip. */
            more = asked - taken > 1;
        } else if (rc != 0) {
            more = 0;
            ret = listing_errno(rc);
        }

        if (asked == taken || ret) {
            break;
        }

        rc = afp_enumerateext2_take(q, &page);
        got = page.count;
        size = page.reply_size;

        if (stop) {
            lost = lost || got == 0;
            afp_listing_free(&page);
        } else if (rc != 0 && rc != kFPObjectNotFound) {
            afp_listing_free(&page);
            ret = listing_errno(rc);
        } else if (afp_listing_take(l, &page) != 0) {
            ret = ENOMEM;
        } else {
            dir_cache_insert_listing(volume, l, before,
                                     sent[taken % AFP_LISTING_PAGES], serial);
            *startindex += got;
            stop = got != stride;
            *after = !stop ? LISTING_ON : got ? LISTING_REPEATS
                     : LISTING_ENDED;
            cut = stop && got > 0 && size + LISTING_ENTRY_MAX > budget;
            places = min(places + 1U, AFP_LISTING_PAGES);
        }

        taken++;
        more = more && !stop && ret == 0;
    }

    afp_enumerateext2_end(q);

    if (cut && lost) {
        *startindex = 1;
    }

    return ret;
}

/*!
 * @brief List a directory, a page per request
 *
 * From AFP 3.1 the reply budget sizes a page, as FPEnumerateExt2 asks more
 * than a reply holds. Pages join the cache; the last forgets what none showed.
 *
 * @param[in]     volume    volume of the directory
 * @param[in]     dirid     the directory's parent
 * @param[in]     afp_name  the directory's AFP name in dirid
 * @param[in]     held      the entries the cache counts for the directory
 *                          while it holds the directory's parameters, or -1
 * @param[in,out] l         the listing the entries join, with a lookup's
 *                          parameters and UNIX names, zeroed by the caller;
 *                          empty when the listing fails
 * @returns 0, or a negative errno: -ENOENT when dirid and afp_name name no
 *          directory the server finds, -EOVERFLOW for an AFP 2 or 3.0
 *          folder of 65 535 entries or more, whose next page's index does
 *          not fit 16 bits, -ENOTDIR for a name that holds a file, -ENOMEM
 */
int ll_readdir(struct afp_volume * volume, unsigned int dirid,
               const char *afp_name, int held, struct afp_listing *l)
{
    unsigned short reqcount = 256;
    unsigned long startindex = 1;
    uint64_t serial = dir_cache_listing(volume);
    int rc = 0, ret = 0, exit = 0, repeats = 0;
    uint32_t first_pages[2] = { 0, 0 };
    uint32_t budget = 0;
    unsigned int counted = 0;
    unsigned int entries = held > 0 ? (unsigned int) held : 0;
    /* A root may hold an entry of the server's own, which afpd places by
     * the index a page at a time gives. */
    const int ahead = volume->server->using_version->av_number > 30
                      && (dirid != AFP_ROOT_DID || afp_name[0] != '\0');
    uint32_t *named = NULL;
    uint32_t nnamed = 0;
    unsigned int filebitmap, dirbitmap;
    ll_entry_bitmaps(volume, &filebitmap, &dirbitmap);

    if (volume->attributes & kSupportsUTF8Names) {
        dirbitmap |= kFPUTF8NameBit;
        filebitmap |= kFPUTF8NameBit;
    } else {
        dirbitmap |= kFPLongNameBit | kFPShortNameBit;
        filebitmap |= kFPLongNameBit | kFPShortNameBit;
    }

    while (!exit) {
        uint32_t before = l->count;
        uint64_t sent = dir_cache_changes(volume);
        uint32_t got;

        if (counted == 2) {
            counted++;

            if (ahead && first_pages[1] * 4U >= first_pages[0] * 3U
                    && entries >= startindex) {
                enum listing_after after;
                ret = listing_ahead(volume, dirid, afp_name, filebitmap,
                                    dirbitmap, &startindex,
                                    (unsigned short) max(min(first_pages[0],
                                                             first_pages[1])
                                                         * 3U / 4U, 1U),
                                    budget, entries, l, serial, &after);
                exit = after == LISTING_ENDED;
                repeats = after == LISTING_REPEATS;

                if (ret) {
                    goto error;
                }

                continue;
            }
        }

        /* Select appropriate enumerate command based on AFP version:
         * AFP < 3.0: afp_enumerate (16-bit fields, 4GB volume limit)
         * AFP 3.0: afp_enumerateext (16-bit indexes, handles >4GB volumes)
         * AFP >= 3.1: afp_enumerateext2 (32-bit indexes for large directories) */
        if (volume->server->using_version->av_number < 30) {
            rc = afp_enumerate(volume, dirid,
                               filebitmap, dirbitmap, reqcount,
                               (unsigned short) startindex,
                               afp_name, l);
        } else if (volume->server->using_version->av_number == 30) {
            rc = afp_enumerateext(volume, dirid,
                                  filebitmap, dirbitmap, reqcount,
                                  (unsigned short) startindex,
                                  afp_name, l);
        } else if (ahead && held < 0 && counted == 0) {
            rc = afp_enumerateext2_counted(volume, dirid, filebitmap,
                                           dirbitmap, afp_name, l, &entries);
        } else {
            /* The count asks for more entries than any reply holds, within
             * the signed range Apple servers read, so the reply budget sizes
             * the page. */
            rc = afp_enumerateext2(volume, dirid,
                                   filebitmap, dirbitmap, INT16_MAX,
                                   startindex, afp_name, l);
        }

        switch (rc) {
        case 0:
        case kFPObjectNotFound:
            got = l->count - before;

            /* A page after a short one may repeat entries listed. */
            if (repeats && got > 0 && named == NULL) {
                nnamed = before;
                named = afp_listing_by_name(l, nnamed);

                if (named == NULL) {
                    ret = ENOMEM;
                    goto error;
                }
            }

            if (named) {
                afp_listing_drop_repeats(l, before, named, nnamed);
            }

            dir_cache_insert_listing(volume, l, before, sent, serial);
            startindex += got;

            if (counted < 2) {
                first_pages[counted++] = got;
                budget = max(budget, l->reply_size);
            }

            /* Some Apple AFP servers report end-of-directory as a successful
             * enumeration with zero entries instead of kFPObjectNotFound. */
            if (got == 0 || rc == kFPObjectNotFound) {
                exit = 1;
            } else if (startindex > UINT16_MAX
                       && volume->server->using_version->av_number <= 30) {
                /* FPEnumerate's and FPEnumerateExt's index is 16 bits
                 * wide: the next page's would wrap to the folder's start. */
                ret = EOVERFLOW;
                goto error;
            }

            break;

        default:
            ret = listing_errno(rc);
            goto error;
        }
    }

    free(named);
    afp_listing_drop_unnamed(l);

    if (l->count > 0 && (l->entries[0].valid & kFPParentDirIDBit)) {
        dir_cache_listed(volume, l->entries[0].parent_did, serial);
    }

    return 0;
error:
    free(named);
    afp_listing_free(l);
    return -ret;
}


/*!
 * @brief Write to an open fork, a quantum per request
 *
 * The fork is dirty after each chunk sent, as a refused or unanswered one may
 * have landed; an append's chunks go to the server's end of the fork. A write
 * of no bytes sends nothing. Once every chunk has landed the write succeeds,
 * also when the server refuses the unlock: a range it still holds goes with
 * the fork's close.
 *
 * @param[in]     volume        volume of the fork
 * @param[in]     data          bytes to write
 * @param[in]     size          length of data
 * @param[in]     offset        byte offset to write at, but for an append
 * @param[in]     append        1 for an append
 * @param[in,out] fp            the open fork, whose recorded length grows to
 *                              the write's end, an append's to the server's end
 * @param[out]    totalwritten  bytes written, also when a chunk fails
 * @returns 0, or a negative errno, -EFBIG for an AFP 2 write that would end
 *          past AFP_MAX_AFP2_FILESIZE, -EBUSY for a range another user keeps
 *          locked, -ENOLCK when the server has no lock left, and -EIO for a
 *          handle without a fork or for a later chunk of an append the server
 *          cut short
 */
int ll_write(struct afp_volume * volume,
             const char *data, size_t size, off_t offset, int append,
             struct afp_file_info * fp, size_t *totalwritten)
{
    int ret, err = 0;
    uint64_t sizetowrite;
    uint64_t last_end = 0;
    unsigned int max_packet_size = volume->server->quantum;
    off_t o = 0;
    int locked = 0;
    *totalwritten = 0;

    if (!fp) {
        return -EBADF;
    }

    /* Fork 0: a server-side copy keeps the handle's fork closed, or leaves
     * the handle without one. */
    if (__atomic_load_n(&fp->forkid, __ATOMIC_RELAXED) == 0) {
        return -EIO;
    }

    /* The session has no quantum before DSIOpenSession. */
    if (max_packet_size == 0) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "ll_write: quantum is 0, cannot write");
        return -EIO;
    }

    if (volume->server->using_version->av_number < 30
            && (uint64_t) offset + size > AFP_MAX_AFP2_FILESIZE) {
        return -EFBIG;
    }

    if (size == 0) {
        return 0;
    }

    err = -ll_handle_locking(volume, fp, offset, size);

    if (err) {
        goto error;
    }

    locked = 1;
    ret = 0;

    while (*totalwritten < size) {
        uint64_t reply_offset = 0;
        uint64_t write_offset;
        uint64_t written;
        sizetowrite = max_packet_size;

        if ((size - *totalwritten) < max_packet_size) {
            sizetowrite = size - *totalwritten;
        }

        if (sizetowrite == 0) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "ll_write: sizetowrite is 0, aborting");
            err = EIO;
            goto error;
        }

        /* An append's offset counts from the fork's end. */
        write_offset = append ? 0 : (uint64_t) offset + (uint64_t) o;

        if (volume->server->using_version->av_number < 30) {
            uint32_t written32 = 0;
            ret = afp_write(volume, fork_number(volume, fp),
                            append ? AFP_WRITE_FROM_END : 0,
                            (uint32_t) write_offset,
                            (uint32_t) sizetowrite,
                            (char *) data + o, &written32);
            reply_offset = written32;
        } else {
            ret = afp_writeext(volume, fork_number(volume, fp),
                               append ? AFP_WRITE_FROM_END : 0,
                               write_offset, sizetowrite,
                               data + o, &reply_offset);
        }

        err = ll_write_errno(ret);

        if (err) {
            goto error;
        }

        /* A reply carries the fork offset past its chunk, not a byte count;
         * a later append chunk ending short of last_end + its size was cut. */
        if (append) {
            if (o > 0 && reply_offset < last_end + sizetowrite) {
                err = EIO;
                goto error;
            }

            write_offset = reply_offset - sizetowrite;
            last_end = reply_offset;
        }

        if (reply_offset < write_offset) {
            err = EIO;
            goto error;
        }

        written = reply_offset - write_offset;

        if (written == 0 || written > sizetowrite) {
            err = EIO;
            goto error;
        }

        *totalwritten += written;
        o += written;
        fp->dirty = 1;
    }

    if (ll_handle_unlocking(volume, fp, offset, size)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "ll_write: the server refused the unlock");
    }

    /* An append ends where the server's last reply says. */
    if (append && *totalwritten > 0) {
        fp->size = last_end;
    } else if ((uint64_t) offset + *totalwritten > fp->size) {
        fp->size = (uint64_t) offset + *totalwritten;
    }

    ll_fork_changed(volume, fp);
    return 0;
error:

    /* A refused or unanswered chunk may have landed; a refused lock sent
     * none. */
    if (locked) {
        ll_handle_unlocking(volume, fp, offset, size);
        fp->dirty = 1;
        ll_fork_changed(volume, fp);
    }

    return -err;
}
