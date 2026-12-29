/*!
 * @file
 * @brief Recording and searching a volume's open forks
 *
 * The fork list's interface, outside the layers.
 * Lane: shared.
 * Northbound: the mid and low levels, session layer, rings and front ends.
 */

#ifndef __FORKLIST_H_
#define __FORKLIST_H_

#include <pthread.h>

struct afp_behind;
struct afp_file_info;
struct afp_server;
struct afp_volume;
struct ml_target;

struct afp_file_info *fork_record_new(void);
void fork_record_get(struct afp_file_info *fp);
void fork_record_put(struct afp_file_info *fp);
int add_opened_fork(struct afp_volume * volume, struct afp_file_info * fp);
void remove_opened_fork(struct afp_volume * volume, struct afp_file_info * fp);
void flush_dirty_forks_for_file(struct afp_volume * volume,
                                struct afp_file_info * fp);
int other_fork_open(struct afp_volume * volume, struct afp_file_info * fp);
int other_writer_open(struct afp_volume * volume, struct afp_file_info * fp);
int fork_is_listed(struct afp_volume *volume, const struct afp_file_info *fp);
int remove_fork_list(struct afp_volume * volume);
void forget_open_forks(struct afp_volume * volume);
void forget_unclosed_forks(struct afp_server *server);
int forklist_drain_volume(struct afp_volume *volume, const char *text,
                          int *failed);
unsigned short fork_number(const struct afp_volume *volume,
                           const struct afp_file_info *fp);
void close_unclosed_forks(struct afp_server *server);
void close_fork_unsent(struct afp_server *server, unsigned int session,
                       unsigned short forkid);
int close_fork(struct afp_volume *volume, const struct afp_file_info *fp,
               unsigned char flags);
struct afp_behind *fork_behind_take(struct afp_volume *volume,
                                    struct afp_file_info *fp);
void afp_open_lock_init(pthread_rwlock_t *lock);
void fork_now_named(struct afp_file_info *fp, const struct ml_target *t);
unsigned int fork_names(struct afp_volume *volume,
                        const struct afp_file_info *fp, struct ml_target *t);
void rename_opened_forks(struct afp_volume *volume,
                         const struct ml_target *from,
                         const struct ml_target *to, unsigned int cnid);
void exchange_opened_forks(struct afp_volume *volume,
                           const struct ml_target *a,
                           const struct ml_target *b, int done,
                           unsigned int cnid_a, unsigned int cnid_b);
#endif
