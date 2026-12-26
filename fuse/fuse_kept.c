/*
 *  fuse_kept.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief A mount's record of the kernel's pages kept across opens
 *
 * Part of afpfsd, the FUSE front end; no libfuse.
 * Lane: data.
 * Northbound: the mount daemon's file operations.
 * Southbound: libafpclient's fork records.
 */

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "fuse_kept.h"

/*!
 * @brief Make a mount's record, every slot free
 *
 * @param[out] k  the record
 */
void afp_kept_init(struct afp_kept *k)
{
    memset(k, 0, sizeof(*k));
    pthread_mutex_init(&k->lock, NULL);
}

/*!
 * @brief End a mount's record
 *
 * @param[in,out] k  the record
 */
void afp_kept_destroy(struct afp_kept *k)
{
    pthread_mutex_destroy(&k->lock);
}

/*!
 * @brief Count a data fork's open in its slot, and say whether the kernel
 *        keeps the file's pages
 *
 * @param[in,out] k    the record
 * @param[in]     ino  the fork's inode
 * @param[in,out] fp   the fork, its open's stamp set; receives its mark
 * @returns 1 where the kernel keeps the pages, else 0
 */
int afp_kept_open(struct afp_kept *k, uint64_t ino, struct afp_file_info *fp)
{
    struct afp_kept_slot *s = afp_kept_slot_of(k, ino);
    int stale = fp->stale;
    int settled = !fp->writable && !stale && fp->open_settled;
    int keep = 0;
    int own;
    pthread_mutex_lock(&k->lock);

    if (s->ino != ino && s->opens == 0) {
        s->ino = ino;
        s->recorded = 0;
    }

    own = s->ino == ino;

    if (own) {
        keep = settled && s->recorded
               && s->stamp.mod_ns == fp->open_stamp.mod_ns
               && s->stamp.size == fp->open_stamp.size;

        if (!keep) {
            s->recorded = 0;
        }
    }

    if (fp->writable || stale) {
        s->gen = ++k->gen;
    }

    fp->kept.alone = own && s->opens == 0;
    fp->kept.gen = s->gen;
    fp->kept.counted = 1;
    s->opens++;
    pthread_mutex_unlock(&k->lock);
    return keep;
}

/*!
 * @brief Count a data fork's release off its slot, recording the stamp of a
 *        lone, settled open, not stale, of a file unchanged since
 *
 * Alone, no other fork's read-ahead refilled the dropped pages with older
 * bytes.
 *
 * @param[in,out] k    the record
 * @param[in]     ino  the fork's inode
 * @param[in,out] fp   the fork, its mark set at its open; counted off
 */
void afp_kept_release(struct afp_kept *k, uint64_t ino,
                      struct afp_file_info *fp)
{
    struct afp_kept_slot *s = afp_kept_slot_of(k, ino);

    if (!fp->kept.counted) {
        return;
    }

    pthread_mutex_lock(&k->lock);
    s->opens--;
    fp->kept.counted = 0;

    if (fp->writable) {
        s->gen = ++k->gen;

        if (s->ino == ino) {
            s->recorded = 0;
        }
    } else if (s->ino == ino && fp->kept.alone && !fp->stale
               && fp->open_settled && s->gen == fp->kept.gen) {
        s->stamp = fp->open_stamp;
        s->recorded = 1;
    }

    pthread_mutex_unlock(&k->lock);
}

/*!
 * @brief Count off an open whose reply to the kernel failed, recording
 *        nothing, as the kernel dropped no page for it
 *
 * @param[in,out] k    the record
 * @param[in]     ino  the fork's inode
 * @param[in,out] fp   the fork
 */
void afp_kept_failed(struct afp_kept *k, uint64_t ino,
                     struct afp_file_info *fp)
{
    if (!fp->kept.counted) {
        return;
    }

    pthread_mutex_lock(&k->lock);
    afp_kept_slot_of(k, ino)->opens--;
    fp->kept.counted = 0;
    pthread_mutex_unlock(&k->lock);
}

/*!
 * @brief Where the inode holds its slot, forget its record and move the
 *        slot's generation, at a set through the mount
 *
 * @param[in,out] k    the record
 * @param[in]     ino  the inode
 */
void afp_kept_change(struct afp_kept *k, uint64_t ino)
{
    struct afp_kept_slot *s = afp_kept_slot_of(k, ino);
    pthread_mutex_lock(&k->lock);

    if (s->ino == ino) {
        s->recorded = 0;
        s->gen = ++k->gen;
    }

    pthread_mutex_unlock(&k->lock);
}
