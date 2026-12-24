/*!
 * @file
 * @brief A server's read-ahead and write-behind rings, and its spare quanta
 *
 * The rings' interface, outside libafpclient's layers.
 * Lane: shared.
 * Northbound: the low and mid levels, shared lane, session layer and status.
 */

#ifndef AFPCLIENT_RINGS_H
#define AFPCLIENT_RINGS_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "afp_internal.h"

/* The posts' numbers: a window's is its own, a write-behind entry's its own
 * past AFP_POST_BEHIND, and the server's AFP_POST_SERVER */
#define AFP_POST_BEHIND AFP_RING_ENTRIES
#define AFP_POST_SERVER (2U * AFP_RING_ENTRIES)

/* A place's state; done is its call's own */
#define AFP_PLACE_FREE 0
#define AFP_PLACE_CLAIMED 1
#define AFP_PLACE_ASKED 2

/*! @brief A window's place: one quantum's ask and its reply, on lines of
 *         their own, and the readers' fields on the next */
struct afp_place {
    struct afp_call call;
    struct afp_rx_buffer rx;    /*!< its take hook set at the window's make */
    /* The read-ahead policy's, under the window's lock */
    alignas(AFP_LINE) unsigned char state;      /*!< AFP_PLACE_* */
    unsigned char read;         /*!< a reader has met its reply */
    unsigned int readers;       /*!< the readers' references */
    uint64_t at;                /*!< its first byte's offset */
    uint64_t len;               /*!< the bytes it asks */
    uint64_t given;             /*!< the bytes copied out of it */
    uint64_t furthest;          /*!< the end of the furthest copy, from at */
};

/*! @brief A window, an entry of its server's read-ahead ring */
struct afp_window {
    /* The ring's: written at the take under the ring's lock, the gate and
     * the stamp by atomics, as a closer writes them */
    unsigned int number;
    struct afp_server *server;  /*!< set once at the make */
    struct dsi_post post;
    unsigned char gate;         /*!< DSI_GATE_OPEN, or closed */
    struct afp_stamp stamp;     /*!< raised while open by a write's answer */
    unsigned int quantum;
    unsigned short forkid;
    unsigned int session;
    /* The read-ahead policy's, under the window's lock */
    pthread_mutex_t lock;
    pthread_cond_t claims;      /*!< a claimed place asked or freed */
    unsigned int refs;          /*!< the fork's, each reader's, each claim's */
    unsigned int readahead;     /*!< the volume's, at the opening */
    unsigned int first;         /*!< the place at start */
    /* start, next and length stored by atomics, length 0 at the give-back: a
     * write's closer loads them with no lock of the window's */
    uint64_t start;             /*!< the first place's offset */
    uint64_t next;              /*!< the offset the next claim takes */
    uint64_t least;             /*!< the reach's floor, raised per reply read */
    uint64_t reach;             /*!< the claims go below it */
    uint64_t length;            /*!< the stamp's length at the opening */
    struct afp_place places[];  /*!< the mount's readahead */
};

/*! @brief A taken entry's key and number, a copy's record of a ring */
struct afp_ring_key {
    uint32_t key;
    uint32_t number;
};

/* A closer's set of the windows it closed, by number */
#define AFP_WINDOW_SET_WORDS (AFP_RING_ENTRIES / 64U)

/*! @brief Close a window, a closer's values or grown length into its stamp */
static inline void rings_close(struct afp_window *w,
                               const struct afp_stamp *values, uint64_t grown)
{
    if (values) {
        __atomic_store_n(&w->stamp.mod_ns, values->mod_ns, __ATOMIC_RELAXED);
        __atomic_store_n(&w->stamp.size, values->size, __ATOMIC_RELAXED);
    } else {
        afp_raise(&w->stamp.size, grown);
    }

    /* After the stamp: its taker loads the gate with acquire first. */
    __atomic_store_n(&w->gate, 0, __ATOMIC_RELEASE);
}

/*! @brief Whether a window's gate is open */
static inline int rings_window_open(const struct afp_window *w)
{
    return __atomic_load_n(&w->gate, __ATOMIC_ACQUIRE) == DSI_GATE_OPEN;
}

/*! @brief A fork's write behind and its reply, on lines of their own */
struct afp_write {
    alignas(AFP_LINE) struct afp_call call;
    uint64_t at;                /*!< its first byte's offset */
    uint64_t len;
    uint64_t reply;             /*!< the fork offset its reply carries */
    uint64_t order;             /*!< its place among the fork's writes sent */
};

/*! @brief An entry of its server's write-behind ring */
struct afp_behind {
    /* The ring's: written at the take and the give-back under its lock */
    unsigned int number;
    struct dsi_post post;
    struct afp_file_info *fork;
    uint64_t end;               /*!< raised by the turn's holder, by atomics */
    /* The write-behind policy's, under the fork's send turn */
    struct afp_volume *volume;  /*!< the fork's, set at each take */
    char *held;                 /*!< the held run's quantum, or NULL */
    unsigned int size;          /*!< that quantum's bytes */
    unsigned int len;           /*!< the bytes held, from its start */
    uint64_t at;                /*!< the held run's first byte's offset */
    uint64_t out;               /*!< bit i set while writes[i] is on its way */
    uint64_t sent;              /*!< the writes sent, which order them */
    struct afp_write writes[];  /*!< the mount's writebehind */
};

_Static_assert(alignof(struct afp_place) == AFP_LINE, "a place starts a line");
_Static_assert(offsetof(struct afp_place, state) % AFP_LINE == 0,
               "a place's policy fields start a line");
_Static_assert(alignof(struct afp_write) == AFP_LINE, "a write starts a line");

/*! @brief A drain's file: by node ID, else by its directory and name's hash */
struct afp_behind_file {
    uint32_t cnid;      /*!< the node ID, or 0 */
    uint32_t did;
    uint64_t hash;      /*!< 0 for every fork of the directory */
};

/*! @brief A copy of the write-behind ring's entries whose forks raise a
 *         length: the keys sorted, the names and ends by entry number */
struct afp_behind_copy {
    struct afp_ring_key keys[AFP_RING_ENTRIES];
    struct afp_ring_name names[AFP_RING_ENTRIES];
    uint64_t ends[AFP_RING_ENTRIES];
    unsigned int count;
};

/* Whether a write's answer reaches a window, read under the ring's lock */
typedef int (*rings_window_rule)(const struct afp_window *w, uint64_t from,
                                 uint64_t to);
/* Whether a taken entry's fork raises a length, read under the ring's lock */
typedef int (*rings_behind_rule)(const struct afp_file_info *fp);

void rings_make(struct afp_server *server);
void rings_free(struct afp_server *server);
void rings_set_counts(struct afp_server *server, unsigned int readahead,
                      unsigned int writebehind);
uint64_t rings_name_hash(const char *name);
struct afp_window *rings_window_take(struct afp_server *server, uint32_t cnid,
                                     const struct afp_stamp *stamp,
                                     unsigned short forkid,
                                     unsigned int session);
void rings_window_give(struct afp_server *server, struct afp_window *w);
struct afp_window *rings_window(struct afp_server *server,
                                unsigned int number);
void rings_close_file(struct afp_server *server, uint32_t cnid,
                      const struct afp_stamp *values, uint64_t grown,
                      uint64_t *set);
void rings_close_written(struct afp_server *server, uint32_t cnid,
                         uint64_t from, uint64_t to, uint64_t grown,
                         rings_window_rule reached, uint64_t *set);
void rings_close_every(struct afp_server *server, uint64_t *set);
unsigned int rings_copy_windows(struct afp_server *server,
                                struct afp_ring_key *copy);
/* The caller holds the cache's write lock, which excludes every take */
void rings_close_copied(struct afp_server *server,
                        const struct afp_ring_key *copy, unsigned int count,
                        uint32_t cnid, const struct afp_stamp *values,
                        uint64_t *set);
void rings_queue_closed(struct afp_server *server, const uint64_t *set);
unsigned int rings_key_find(const struct afp_ring_key *keys,
                            unsigned int count, uint32_t key);
/* The caller holds the fork's send turn and its volume's open-fork list lock */
struct afp_behind *rings_behind_take(struct afp_server *server,
                                     struct afp_file_info *fp, uint64_t hash);
void rings_behind_give(struct afp_server *server, struct afp_file_info *fp);
void rings_behind_rewrite(struct afp_server *server,
                          const struct afp_file_info *fp, const uint64_t *hash);
unsigned int rings_behind_refs(struct afp_server *server,
                               const struct afp_behind_file *file,
                               struct afp_file_info **forks);
struct afp_file_info *rings_behind_fork(struct afp_server *server,
                                        unsigned int number);
void rings_queue_behind(struct afp_server *server);
void rings_copy_behind(struct afp_server *server, rings_behind_rule raises,
                       struct afp_behind_copy *copy);
void *rings_quantum_take(struct afp_server *server, size_t size);
unsigned int rings_quanta_give(struct afp_server *server,
                               struct afp_spare *quanta, unsigned int count);
void rings_quanta_free(const struct afp_spare *quanta, unsigned int count);

/*! @brief The read-ahead ring's windows taken */
static inline unsigned int rings_windows_taken(const struct afp_server *server)
{
    return __atomic_load_n(&server->ahead_ring.taken, __ATOMIC_ACQUIRE);
}

/*! @brief The write-behind ring's entries taken */
static inline unsigned int rings_behind_taken(const struct afp_server *server)
{
    return __atomic_load_n(&server->behind_ring.taken, __ATOMIC_ACQUIRE);
}

#endif
