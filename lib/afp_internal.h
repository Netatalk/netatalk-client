/*!
 * @file
 * @brief libafpclient's internal servers, volumes, forks, and their calls
 *
 * libafpclient's internal header: the structures and calls that its layers
 * share.
 * Lane: shared.
 * Northbound: the bundled front ends, which include it. Nothing installs it.
 */

#ifndef AFPCLIENT_INTERNAL_H
#define AFPCLIENT_INTERNAL_H

#include <arpa/inet.h>
#include <errno.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include <netdb.h>
#include <sys/statvfs.h>
#include <pwd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <netinet/in.h>
#include <time.h>

#include "netatalk-client/types.h"
#include "netatalk-client/url.h"
#include "afp_protocol.h"
#include "compat.h"
#include "client.h"
#include "dsi_call.h"
#include "testpoint.h"
#include "turn.h"
#include "xattr.h"

/* This is the maximum AFP version this library supports */
#define AFP_MAX_SUPPORTED_VERSION 34

struct afp_token {
    unsigned int length;
    char data[AFP_TOKEN_MAX_LEN];
};

#define SERVER_MAX_VERSIONS 10

struct afp_rx_buffer {
    unsigned int size;
    unsigned int maxsize;
    char *data;
    int errorcode;
    /*! where data is NULL, gives the buffer at the reply's first pass, or
     * NULL without memory */
    void *(*take)(struct afp_server *server, void *arg);
    void *take_arg;
};


#define AFP_NS_PER_SEC INT64_C(1000000000)

/*! @brief A time in seconds as the record's nanoseconds, saturated */
static inline int64_t afp_ns_from_sec(time_t sec)
{
    /* Widened, so a 32-bit time_t meets the bounds without a warning */
    int64_t s = sec;

    if (s > INT64_MAX / AFP_NS_PER_SEC) {
        return INT64_MAX;
    }

    if (s < INT64_MIN / AFP_NS_PER_SEC) {
        return INT64_MIN;
    }

    return s * AFP_NS_PER_SEC;
}

/*! @brief The record's nanoseconds as whole seconds, toward zero */
static inline time_t afp_sec_from_ns(int64_t ns)
{
    return (time_t)(ns / AFP_NS_PER_SEC);
}

/*! @brief Raise a length to at least a value, beside no other writer of it */
static inline void afp_raise(uint64_t *length, uint64_t to)
{
    if (to > __atomic_load_n(length, __ATOMIC_RELAXED)) {
        __atomic_store_n(length, to, __ATOMIC_RELAXED);
    }
}

/*! @brief One file's or directory's parameters, as a reply carries them */
struct afp_dirent {
    uint64_t size;
    uint64_t resourcesize;
    int64_t create_ns;      /*!< nanoseconds since 1970 */
    int64_t mod_ns;         /*!< nanoseconds since 1970 */
    uint32_t valid;         /*!< members carried, as isdir's bitmap bits */
    uint32_t cnid;
    uint32_t parent_did;
    struct afpc_unix_privileges unixprivs;
    uint32_t name_off;      /*!< the name's offset in the listing's pool */
    uint16_t attributes;
    uint16_t offspring;
    uint8_t isdir;
    uint8_t kind;           /*!< AFP_META_NONE, or a pseudo-file's kind */
    char finderinfo[32];
};

/* Ordered by size: 104 bytes on LP64 */
_Static_assert(sizeof(struct afp_dirent) <= 104, "afp_dirent packs");

/*! @brief A directory listing; a zeroed one is empty */
struct afp_listing {
    struct afp_dirent *entries;
    uint32_t count;
    uint32_t capacity;
    char *pool;
    uint32_t pool_used;
    uint32_t pool_cap;
    /*! The bytes of the reply its last page came in */
    uint32_t reply_size;
    /*! dir_cache_changes() before its first page's request */
    uint64_t sent;
};

/*! @brief A file's modification date and length, as a window keeps them */
struct afp_stamp {
    int64_t mod_ns;     /*!< nanoseconds since 1970 */
    uint64_t size;
};

struct afp_behind;
struct afp_window;

/* A hidden file's name, ".fuse_hidden" and two 8-digit hexadecimal numbers,
 * within AFP 2's 31 bytes, with its terminator */
#define AFP_HIDDEN_NAME_SIZE 29U

/*! @brief An open fork: the file it names and the open's client state */
struct afp_file_info {
    struct afp_file_info *largelist_next;
    uint64_t size;
    unsigned int did;
    /*! The node ID from the open or AFP 2's query, 0 without one */
    unsigned int cnid;
    unsigned int resource;
    unsigned short forkid;
    /*! The generation of the session that gave forkid */
    unsigned int session;
    unsigned char sync;
    unsigned char writable;
    /*! The AFP access mode its fork opened with, deny modes included */
    unsigned char fork_access;
    /*! Stored and loaded by atomics, by every taker of a write's answer */
    unsigned char dirty;
    /*! This record's open created the file */
    unsigned char created;
    /*! The kernel looked the name up just before the open */
    unsigned char looked_up;
    /*! The open found the directory cache's record of the file stale */
    unsigned char stale;
    /*! The file's name, the directory cache's key */
    char name[AFPC_MAX_NAME_BYTES];
    /*! The file's name in the volume's wire form */
    char basename[AFPC_MAX_NAME_BYTES];
    struct afp_turn send_turn;
    /*! Set once before the record is listed: a data fork that may read ahead */
    unsigned char reads_ahead;
    /*! Another fork of its file and kind is open for writing: written under
     * the open-fork list's lock, loaded with acquire */
    unsigned char writer_gate;
    pthread_mutex_t ahead_lock;
    /* Under ahead_lock: its window, its run of reads, and the date and
     * length its open or its last window gave */
    struct afp_window *window;
    uint64_t run_next;      /*!< where its last read ended, 0 for no run */
    uint64_t run;           /*!< the bytes read in a row up to run_next */
    struct afp_stamp stamp;
    unsigned char stamped;  /*!< whether stamp holds */

    /*! The open's reply's stamp, which no window replaces, set with stamp */
    struct afp_stamp open_stamp;
    /*! The server's clock had passed open_stamp's second at the open's ask */
    unsigned char open_settled;
    /*! fuse's mark of the open in its record of pages kept across opens */
    struct afp_kept_mark {
        unsigned int gen;       /*!< its slot's generation at the open */
        unsigned char alone;    /*!< its slot held its inode, no fork counted */
        unsigned char counted;  /*!< it counts in its slot */
    } kept;
    /*! The references held; the last put frees the record */
    unsigned int refs;
    /*! Its write-behind entry, written under its send turn and the ring's
     * lock, stored with release */
    struct afp_behind *behind;
    /*! Set as reads_ahead is: a data fork that may write behind */
    unsigned char writes_behind;
    /*! Under its send turn: a send of its held bytes met a reconnect that
     * failed: the release sends none, and its closes make no attempt */
    unsigned char gated;
    /*! Its first write's failure, a positive errno, stored with release under
     * its send turn */
    int failure;
    /*! The hidden file a change moved its file to, 0 for none, which the file's
     * last listed fork deletes at its close; under the open-fork list's lock */
    unsigned int hidden_did;
    unsigned int hidden_cnid;
    char hidden_name[AFP_HIDDEN_NAME_SIZE];
    char hidden_afp_name[AFP_HIDDEN_NAME_SIZE];
};

/* A resolved path: parent ID, last component in UNIX and wire form */
struct ml_target {
    unsigned int did;
    char name[AFPC_MAX_NAME_BYTES];
    char afp_name[AFPC_MAX_NAME_BYTES];
};

/* A fork whose close never left, and the session it is in */
struct afp_unclosed_fork {
    unsigned short forkid;
    unsigned int session;
};

struct dir_cache_entry;

/* The directory cache's counters: lookups by atomics, changes under lock */
struct dir_cache_counts {
    unsigned long hits;
    unsigned long misses;
    unsigned long negative_hits;
    unsigned long stat_hits;
    unsigned long fetches;
    unsigned long inserts;
    unsigned long evictions;
    unsigned long invalidations;
};

/* The slots of the changes the directory cache finds by node ID */
#define DIR_CACHE_CNID_SLOTS 64U

/* The directory cache (did.c), by parent ID and name, node ID and parent */
struct dir_cache {
    pthread_rwlock_t lock;
    struct dir_cache_entry **by_name;
    struct dir_cache_entry **by_cnid;
    struct dir_cache_entry **by_parent;
    uint32_t buckets;
    uint32_t count;
    uint32_t max_entries;
    uint32_t clock_hand;
    /* The listings begun so far, under the write lock: each one's serial */
    uint64_t listings;
    /* The changes counted and the requests numbered so far, by atomics */
    uint64_t changes;
    /* The latest purge; a request sent before it may be stale */
    uint64_t last_removal;
    /* The latest removal, per slot of its folder's ID */
    uint64_t removals[DIR_CACHE_CNID_SLOTS];
    /* The latest removal, per slot of its object's node ID */
    uint64_t cnid_removals[DIR_CACHE_CNID_SLOTS];
    /* The latest change a dropped entry carried, for new entries */
    uint64_t dropped_change;
    /* The latest change found by node ID, per slot of its low bits */
    uint64_t cnid_changes[DIR_CACHE_CNID_SLOTS];
    /* The lives' clock, clock_now() unless a test sets its own */
    time_t (*clock)(void);
    /* The ages' wall clock, time(2) unless a test sets its own */
    time_t (*wall)(void);
    struct dir_cache_counts stats;
};

#if 0
/* obsolete netatalk workaround flags */
#define VOLUME_EXTRA_FLAGS_VOL_CHMOD_KNOWN 0x1
#define VOLUME_EXTRA_FLAGS_VOL_CHMOD_BROKEN 0x2
#endif
#define VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE 0x4
#define VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX 0x8
#define VOLUME_EXTRA_FLAGS_NO_LOCKING 0x10
#define VOLUME_EXTRA_FLAGS_IGNORE_UNIXPRIVS 0x20
#define VOLUME_EXTRA_FLAGS_READONLY 0x40
#define VOLUME_EXTRA_FLAGS_FLUSH_ON_CLOSE 0x80
#define VOLUME_EXTRA_FLAGS_DENY_WRITE 0x100
#define VOLUME_EXTRA_FLAGS_KEEPCACHE 0x200

#define AFP_VOLUME_UNMOUNTED 0
#define AFP_VOLUME_MOUNTED 1
#define AFP_VOLUME_UNMOUNTING 2

#define AFP_VOLUME_DETACHED    0
#define AFP_VOLUME_ATTACHED    1
#define AFP_VOLUME_DETACHING   2

struct afp_volume {
    unsigned short volid;
    char flags;  /* This is from afpGetSrvrParms */
    unsigned short attributes; /* This is from VolOpen */
    unsigned short signature;  /* This is fixed or variable */
    time_t creation_date;
    time_t modification_date;
    time_t backup_date;
    struct statvfs stat;
    unsigned char mounted;
    unsigned char attached;
    char mountpoint[AFP_MOUNTPOINT_LEN];
    struct afp_server *server;
    char volume_name[AFP_VOLUME_NAME_UTF8_LEN];
    char volume_name_printable[AFP_VOLUME_NAME_UTF8_LEN];
    /* AFP pathname format is advertised by each volume, not the server. */
    unsigned char path_encoding;
    unsigned short dtrefnum;
    unsigned char no_desktop; /*!< whether FPOpenDT answered kFPCallNotSupported */
    char volpassword[AFP_VOLPASS_LEN];
    unsigned int extra_flags; /* This is a Netatalk Client specific field */
    time_t mount_time; /* Time when the volume was mounted */
    /* The mount's counts, stored once before it runs and loaded by a status,
     * by relaxed atomics; all 0 with no deferred sender */
    unsigned int readahead;     /*!< a window's places */
    unsigned int writebehind;   /*!< a fork's writes on their way */
    unsigned int prefetch;      /*!< quanta of the longest file read whole */
    unsigned char sender_failed; /*!< its deferred sender's make failed */

    struct dir_cache cache;

    /* Our journal of open forks, and how many of them are writable */
    struct afp_file_info *open_forks;
    unsigned int writable_forks;
    /* Records with a hidden file's mark, changed under open_forks_mutex */
    unsigned int hidden_forks;
    /* Records a new session left without their fork, until a close or the
     * unmount frees them */
    struct afp_file_info *forgotten_forks;
    pthread_mutex_t open_forks_mutex;
    /* Read-locked by an open; write-locked by a copy, a rename, a swap, an
     * unlink and a hidden file's delete */
    pthread_rwlock_t open_lock;

    /* The start of the volume's FUSE thread; made with the volume list */
    pthread_cond_t  startup_condition_cond;
    /*! guards starting, priv, destroyed_while_unmounting and unmount_owed,
     * with the condition: a leaf lock, under which no thread is joined */
    pthread_mutex_t startup_mutex;
    int starting; /*!< 1 until the mount runs or its thread ends */
    /*! FUSE's destroy came mid-unmount: the unmount joins the FUSE thread */
    unsigned char destroyed_while_unmounting;
    /*! an unmount no suspend refuses lost its swap to the one under way,
     * which unmounts as it after a refusal's restore */
    unsigned char unmount_owed;

    void *priv;   /* The FUSE handle, under startup_mutex */
    pthread_t thread; /* This is the per-volume thread */

    int mapping;

};

#define SERVER_STATE_CONNECTED 1
#define SERVER_STATE_DISCONNECTED 2
#define SERVER_STATE_CONNECTING 3
/* Taken off the server list; a request to it fails before it is sent. */
#define SERVER_STATE_DESTROYED 4

struct afp_versions {
    char        *av_name;
    int         av_number;
};

/* The server version, such as 4.7.0, is all zero when unknown. */
struct afpc_server_version {
    unsigned int major;
    unsigned int minor;
    unsigned int patch;
};

extern struct afp_versions afp_versions[];

/* The cache line hot data starts on: Apple's arm64 cores have 128 bytes */
#if defined(__aarch64__) || defined(__arm64__)
#define AFP_LINE 128
#else
#define AFP_LINE 64
#endif
_Static_assert((AFP_LINE & (AFP_LINE - 1)) == 0, "AFP_LINE is a power of two");

/* A connection never has more requests out than afpd's replay cache covers */
#define DSI_RING_MAX 128U

/* A slot is free, its request is the server's, or its reply is in */
#define DSI_SLOT_FREE 0
#define DSI_SLOT_OUT 1
#define DSI_SLOT_DONE 2

/*! @brief A request's place on the wire, in its connection's ring */
struct dsi_slot {
    /* Written once under the state lock, by the sender holding the wire
     * lock, before it is OUT; read with no lock after a look-up */
    uint64_t turn;              /*!< its place in the order sent */
    unsigned short requestid;
    /*! the AFP command, or the DSI command of DSI's own exchanges */
    unsigned char command;
    unsigned char dsi_command;  /*!< the DSI command its reply repeats */
    /*! seconds the head may go without a reply, DSI_NO_LIMIT for none */
    unsigned short wait;
    unsigned int generation;    /*!< the connection it went out on */
    /* Under the state lock */
    unsigned char state;        /*!< DSI_SLOT_FREE, _OUT or _DONE */
    /*! a receive pass is filling the caller's storage */
    unsigned char receiving;
    /*! the give-up or failed write waiting for that pass to let go */
    unsigned char pass_waiters;
    /*! the caller's record: NULL for no wait, once given up, after a failed
     * write, at done, and at every free */
    struct dsi_call *call;
    /*! made with the ring; broadcast at done, and at a pass's end where a
     * pass waiter waits */
    pthread_cond_t done;
};

/*! @brief A connection's request ring, its reply clock and its ending marks */
struct dsi_ring {
    pthread_mutex_t lock;       /*!< the state lock */
    /*! a slot a reply frees, a place given back, and the ring's end */
    pthread_cond_t place;
    /*! the ring's end and each change of the ending mark */
    pthread_cond_t state;
    /*! a turn's slot is slots[turn % DSI_RING_MAX] */
    struct dsi_slot slots[DSI_RING_MAX];
    /*! the places the full check counts, 1 to DSI_RING_MAX: the session's
     * replay cache, or DSI_RING_MAX where its open names none */
    unsigned int length;
    uint64_t head;      /*!< the oldest turn the server is not done with */
    uint64_t tail;      /*!< the next turn */
    unsigned int reserved;  /*!< places of senders not yet holding a turn */
    /*! the last generation whose slots the end has failed and freed */
    unsigned int ended;
    /*! CLOCK_MONOTONIC time of the reply clock's last restart */
    struct timespec restarted;
    /*! the generation whose write side the session end shut, or 0 */
    unsigned int half_closed;
    /*! the DSI_ENDING_* name of a session end's or suspend's setter, stored
     * with release under the state lock and loaded with acquire outside it */
    alignas(AFP_LINE) unsigned char ending;
    /*! the sleeping flag, 1 from a suspend's end until a resume takes it,
     * stored as the ending mark is */
    unsigned char suspended;
    /*! the sends that waited for a place; the senders' and callers' line */
    alignas(AFP_LINE) uint64_t place_waits;
    uint64_t place_wakes;       /*!< their returns from the wait */
    uint64_t call_wakes;        /*!< a call's waiters' returns from the wait */
    /*! CLOCK_MONOTONIC seconds of the last frame written, a tickle's too;
     * stored and loaded by atomics, outside the state lock */
    int64_t last_frame;
};

/*! @brief The deferred sender's port: its posts, first in, first out */
struct dsi_port {
    /* Under the ring's state lock */
    struct dsi_post *first;
    struct dsi_post *last;
    pthread_cond_t posted;  /*!< a post linked, or the port closed */
    unsigned char closed;
    uint64_t posts;         /*!< the posts linked */
    uint64_t pops;          /*!< the posts taken off the list */
};

/* The entries a ring of windows or of write-behind entries holds at most */
#define AFP_RING_ENTRIES 128U
/* The spare quanta a server keeps at most, readahead's bound */
#define AFP_SPARES 64U
/* A mount's counts, readahead and writebehind from 0 (off), prefetch from 1;
 * writebehind's most is the width of an entry's mask of writes on their way */
#define AFP_READAHEAD_DEFAULT 32U
#define AFP_READAHEAD_MAX AFP_SPARES
#define AFP_WRITEBEHIND_DEFAULT 32U
#define AFP_WRITEBEHIND_MAX 64U
#define AFP_PREFETCH_DEFAULT 1U
#define AFP_PREFETCH_MAX 128U

/*! @brief The read-ahead ring: its windows, by number */
struct afp_ahead_ring {
    /* Written under the lock: the keys and the count taken at a take and a
     * give-back, each with release; the entries at a make */
    alignas(AFP_LINE) unsigned int taken;
    unsigned int made;
    /*! the window's fork's node ID, 1 for none, 0 for a free entry */
    uint32_t keys[AFP_RING_ENTRIES];
    struct afp_window *entries[AFP_RING_ENTRIES];
    alignas(AFP_LINE) pthread_mutex_t lock;     /*!< a leaf */
};

/*! @brief The directory and name of a write-behind entry's fork */
struct afp_ring_name {
    uint64_t hash;      /*!< rings_name_hash() of the name */
    uint32_t did;
};

/*! @brief The write-behind ring: its entries, by number */
struct afp_behind_ring {
    /* Written as the read-ahead ring's are, the names with the keys */
    alignas(AFP_LINE) unsigned int taken;
    unsigned int made;
    uint32_t keys[AFP_RING_ENTRIES];
    struct afp_ring_name names[AFP_RING_ENTRIES];
    struct afp_behind *entries[AFP_RING_ENTRIES];
    alignas(AFP_LINE) pthread_mutex_t lock;     /*!< a leaf */
};

/*! @brief A quantum, a spare or one its giver frees */
struct afp_spare {
    alignas(16) void *quantum;  /*!< no spare spans a line */
    size_t size;
};

/*! @brief A server's spare quanta, last given back on top, and mount counts */
struct afp_spares {
    alignas(AFP_LINE) pthread_mutex_t lock;     /*!< a leaf, the loop's too */
    unsigned int count;
    /*! a window's places, and the spares kept, or one where it is 0; both
     * counts set before the mount */
    unsigned int readahead;
    unsigned int writebehind;   /*!< a write-behind entry's writes */
    struct afp_spare spare[AFP_SPARES];
};

/* The stop of a server's deferred sender, given the sender's record */
typedef void (*afp_stop_hook)(void *arg);

struct afp_server {

    /* The quantum is the largest read or write one request carries. */
    unsigned int quantum;

    unsigned int tx_delay;

    /* Connection information */
    //the linked list returned by getaddrinfo
    struct addrinfo *address;
    //the address we successfully connected to
    struct addrinfo *used_address;
    int fd;
    int hold_frames;    /*!< afpc_dsi_may_hold() of fd, at its connect */

    /* The loop's counters, then the senders' on a line of their own */
    struct {
        uint64_t runt_packets;
        uint64_t incoming_dsi;
        uint64_t rx_bytes;
        alignas(AFP_LINE) uint64_t tx_bytes;
        /* It counts AFP requests sent, by command code. */
        uint64_t commands[UINT8_MAX + 1];
    } stats;

    /* General information */
    char server_name[AFP_SERVER_NAME_LEN];
    char server_name_utf8[AFP_SERVER_NAME_UTF8_LEN];
    char server_name_printable[AFP_SERVER_NAME_UTF8_LEN];
    /* Authority supplied by the client when this session was created.  This
     * is distinct from the name advertised by FPGetSrvrInfo. */
    char requested_hostname[AFP_SERVER_NAME_UTF8_LEN];
    int requested_port;

    char machine_type[17];
    /* The server software's version comes from machine_type. */
    struct afpc_server_version server_version;
    char icon[AFP_SERVER_ICON_LEN];
    char signature[16];
    unsigned short flags;
    int connect_state;
    enum afpc_server_type server_type;

    /* This is the time we connected */
    time_t connect_time;
    /*! FPGetSrvrParms' Unix second in the high half, its arrival's monotonic
     * time in sixteenths, rounded up, in the low; 0 for none */
    uint64_t time_sample;
    /*! The monotonic clock in nanoseconds, which a test may replace */
    uint64_t (*monotonic)(void);

    /* AFP 2.x timestamps use the server's local clock.  This is the
     * server-minus-client offset calculated from FPGetSrvrParms. */
    time_t time_offset;

    /* UAMs */
    unsigned int supported_uams;
    unsigned int using_uam;

    /* Authentication */
    char username[AFP_MAX_USERNAME_LEN];
    char password[AFP_MAX_PASSWORD_LEN];
    /*! whether the session's last login sent a password, which a reconnect
     * then needs; stored and loaded by atomics */
    unsigned char password_login;

    /* Session */
    struct afp_token token;
    char token_ended; /*!< the server ended the session the token names */
    char reconnect_in_progress;
    /*! the last reconnect's AFP_OUTCOME_*, under its end's mutex */
    unsigned char reconnect_outcome;
    /*! 1 from a shutdown notice, 2 once a reconnect has begun after it, 0
     * from that reconnect's connected end; by atomics */
    unsigned char shutdown_gate;

    /* Versions */
    unsigned char requested_version;
    unsigned char versions[SERVER_MAX_VERSIONS];
    struct afp_versions *using_version;

    /* Volumes */
    unsigned char num_volumes;
    struct afp_volume *volumes;

    void *dsi;
    unsigned int exit_flag;

    struct dsi_ring ring;
    struct dsi_port port;
    struct dsi_post post;   /*!< the server's own, AFP_POST_SERVER */
    /*! set once before the mount runs, taken once by the removal */
    afp_stop_hook stop_hook;
    void *stop_arg;
    struct afp_ahead_ring ahead_ring;
    struct afp_behind_ring behind_ring;
    struct afp_spares spares;
    /* The last request ID taken: written under send_mutex and the ring's
     * state lock, read under either */
    unsigned short lastrequestid;
    /* Incremented on each reconnect; the loop's, off the senders' line */
    alignas(AFP_LINE) unsigned int connection_generation;
    /* Incremented when a reconnect starts a new AFP session */
    unsigned int session_generation;
    /* Forks whose close never left, to close in the session they are in */
    struct afp_unclosed_fork *unclosed_forks;
    unsigned int num_unclosed_forks;
    pthread_mutex_t unclosed_forks_mutex;

    /* Whether the last DSIOpenSession reply names an AFP 3.3+ replay cache,
     * written under the ring's state lock */
    unsigned char supports_replay_cache;


    char loginmesg[200];

    /* This is the data for the incoming buffer */
    char *incoming_buffer;
    int data_read;
    int bufsize;
    /* Payload bytes of a frame being dropped still to be read. */
    size_t discard_remaining;
    /* Payload bytes of the read reply in progress already in its buffer. */
    size_t stream_read;
    /* The connection generation whose stream the receive state follows. */
    unsigned int rx_generation;
    /* The receive low-water mark afpc_dsi_recv() last set on the socket, or
     * -1 where the socket refused one and holds back nothing. */
    int rx_lowat;
    /* The turn of the slot the reply in progress answers while rx_match is
     * 1; rx_match is 0 for a reply of no slot, -1 until its header is in */
    uint64_t rx_turn;
    signed char rx_match;

    /* The wire lock: a sender holds it to take its turn and ID and to write
     * its frame, never while it waits for a place */
    alignas(AFP_LINE) pthread_mutex_t send_mutex;

    /* Serialises the stateless daemon's commands on this server */
    pthread_mutex_t op_mutex;
    /* Set, under the server list's lock, once the stateless daemon's
     * connect has handed the session to its client */
    int daemon_session;

    /* This is for user mapping */
    struct passwd passwd;
    /* The name passwd points at, the server's own */
    char passwd_name[256];
    unsigned int server_uid, server_gid;
    int server_gid_valid;

    struct afp_server *next;

    /* Reference counting for safe multi-threaded access */
    int refcount;

    /* The attention quantum this side offers in DSIOpenSession. */
    unsigned int attention_quantum;

};

/* An offset is a line, as afp_server_init() aligns the record to AFP_LINE */
#define AFP_STARTS_LINE(member) \
    _Static_assert(offsetof(struct afp_server, member) % AFP_LINE == 0, \
                   #member " starts a line")
AFP_STARTS_LINE(stats);
AFP_STARTS_LINE(stats.tx_bytes);
AFP_STARTS_LINE(send_mutex);
AFP_STARTS_LINE(ring);
AFP_STARTS_LINE(ring.ending);
AFP_STARTS_LINE(ring.place_waits);
AFP_STARTS_LINE(connection_generation);
#undef AFP_STARTS_LINE

static inline int afp_server_reconnect_is_in_progress(
    const struct afp_server *server)
{
    return __atomic_load_n(&server->reconnect_in_progress,
                           __ATOMIC_ACQUIRE) != 0;
}

/*! @brief The sleeping flag of the server's ring, loaded with acquire */
static inline int afp_server_is_suspended(const struct afp_server *server)
{
    return __atomic_load_n(&server->ring.suspended, __ATOMIC_ACQUIRE) != 0;
}

/*! @brief The ending mark of the server's ring, loaded with acquire */
static inline unsigned char afpc_dsi_ending_name(
    const struct afp_server *server)
{
    return __atomic_load_n(&server->ring.ending, __ATOMIC_ACQUIRE);
}

/*! @brief Whether the session winds down, sleeps or is told of a shutdown */
static inline int afp_server_writes_through(const struct afp_server *server)
{
    /* The mark first: a reader that misses the suspend's clear sees the flag
     * it set before. */
    int marked = afpc_dsi_ending_name(server) != 0;
    afpc_point(AFPC_POINT_WRITES_THROUGH, NULL);
    return marked || afp_server_is_suspended(server)
           || __atomic_load_n(&server->shutdown_gate, __ATOMIC_ACQUIRE) != 0;
}

static inline unsigned int afp_server_connection_generation(
    const struct afp_server *server)
{
    return __atomic_load_n(&server->connection_generation,
                           __ATOMIC_ACQUIRE);
}

static inline unsigned int afp_server_next_connection_generation(
    struct afp_server *server)
{
    return __atomic_add_fetch(&server->connection_generation, 1,
                              __ATOMIC_ACQ_REL);
}

static inline void afp_server_connection_generation_init(
    struct afp_server *server)
{
    __atomic_store_n(&server->connection_generation, 0,
                     __ATOMIC_RELEASE);
}

/*! @brief The number of new AFP sessions the server's reconnects started */
static inline unsigned int afp_server_session_generation(
    const struct afp_server *server)
{
    return __atomic_load_n(&server->session_generation, __ATOMIC_ACQUIRE);
}

/*! @brief Count a new AFP session a reconnect starts */
static inline void afp_server_next_session_generation(
    struct afp_server *server)
{
    __atomic_add_fetch(&server->session_generation, 1, __ATOMIC_ACQ_REL);
}

struct afp_comment {
    unsigned int maxsize;
    unsigned int size;
    char *data;
};

struct afp_icon {
    unsigned int maxsize;
    unsigned int size;
    char *data;
};

/* Desktop database results intentionally carry no desktop reference number.
 * The reference is session-private state owned by struct afp_volume. */
struct afp_icon_info {
    uint32_t tag;
    uint32_t filetype;
    uint16_t size;
    uint8_t icontype;
};

/*! @brief An FPGetAPPL answer: the application's tag, parameters and name */
struct afp_appl {
    uint16_t bitmap;
    uint32_t tag;
    struct afp_dirent file;
    char name[AFPC_MAX_NAME_BYTES];
};

#define AFP_DEFAULT_ATTENTION_QUANTUM 1024

int init_uams(void);

unsigned int find_uam_by_name(const char *name);
char *uam_bitmap_to_string(unsigned int bitmap);


char *get_uam_names_list(char *names, size_t size);

unsigned int default_uams_mask(void);

enum afpc_server_type afp_identify_machine_type(const char *machine_type);
int server_version_parse(const char *text,
                         struct afpc_server_version *version);
int server_version_at_least(const struct afpc_server_version *version,
                            unsigned int major, unsigned int minor,
                            unsigned int patch);
void afp_server_identify(struct afp_server * s);
int afp_server_is_apple(const struct afp_server *s);
int afp_server_reports_fork_length(const struct afp_server *s);
int afp_server_copies_files(const struct afp_server *s);
int afp_server_drops_long_commands(const struct afp_server *s);
int afp_server_continues_sessions(const struct afp_server *s);
int afp_server_gives_directory_ids_to_files(const struct afp_server *s);
int afp_server_keeps_unset_ids(const struct afp_server *s);
int afp_server_runs_requests_in_order(const struct afp_server *s);
int afp_server_keeps_directory_modes(const struct afp_server *s);
void afp_server_fill_basic(const struct afp_server *server,
                           struct afpc_server_info *basic);

struct afp_volume *find_volume_by_name(struct afp_server * server,
                                       char *volname);

struct afp_connection_request {
    unsigned int uam_mask;
    struct afpc_url url;
};

/* What FPGetSrvrInfo reports about a server */
struct afp_server_status {
    char server_name[AFP_SERVER_NAME_LEN];
    char server_name_utf8[AFP_SERVER_NAME_UTF8_LEN];
    char server_name_printable[AFP_SERVER_NAME_UTF8_LEN];
    char machine_type[AFP_MACHINETYPE_LEN + 1];
    char signature[AFP_SIGNATURE_LEN];
    char icon[AFP_SERVER_ICON_LEN];
    unsigned char versions[SERVER_MAX_VERSIONS];
    unsigned int supported_uams;
    unsigned short flags;
};

int afp_list_volnames(struct afp_server * server, char *names, int max);

void afp_default_url(struct afpc_url *url);
int afp_parse_url(struct afpc_url *url, const char *text);
int afp_parse_url_quiet(struct afpc_url *url, const char *text);

/* User mapping */
int afp_detect_mapping(struct afp_volume * volume);

/* These are some functions that help with simple status text generation */

int afp_status_header(char *text, int *len);
int afp_status_server(struct afp_server * s, char *text, int *len);


struct afp_server *afp_server_full_connect(void *priv,
                                           struct afp_connection_request *req);

void *just_end_it_now(void *other);
void add_fd_and_signal(int fd);
void loop_disconnect(struct afp_server *s);
void loop_end_generation(struct afp_server *s, unsigned int generation,
                         int error);
void loop_close_descriptor(struct afp_server *s, int fd);
int loop_has_ended(void);
int loop_hook_returned(void);
int loop_runs_elsewhere(void);
void afp_wait_for_started_loop(void);


struct afp_versions *pick_version(unsigned char *versions,
                                  unsigned char requested);
int pick_uam(unsigned int u1, unsigned int u2);

int afp_server_login(struct afp_server *server,
                     char *mesg, unsigned int *l, unsigned int max);
void afp_server_take_token(struct afp_server *server);
void afp_server_token_ended(struct afp_server *server);
int afp_server_passwd(struct afp_server *server,
                      char *username, char *oldpasswd, char *newpasswd);


int afp_dologin(struct afp_server *server,
                unsigned int uam, char *username, char *passwd);

int afp_dopasswd(struct afp_server *server,
                 unsigned int uam, char *username,
                 char *oldpasswd, char *newpasswd);

void afp_free_server(struct afp_server **server);

struct afp_server *afp_server_init(struct addrinfo * address);
struct addrinfo *afp_get_address(void *priv, const char *hostname,
                                 unsigned int port);


int afp_main_loop(int command_fd);
int afp_main_quick_startup(pthread_t *thread);

/* afp_server_reconnect()'s answers past 1: another thread reconnects the
 * server, or its session end or suspend refuses a reconnect */
#define AFP_RECONNECT_ELSEWHERE 2
#define AFP_RECONNECT_ENDING 3
int afp_server_reconnect(struct afp_server * s, char *mesg,
                         unsigned int *l, unsigned int max);
int afp_server_reconnects_here(const struct afp_server *server);

/*! @brief Whether another thread's reconnect of the server is under way */
static inline int afp_server_reconnects_elsewhere(
    const struct afp_server *server)
{
    return afp_server_reconnect_is_in_progress(server)
           && !afp_server_reconnects_here(server);
}

/* A reconnect's outcome, which its end hands the threads waiting beside it:
 * start again where it made no attempt */
#define AFP_OUTCOME_AGAIN 0
#define AFP_OUTCOME_CONNECTED 1
#define AFP_OUTCOME_FAILED 2
/* The wait's answer where it met no reconnect: an end waited out */
#define AFP_OUTCOME_END_WAITED 3
/* The wait's generation for a refusal beside a reconnect */
#define AFP_AWAIT_BESIDE_RECONNECT 0U
int afp_server_await_reconnect(struct afp_server *server,
                               unsigned int generation);
void afp_server_wake_waiters(void);
void afp_server_shutdown_notice(struct afp_server *s);
int afp_server_exit_drain(struct afp_server *s);
void afp_server_await_unmounts(struct afp_server *s);
int afp_bytes_lost_take(void);
int afp_server_suspend(struct afp_server *s);
int afp_server_resume(struct afp_server *s, char *mesg, unsigned int *l,
                      unsigned int max);
int afp_server_restart(struct afp_server *s, struct addrinfo *address,
                       const char *password, char *mesg, unsigned int *l,
                       unsigned int max);
int afp_server_connect(struct afp_server *server, int full);
int afp_server_probe(struct addrinfo *address,
                     struct afp_server_status *status,
                     const struct addrinfo **answered);
void afp_server_adopt_status(struct afp_server *server,
                             const struct afp_server_status *status);
int afp_server_open_session(struct afp_server *server);
/* A server identity is usable for session reuse only when FPGetSrvrInfo
 * supplies a nonzero 16-byte signature.  Some deployed servers omit
 * kSrvrSig despite supplying a configured signature. */
int afp_signature_is_valid(const char signature[AFP_SIGNATURE_LEN]);
int afp_server_has_valid_signature(const struct afp_server *server);

/* Replace the address list used for future connections.  address ownership
 * transfers to server. */
void afp_server_replace_address(struct afp_server *server,
                                struct addrinfo *address);

struct afp_server *afp_server_complete_connection(
    void *priv,
    struct afp_server * server, char *username, char *password,
    unsigned int requested_version, unsigned int uam_mask);

int afp_connect_volume(struct afp_volume * volume, struct afp_server * server,
                       char *mesg, unsigned int *l, unsigned int max);
int something_is_mounted(struct afp_server * server);
int something_is_attached(const struct afp_server *server,
                          const struct afp_volume *except);
void afp_free_volumes(struct afp_volume *volumes, unsigned int count);

struct afp_server *find_server_by_address(struct addrinfo * address);
struct afp_server *find_server_by_pointer(struct afp_server * target);
struct afp_server *find_server_by_signature(char *signature);
struct afp_server *find_server_by_name(char *name);
int server_still_valid(struct afp_server * server);

/* Reference-counted server lookups for multi-threaded use.
 * These atomically find and hold a reference. Caller must
 * call afp_server_release() when done with the returned pointer. */
struct afp_server *afp_server_find_by_name_hold(char *name);
struct afp_server *afp_server_find_by_address_hold(struct addrinfo * address);
struct afp_volume *afp_volume_find_by_pointer_hold(void *id);
struct afp_volume *afp_volume_find_by_mountpoint_hold(const char *mountpoint);

void afp_server_hold(struct afp_server *s);
void afp_server_release(struct afp_server *s);
struct afp_server **afp_server_hold_listed(size_t *count);

void afp_lock_server_list(void);
void afp_unlock_server_list(void);

struct afp_server *get_server_base(void);
int afp_server_remove(struct afp_server * server);
void afp_server_set_stop_hook(struct afp_server *s, afp_stop_hook hook,
                              void *arg);
void afp_server_run_stop_hook(struct afp_server *s);
/* afp_server_prepare_end()'s answers */
#define AFP_END_TOOK 0
#define AFP_END_BESIDE 1
#define AFP_END_REFUSED 2
int afp_server_prepare_end(struct afp_server *s, int refusable);
int afp_server_logout(struct afp_server *s);

int afp_detach_volume(struct afp_volume * volume);
/* afp_unmount_volume()'s answers where the unmount did not run, beside the
 * front end's refusal, -1 */
#define AFP_UNMOUNT_NOT_MOUNTED (-2)
#define AFP_UNMOUNT_UNDER_WAY (-3)
#define AFP_UNMOUNT_SUSPENDING (-4)
int afp_unmount_volume(struct afp_volume * volume, int refusable);
int afp_unmount_all_volumes(struct afp_server * server);
void afp_volume_start_begun(struct afp_volume *v);
void afp_volume_start_ended(struct afp_volume *v);
void afp_volume_await_start(struct afp_volume *v);

#define volume_is_readonly(x) (((x)->attributes&kReadOnly) || \
	((x)->extra_flags & VOLUME_EXTRA_FLAGS_READONLY))

int afp_opendt(struct afp_volume *volume, unsigned short *refnum);

int afp_closedt(struct afp_server * server, unsigned short refnum);

int afp_getcomment(struct afp_volume *volume, unsigned int did,
                   const char *pathname, struct afp_comment * comment);

int afp_addcomment_sized(struct afp_volume *volume, unsigned int did,
                         const char *pathname, const void *comment,
                         size_t comment_size);

int afp_geticon(struct afp_volume * volume, unsigned int filecreator,
                unsigned int filetype, unsigned char icontype,
                unsigned short length, struct afp_icon * icon);
int afp_geticoninfo(struct afp_volume *volume, unsigned int filecreator,
                    unsigned short index, struct afp_icon_info *info);
int afp_getappl(struct afp_volume *volume, unsigned int filecreator,
                unsigned short index, unsigned short bitmap,
                struct afp_appl *appl);

/* The protocol layer's calls (afp_*): one per AFP command, and the pipelined
 * operations of proto_pipeline.c, sent ahead of their replies */

/* A send's result for a frame that did not leave whole: no answer */
#define AFP_NEVER_LEFT (-ESHUTDOWN)

int afpc_dsi_unanswered(int rc);
unsigned short afpc_dsi_fork(const struct afp_server *server,
                             unsigned int session, unsigned short forkid);

/*! @brief A pipelined operation's request, in its owner's storage */
struct afp_call {
    struct dsi_call dsi;        /*!< the DSI layer's record of it */
    struct afp_server *server;  /*!< the server its ask sent it to */
};

int afp_call_wait(struct afp_call *call);
void afp_call_give_up(struct afp_call *call);
int afp_call_refusal(const struct afp_call *call);

/* A call's finish, run by the thread that ends it */
int afp_call_arm_finish(struct afp_call *call, void (*finish)(void *owner),
                        void *owner);

/* The deferred sender's posts */
void afp_post_arm(struct dsi_post *post, struct afp_call *call);
uint64_t afp_calls_done(struct dsi_post *post, struct afp_call *const *calls,
                        unsigned int count, int *results);

/* Things you want to do to a server */

int afp_getsrvrmsg(struct afp_server *server, unsigned short messagetype,
                   unsigned char utf8, char *mesg);

int afp_login(struct afp_server *server, const char *uaname,
              char *userauthinfo, unsigned int userauthinfo_len,
              struct afp_rx_buffer *rx);

int afp_loginext(struct afp_server *server, const char *uaname,
                 const char *username,
                 char *userauthinfo, unsigned int userauthinfo_len,
                 struct afp_rx_buffer *rx);

int afp_changepassword(struct afp_server *server, const char *uaname,
                       char *userauthinfo, unsigned int userauthinfo_len,
                       struct afp_rx_buffer *rx);

int afp_logincont(struct afp_server *server, unsigned short id,
                  char *userauthinfo, unsigned int userauthinfo_len,
                  struct afp_rx_buffer *rx);

int afp_getsessiontoken(struct afp_server * server, int type,
                        unsigned int timestamp, struct afp_token *outgoing_token,
                        struct afp_token * incoming_token);
int afp_disconnectoldsession(struct afp_server * server, int type,
                             struct afp_token * token);

int afp_getsrvrparms(struct afp_server *server);

int afp_logout(struct afp_server *server);

int afp_mapname(struct afp_server * server, unsigned char subfunction,
                char *name, unsigned int *id);

int afp_mapid(struct afp_server * server, unsigned char subfunction,
              unsigned int id, char *name);

int afp_getuserinfo(struct afp_server * server, int thisuser,
                    unsigned int userid, unsigned short bitmap,
                    unsigned int *newuid, unsigned int *newgid);

int afp_zzzzz(struct afp_server *server);

int afp_volopen(struct afp_volume * volume,
                unsigned short bitmap, char *password);

int afp_readext_ask(struct afp_server *server, unsigned short forkid,
                    unsigned int session, uint64_t offset, uint64_t count,
                    const unsigned char *gate, unsigned char flags,
                    struct afp_call *call, struct afp_rx_buffer *rx);
int afp_writeext_ask(struct afp_server *server, unsigned short forkid,
                     unsigned int session, uint64_t offset, uint64_t count,
                     const char *data, struct afp_call *call, uint64_t *reply);

/* Lookups of names in directories, AFP_LOOKUPS_TOGETHER at most at once */
#define AFP_LOOKUPS_TOGETHER 8
int afp_getfiledirparms_ask(struct afp_volume *volume, unsigned int did,
                            unsigned int filebitmap, unsigned int dirbitmap,
                            const char *pathname, struct afp_call *call,
                            struct afp_dirent *e);
void afp_getfiledirparms_all(struct afp_volume *volume,
                             const unsigned int *dids,
                             unsigned int filebitmap, unsigned int dirbitmap,
                             const char *const *pathnames,
                             unsigned int count, struct afp_dirent *entries,
                             int *results);
int afp_getfiledirparms(struct afp_volume *volume, unsigned int did,
                        unsigned int filebitmap, unsigned int dirbitmap, const char *pathname,
                        struct afp_dirent *e);
int afp_getfiledirparms_named(struct afp_volume *volume, unsigned int did,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              const char *pathname, struct afp_dirent *e,
                              char *name, size_t size);
int afp_resolveid(struct afp_volume *volume, unsigned int fileid,
                  unsigned int filebitmap, struct afp_dirent *e, char *name,
                  size_t size);

int afp_openfork_ask(struct afp_volume *volume, unsigned char forktype,
                     unsigned int dirid, unsigned short accessmode,
                     unsigned short bitmap, const char *filename,
                     struct afp_call *call, struct afp_file_info *fp);
int afp_delete_ask(struct afp_volume *volume, unsigned int dirid,
                   const char *pathname, struct afp_call *call);
void afp_calls_wait(struct afp_call *calls, unsigned int sent, int *results);

/* The most requests of one change sent together */
#define AFP_ASKS_TOGETHER 4

/*! @brief One FPMoveAndRename of a change, its names in wire form */
struct afp_move {
    unsigned int from_did;
    const char *from_name;
    unsigned int to_did;
    const char *to_name;
};

/*! @brief One FPGetFileDirParms behind a change's moves, by wire name */
struct afp_read {
    unsigned int did;
    const char *name;
    struct afp_dirent *e;
};

void afp_moves_read(struct afp_volume *volume, const struct afp_move *moves,
                    unsigned int count, const struct afp_read *reads,
                    unsigned int nreads, int *results);
int afp_send_again(struct afp_volume *volume,
                   int (*send)(struct afp_volume *volume, void *arg),
                   void *arg);
void afp_copy_exchange(struct afp_volume *volume, unsigned int srcdid,
                       const char *srcname, unsigned int dstdid,
                       const char *tmpname, const char *dstname,
                       int results[2]);
void afp_closefork_delete(struct afp_volume *volume, unsigned short forkid,
                          unsigned int session, unsigned int did,
                          const char *name, int results[2]);

/* Requests in order, each needing the effect of the one before, for a server
 * that runs a session's requests in order */
unsigned int afp_createfile_open_ask(struct afp_volume *volume,
                                     unsigned int did, const char *basename,
                                     unsigned char forktype,
                                     unsigned short accessmode,
                                     unsigned short bitmap,
                                     struct afp_file_info *fp,
                                     struct afp_call calls[2],
                                     int results[2]);
void afp_setfiledirparms_read(struct afp_volume *volume, unsigned int did,
                              const char *pathname, unsigned short bitmap,
                              const struct afp_dirent *set,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              struct afp_dirent *e, int results[2]);
void afp_close_delete_copy(struct afp_volume *volume, unsigned short forkid,
                           unsigned int srcdid, const char *srcname,
                           unsigned int dstdid, const char *dstname,
                           int results[3]);
void afp_setfiledirparms_open(struct afp_volume *volume, unsigned int did,
                              const char *basename, unsigned short bitmap,
                              const struct afp_dirent *set,
                              unsigned short accessmode,
                              unsigned short openbitmap,
                              struct afp_file_info *fp, int results[2]);

int afp_enumerate(struct afp_volume * volume,
                  unsigned int dirid,
                  unsigned int filebitmap, unsigned int dirbitmap,
                  unsigned short reqcount,
                  unsigned short startindex,
                  const char *path,
                  struct afp_listing *l);

int afp_enumerateext(struct afp_volume * volume,
                     unsigned int dirid,
                     unsigned int filebitmap, unsigned int dirbitmap,
                     unsigned short reqcount,
                     unsigned short startindex,
                     const char *path,
                     struct afp_listing *l);

int afp_enumerateext2(struct afp_volume * volume,
                      unsigned int dirid,
                      unsigned int filebitmap, unsigned int dirbitmap,
                      unsigned short reqcount,
                      unsigned long startindex,
                      const char *path,
                      struct afp_listing *l);

/* A listing's first page with its count, and its pages ahead: at most
 * AFP_LISTING_PAGES asked for and not taken */
#define AFP_LISTING_PAGES 16
struct afp_listing_queue;
int afp_enumerateext2_counted(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              unsigned int folderbitmap,
                              const char *pathname, struct afp_listing *l,
                              struct afp_dirent *folder,
                              unsigned int *entries);
struct afp_listing_queue *afp_enumerateext2_queue(struct afp_volume *volume,
                                                  unsigned int dirid,
                                                  unsigned int filebitmap,
                                                  unsigned int dirbitmap,
                                                  unsigned short reqcount,
                                                  unsigned long startindex,
                                                  const char *pathname);
int afp_enumerateext2_ask(struct afp_listing_queue *q);
int afp_enumerateext2_take(struct afp_listing_queue *q,
                           struct afp_listing *page);
void afp_enumerateext2_end(struct afp_listing_queue *q);

int afp_openfork(struct afp_volume * volume,
                 unsigned char forktype,
                 unsigned int dirid,
                 unsigned short accessmode,
                 unsigned short bitmap,
                 const char *filename,
                 struct afp_file_info *fp);

int afp_read(struct afp_volume * volume, unsigned short forkid,
             uint32_t offset,
             uint32_t count, struct afp_rx_buffer * rx);

int afp_readext(struct afp_volume * volume, unsigned short forkid,
                uint64_t offset,
                uint64_t count, struct afp_rx_buffer * rx);

/*! @brief An FPGetVolParms ask's record: its volume and its counts in blocks */
struct afp_volparms {
    struct afp_volume *volume;
    struct statvfs stat;
};

int afp_getvolparms_request(struct afp_volume *volume, unsigned short bitmap,
                            char *frame, size_t size);
int afp_getvolparms_ask(struct afp_volume *volume, unsigned short bitmap,
                        struct afp_call *call, struct afp_volparms *r);


int afp_createdir(struct afp_volume * volume, unsigned int dirid,
                  const char *pathname, unsigned int *did_p);

int afp_delete(struct afp_volume * volume,
               unsigned int dirid, const char *pathname);

int afp_copyfile(struct afp_volume * volume,
                 unsigned int srcdid, const char *srcname,
                 unsigned int dstdid, const char *dstname);


int afp_createfile(struct afp_volume * volume, unsigned char flag,
                   unsigned int did, const char *pathname);

int afp_write(struct afp_volume * volume, unsigned short forkid,
              unsigned char flag, uint32_t offset, uint32_t reqcount,
              char *data, uint32_t *written);

int afp_writeext(struct afp_volume * volume, unsigned short forkid,
                 unsigned char flag, uint64_t offset, uint64_t reqcount,
                 char *data, uint64_t *written);

int afp_flushfork(struct afp_volume *volume, unsigned short forkid,
                  unsigned char flags);

int afp_syncfork(struct afp_volume *volume, unsigned short forkid,
                 unsigned char flags);

int afp_closefork(struct afp_server *server, unsigned short forkid,
                  unsigned char flags);
int afp_getforkparms(struct afp_server *server, unsigned short forkid,
                     unsigned short bitmap, struct afp_dirent *e);
/* An FPGetForkParms request's bytes: the DSI header's 16 and its own 6 */
#define AFP_FORKPARMS_REQUEST 22
void afp_getforkparms_request(struct afp_server *server, unsigned short forkid,
                              unsigned short bitmap, char *frame);
int afp_getforkparms_reply(struct afp_server *server, char *buf,
                           unsigned int size, void *other);
int afp_getforkparms_ask(struct afp_server *server, unsigned short forkid,
                         unsigned short bitmap, struct afp_call *call,
                         struct afp_dirent *e);
int afp_setfiledirparms(struct afp_volume * volume,
                        unsigned int dirid, const char *pathname, unsigned short bitmap,
                        const struct afp_dirent *e);
int afp_setdirparms(struct afp_volume * volume, unsigned int dirid,
                    const char *pathname, unsigned short bitmap,
                    const struct afp_dirent *e);

int afp_volclose(struct afp_volume * volume);


int afp_setforkparms(struct afp_volume *volume,
                     unsigned short forkid, unsigned short bitmap,
                     uint64_t len);

int afp_byterangelock(struct afp_volume * volume,
                      unsigned char flag,
                      unsigned short forkid,
                      uint32_t offset,
                      uint32_t len, uint32_t *generated_offset);

int afp_byterangelockext(struct afp_volume * volume,
                         unsigned char flag,
                         unsigned short forkid,
                         uint64_t offset,
                         uint64_t len, uint64_t *generated_offset);

int afp_exchangefiles(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      const char *src_path, const char *dst_path);

int afp_moveandrename(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      const char *src_path, const char *dst_path,
                      const char *new_name);

int afp_rename(struct afp_volume * volume,
               unsigned int dirid,
               char *path_from, char *path_to);

int afp_listextattr(struct afp_volume * volume,
                    unsigned int dirid, unsigned short bitmap,
                    const char *pathname, struct afp_extattr_info * info);

int afp_getextattr(struct afp_volume * volume, unsigned int dirid,
                   unsigned short bitmap, unsigned int replysize,
                   const char *pathname, unsigned short namelen, const char *name,
                   struct afp_extattr_info * info);
int afp_listextattr_request(struct afp_volume *volume, unsigned int dirid,
                            unsigned short bitmap, const char *pathname,
                            unsigned int maxsize, char *frame, size_t size);
int afp_getextattr_request(struct afp_volume *volume, unsigned int dirid,
                           unsigned short bitmap, unsigned int replysize,
                           const char *pathname, unsigned short namelen,
                           const char *name, char *frame, size_t size);
int afp_listextattr_ask(struct afp_volume *volume, unsigned int dirid,
                        const char *pathname, struct afp_call *call,
                        struct afp_extattr_info *info);
int afp_getextattr_ask(struct afp_volume *volume, unsigned int dirid,
                       unsigned int replysize, const char *pathname,
                       unsigned short namelen, const char *name,
                       struct afp_call *call, struct afp_extattr_info *info);

int afp_setextattr(struct afp_volume * volume, unsigned int dirid,
                   unsigned short bitmap, uint64_t offset, const char *pathname,
                   unsigned short namelen, const char *name,
                   unsigned int attribdatalen, const char *attribdata);

int afp_removeextattr(struct afp_volume * volume, unsigned int dirid,
                      unsigned short bitmap, const char *pathname,
                      unsigned short namelen, const char *name);

/* For debugging */
char *afp_get_command_name(unsigned char code);

/* From Netatalk's adouble.h. */
#define AD_DATE_DELTA 946684800LL

/* AFP dates are signed, network-order, seconds from 2000-01-01. */
time_t afp_date_to_unix(const struct afp_server *server, uint32_t date);
uint32_t afp_date_from_unix(const struct afp_server *server, time_t date);

/* A server's time counts sixteenths of a second */
#define AFP_SIXTEENTHS 16
#define AFP_SIXTEENTH_NS ((uint64_t) AFP_NS_PER_SEC / AFP_SIXTEENTHS)
int64_t afp_server_time_passed(const struct afp_server *s, uint64_t sample);

/* The listing's records and pool (listing.c) */
int afp_listing_reserve(struct afp_listing *l, uint32_t entries,
                        size_t bytes);
int afp_listing_append(struct afp_listing *l, const struct afp_dirent *e,
                       const char *suffix, unsigned int kind, uint64_t size);
int afp_listing_take(struct afp_listing *l, struct afp_listing *page);
uint32_t *afp_listing_by_name(const struct afp_listing *l, uint32_t count);
void afp_listing_drop_repeats(struct afp_listing *l, uint32_t from,
                              const uint32_t *named, uint32_t count);
void afp_listing_commit(struct afp_listing *l);
void afp_listing_drop_unnamed(struct afp_listing *l);
void afp_listing_free(struct afp_listing *l);
mode_t afp_dirent_mode(const struct afp_dirent *e);
/* The most bytes one FUSE kernel request of a mount carries */
#define AFP_FUSE_MAX_REQUEST (1024U * 1024U)
unsigned int afp_request_cap(const struct afp_volume *volume);
unsigned int afp_request_unit(const struct afp_volume *volume,
                              unsigned int floor);
int afp_dirent_to_stat(struct afp_volume *volume, const struct afp_dirent *e,
                       struct stat *stbuf);
struct timespec afp_dirent_time(const struct afp_volume *volume,
                                const struct afp_dirent *e, uint32_t bit,
                                int64_t ns);
void afp_pseudo_file_stat(struct stat *stbuf, off_t size);

/*! @brief An entry's NUL-terminated name in the UNIX form, in the pool */
static inline const char *afp_dirent_name(const struct afp_listing *l,
                                          const struct afp_dirent *e)
{
    return l->pool + e->name_off;
}

#endif
