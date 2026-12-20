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
#include <sys/uio.h>

#include "afp_internal.h"

struct afp_file_info;
struct afp_place;
struct afp_server;
struct afp_volume;
struct afp_window;

/* ahead_take()'s answer for a read that goes as asked */
#define AHEAD_AS_ASKED INT_MIN

/*! @brief A read taken from its window, its places pinned to its release */
struct ahead_take {
    struct afp_file_info *fp;
    struct afp_window *w;
    uint64_t at;            /*!< the read's first byte */
    uint64_t size;
    uint64_t run_end;       /*!< the run's reach past it */
    unsigned int count;     /*!< the places it pins */
    unsigned int upto;      /*!< of them, those its bytes come from */
    int eof;                /*!< the server's end is in its bytes */
    struct afp_place *mine[AFP_SPARES];
    uint64_t from[AFP_SPARES];      /*!< each place's first byte it gives */
    uint64_t to[AFP_SPARES];        /*!< and the byte past its last */
    struct iovec pieces[AFP_SPARES];
    unsigned int npieces;   /*!< the pieces, none at the end */
};

int ahead_take(struct afp_volume *volume, size_t size, off_t offset,
               struct afp_file_info *fp, struct ahead_take *t);
void ahead_release(const struct ahead_take *t);
void ahead_failed(struct afp_file_info *fp);
void ahead_detach(struct afp_file_info *fp);
void ahead_ask(struct afp_server *server, unsigned int number);
void ahead_changed(struct afp_server *server, uint32_t cnid, uint64_t at,
                   uint64_t len, uint64_t size);

#endif
