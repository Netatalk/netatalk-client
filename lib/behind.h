/*!
 * @file
 * @brief The writes of an open fork that go out before their replies come
 *
 * The write-behind's interface, part of the low level's.
 * Lane: data.
 * Northbound: the mid level and the session layer.
 */

#ifndef __BEHIND_H_
#define __BEHIND_H_

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct afp_dirent;
struct afp_file_info;
struct afp_server;
struct afp_volume;

/* write_behind()'s answer for a write it leaves to the caller */
#define WRITE_BEHIND_THROUGH INT_MIN

void write_behind_start(struct afp_volume *volume, struct afp_file_info *fp,
                        int flags);
int write_behind(struct afp_file_info *fp, const char *data, size_t size,
                 off_t offset);
int write_behind_drain(struct afp_file_info *fp);
int write_behind_drain_file(struct afp_volume *volume,
                            const struct afp_file_info *fp);
void write_behind_cut(struct afp_volume *volume,
                      const struct afp_file_info *fp);
int write_behind_drain_named(struct afp_volume *volume, unsigned int did,
                             const char *name);
int write_behind_drain_shown(struct afp_volume *volume, unsigned int did,
                             const char *name);
int write_behind_drain_volume(struct afp_volume *volume);
int write_behind_merge(struct afp_volume *volume, unsigned int did,
                       const char *name, uint64_t sent,
                       struct afp_dirent *e);
int write_behind_failures(struct afp_volume *volume);
int write_behind_pending(struct afp_volume *volume);
int write_behind_forget(struct afp_file_info *fp);
void write_behind_listed(struct afp_file_info *fp);
void write_behind_leave(const struct afp_volume *volume);
int write_behind_end(struct afp_file_info *fp);
void write_behind_free(struct afp_file_info *fp);
void write_behind_wake(struct afp_server *server);
void write_behind_stop(struct afp_server *server);

#endif
