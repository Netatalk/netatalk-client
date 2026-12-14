/*!
 * @file
 * @brief An open data fork's reads ahead
 *
 * The read-ahead policy's interface, part of the low level.
 * Lane: data.
 * Northbound: the mid and low levels and the deferred sender.
 */

#ifndef AFPCLIENT_AHEAD_H
#define AFPCLIENT_AHEAD_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct afp_file_info;
struct afp_server;
struct afp_volume;

/* ahead_read()'s answer for a read that goes as asked */
#define AHEAD_AS_ASKED INT_MIN

int ahead_read(struct afp_volume *volume, char *buf, size_t size,
               off_t offset, struct afp_file_info *fp, int *eof);
void ahead_failed(struct afp_file_info *fp);
void ahead_detach(struct afp_file_info *fp);
void ahead_ask(struct afp_server *server, unsigned int number);
void ahead_changed(struct afp_server *server, uint32_t cnid, uint64_t at,
                   uint64_t len, uint64_t size);

#endif
