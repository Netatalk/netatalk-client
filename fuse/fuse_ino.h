/*!
 * @file
 * @brief A mounted volume's inode numbers: node IDs, with a pseudo-file's kind
 *
 * Part of afpfsd, the FUSE front end.
 * Lane: shared.
 * Northbound: the FUSE operations of fuse_fs.c.
 */

#ifndef NETATALK_CLIENT_FUSE_INO_H
#define NETATALK_CLIENT_FUSE_INO_H

#include <fuse_lowlevel.h>
#include <stdint.h>

#include "lib/afp_internal.h"

#define AFP_INO_KIND_SHIFT 32

/*!
 * @brief The kernel's inode number of an object, or of a pseudo-file of it
 *
 * @param[in] node  the object's node ID, the root's AFP_ROOT_DID
 * @param[in] kind  the pseudo-file's AFP_META_* kind, or 0
 * @returns the number: the node ID, the root's FUSE_ROOT_ID, with the kind
 */
static inline fuse_ino_t afp_ino(uint32_t node, unsigned int kind)
{
    uint64_t base = node == AFP_ROOT_DID ? FUSE_ROOT_ID : node;
    return (fuse_ino_t)(base | ((uint64_t) kind << AFP_INO_KIND_SHIFT));
}

/*!
 * @brief The node ID an inode number names
 *
 * @param[in] ino  the kernel's number
 * @returns the node ID, AFP_ROOT_DID for the root
 */
static inline uint32_t afp_ino_node(fuse_ino_t ino)
{
    uint32_t node = (uint32_t)(ino & UINT32_MAX);
    return node == FUSE_ROOT_ID ? AFP_ROOT_DID : node;
}

/*!
 * @brief The pseudo-file's kind an inode number carries
 *
 * @param[in] ino  the kernel's number
 * @returns its AFP_META_* kind, or 0 for an object
 */
static inline unsigned int afp_ino_kind(fuse_ino_t ino)
{
    return (unsigned int)((ino >> AFP_INO_KIND_SHIFT) & 0xffU);
}

#endif
