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

#include "lib/midlevel.h"

int afp_fuse_main(int argc, char *argv[], struct afp_volume *volume);
/* macFUSE's iosize= for a mount, on every platform for a unit program */
unsigned int afp_fuse_iosize(const struct afp_volume *volume,
                             unsigned int asked);
void afp_fuse_stop(void *handle);
/* The mount's end at FUSE destroy, which a unit program calls with no loop */
void afp_destroy(void *private_data);
/* The read member's read into the caller's answer, for a unit program */
int afp_fuse_read(struct afp_volume *volume, struct afp_file_info *fp,
                  size_t size, off_t offset, ml_read_answer_fn answer,
                  void *arg);

#endif
