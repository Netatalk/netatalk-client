/*!
 * @file
 * @brief An open data fork's writes behind
 *
 * The write-behind policy's interface, part of the low level.
 * Lane: data.
 * Northbound: the mid and low levels and the deferred sender.
 */

#ifndef AFPCLIENT_BEHIND_H
#define AFPCLIENT_BEHIND_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct afp_behind_copy;
struct afp_dirent;
struct afp_file_info;
struct afp_listing;
struct afp_server;
struct afp_volume;
struct ml_target;

/* behind_stat()'s answer where a send of its drain met a failed reconnect */
#define AFP_DRAIN_RECONNECT_FAILED INT_MIN

int behind_may(const struct afp_volume *volume, const struct afp_file_info *fp,
               int flags);
int behind_write(struct afp_volume *volume, const char *data, size_t size,
                 off_t offset, int append, int through,
                 struct afp_file_info *fp);
int behind_drain_file(struct afp_volume *volume,
                      const struct afp_file_info *fp);
int behind_drain_read(struct afp_volume *volume,
                      const struct afp_file_info *fp);
int behind_drain_path(struct afp_volume *volume, const struct ml_target *t,
                      uint32_t cnid);
int behind_drain_name(struct afp_volume *volume, const struct ml_target *t);
int behind_drain_volume(struct afp_file_info **forks, unsigned int n,
                        const char *text, int *failed);
int behind_stat(struct afp_volume *volume, const struct ml_target *t,
                uint32_t cnid, struct afp_behind_copy *copy);
void behind_copy(struct afp_server *server, struct afp_behind_copy *copy);
void behind_raise(const struct afp_behind_copy *copy, uint32_t did,
                  const char *name, struct afp_dirent *e);
void behind_raise_listing(const struct afp_behind_copy *copy,
                          struct afp_listing *l);
int behind_release(struct afp_file_info *fp, int drains, int *gated);
int behind_flush(struct afp_file_info *fp);
int behind_failure(struct afp_file_info *fp);
void behind_act(struct afp_server *server, unsigned int number);

#endif
