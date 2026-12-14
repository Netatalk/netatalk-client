/*!
 * @file
 * @brief afpfsd's manager, as its main(), a mount's commands and its unit
 *        program use it
 *
 * afpfsd's internal header for manager.c.
 * Lane: control.
 */

#ifndef __MANAGER_H_
#define __MANAGER_H_

#include <sys/types.h>

int run_manager_daemon(const char *socket_name, int log_method, int log_level);
int release_dead_mount(const char *path);
/* Also the unit program's, which records children of its own */
void add_child(pid_t pid, const char *socket_id, const char *mountpoint,
               const char *volumename, int ready_fd);

#endif
