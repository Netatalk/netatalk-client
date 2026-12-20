/*!
 * @file
 * @brief The entry to a mount's FUSE loop
 *
 * The interface of fuse_fs.c.
 * Lanes: data, metadata, directory.
 * Northbound: the mount thread of commands.c.
 */

#ifndef NETATALK_CLIENT_FUSE_FS_H
#define NETATALK_CLIENT_FUSE_FS_H

#include <sys/types.h>

struct afp_file_info;
struct afp_volume;

int afp_fuse_main(int argc, char *argv[], struct afp_volume *volume);
void afp_fuse_stop(void *handle);
/* The mount's end at FUSE destroy, which a unit program calls with no loop */
void afp_destroy(void *private_data);
/* The read member's reads into the worker's buffer, for a unit program */
ssize_t afp_fuse_read(struct afp_volume *volume, struct afp_file_info *fp,
                      size_t size, off_t offset, char **bytes);

#endif
