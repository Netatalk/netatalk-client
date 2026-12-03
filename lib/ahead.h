/*!
 * @file
 * @brief The reads of an open fork asked for ahead of a sequential reader
 *
 * The read-ahead's interface, part of the low level's.
 * Lane: data.
 * Northbound: the mid and low levels.
 */

#ifndef __AHEAD_H_
#define __AHEAD_H_

#include <limits.h>
#include <stddef.h>
#include <sys/types.h>

struct afp_dirent;
struct afp_file_info;
struct afp_volume;

/* read_ahead()'s answer for a read its window does not serve */
#define READ_AHEAD_MISS INT_MIN

void read_ahead_start(struct afp_volume *volume, struct afp_file_info *fp,
                      int flags);
int read_ahead(struct afp_volume *volume, struct afp_file_info *fp,
               char *buf, size_t size, off_t offset, int *eof);
void read_ahead_changed(struct afp_volume *volume, unsigned int did,
                        const char *name, unsigned int cnid);
void read_ahead_shown(struct afp_volume *volume, unsigned int did,
                      const char *name, const struct afp_dirent *e);
void read_ahead_failed(struct afp_file_info *fp);
void read_ahead_stop(struct afp_volume *volume, struct afp_file_info *fp);
void read_ahead_free(struct afp_volume *volume, struct afp_file_info *fp);

#endif
