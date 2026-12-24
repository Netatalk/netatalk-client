/*!
 * @file
 * @brief A mount's record of the kernel's pages kept across opens
 *
 * The interface of fuse_kept.c.
 * Lane: data.
 * Northbound: the mount daemon's file operations.
 */

#ifndef NETATALK_CLIENT_FUSE_KEPT_H
#define NETATALK_CLIENT_FUSE_KEPT_H

#include <pthread.h>
#include <stdint.h>

#include "lib/afp_internal.h"

/* The record's slots, hashed by inode: a collision loses a keep */
#define AFP_KEPT_BITS 12
#define AFP_KEPT_SLOTS (1U << AFP_KEPT_BITS)

/*! @brief An inode's slot of the record */
struct afp_kept_slot {
    uint64_t ino;               /*!< the inode that holds the slot */
    struct afp_stamp stamp;     /*!< the stamp a release recorded */
    unsigned int gen;           /*!< moved by writers, stale opens, changes */
    unsigned int opens;         /*!< the data forks open that hash to it */
    unsigned char recorded;     /*!< whether stamp holds the kernel's pages */
};

/*! @brief A mount's record: its slots under a lock of their own */
struct afp_kept {
    alignas(AFP_LINE) pthread_mutex_t lock;
    unsigned int gen;
    struct afp_kept_slot slots[AFP_KEPT_SLOTS];
};

/*! @brief An inode's slot, which a colliding inode may hold */
static inline struct afp_kept_slot *afp_kept_slot_of(struct afp_kept *k,
                                                     uint64_t ino)
{
    return &k->slots[(ino * UINT64_C(0x9E3779B97F4A7C15))
                     >> (64 - AFP_KEPT_BITS)];
}

void afp_kept_init(struct afp_kept *k);
void afp_kept_destroy(struct afp_kept *k);
int afp_kept_open(struct afp_kept *k, uint64_t ino, struct afp_file_info *fp);
void afp_kept_release(struct afp_kept *k, uint64_t ino,
                      struct afp_file_info *fp);
void afp_kept_failed(struct afp_kept *k, uint64_t ino,
                     struct afp_file_info *fp);
void afp_kept_change(struct afp_kept *k, uint64_t ino);

#endif
