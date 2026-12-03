/*!
 * @file
 * @brief A fake AFP server for the unit tests: its knobs and its calls
 */

#ifndef NETATALK_CLIENT_TEST_AFP_FAKE_SERVER_H_
#define NETATALK_CLIENT_TEST_AFP_FAKE_SERVER_H_

#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>

#include "lib/afp_internal.h"
#include "lib/dsi_protocol.h"

/* The fork number of every open, or of the first with number_forks. */
#define AFP_FAKE_SERVER_FORK 42
/* The signature of every status reply. */
#define AFP_FAKE_SERVER_SIGNATURE "0123456789abcdef"
/* The session token every login is given. */
#define AFP_FAKE_SERVER_TOKEN "TOKEN123"
/* The most connections a listening server serves. */
#define AFP_FAKE_SERVER_MAX_CONNECTIONS 32
/* The most answers a batch keeps back at once. */
#define AFP_FAKE_SERVER_BATCH 17
/* The node ID of the directory FPEnumerateExt2 lists. */
#define AFP_FAKE_SERVER_LISTED_DID 77U
/* The seconds a wait for an event lasts before the event counts as lost: an
 * end for a hung test, never a pace. */
#define AFP_FAKE_SERVER_DEAD_WAIT 60
/* Busy as afpd at its cap: the second connection refused unasked, */
#define AFP_FAKE_SERVER_BUSY_AT_ACCEPT 1
/* or the first DSIOpenSession refused in its answer, */
#define AFP_FAKE_SERVER_BUSY_AT_OPEN 2
/* or every connection's first request, the status's among them. */
#define AFP_FAKE_SERVER_BUSY_ALWAYS 3

/* The server end of a session: a socketpair or a loopback listener. */
struct afp_fake_server {
    struct afp_server *server;
    struct afp_volume volume;
    int peer;
    pthread_t thread;
    uint8_t refuse;         /*!< command refused, or 0 */
    /*! its requests answered before the only one refused; 0 refuses all */
    uint8_t refuse_skip;
    unsigned int refuse_seen; /*!< its requests so far */
    uint8_t refuse_privs;   /*!< whether a privileges change is refused */
    uint8_t refuse_unlock;  /*!< whether a byte-range unlock is refused */
    int32_t refusal;        /*!< their answer, kFPAccessDenied when 0 */
    uint8_t inspect;        /*!< command whose request copies listed, or 0 */
    uint8_t hold;           /*!< command held until released, or 0 */
    uint8_t hold_skip;      /*!< its requests answered before the one held */
    /*! With a count above 0, the held answer goes once the client has found
     * its replay cache full that many times, and the test releases none */
    unsigned int hold_full;
    /*! whether the held request waits aside as those after it are answered */
    uint8_t hold_aside;
    /*! ms of pause before each answer to that command, from the held one on */
    unsigned int hold_pace_ms;
    int held;               /*!< whether that request has arrived */
    int released;           /*!< whether the test let its answer go */
    /*! the bytes a stall filled the socket with; under hold_mutex */
    size_t stall_sent;
    /*! the session a stall left a default wait of 1 s; like the three below,
     * the test's thread's alone */
    struct afp_server *stalled;
    int stalled_wait;       /*!< the wait the release gives it back */
    unsigned int stall_ms;  /*!< the stall's milliseconds */
    int stall_urged;        /*!< whether its byte of urgent data was sent */
    pthread_mutex_t hold_mutex;
    pthread_cond_t hold_cond;
    uint8_t read_only;      /*!< whether to answer as a read-only filesystem */
    uint8_t name_taken;     /*!< whether a soft create finds the name taken */
    uint8_t name_kept;      /*!< whether the last FPDelete was refused */
    uint8_t opens_missing;  /*!< first FPOpenForks that find no file */
    uint8_t file_params;    /*!< whether FPGetFileDirParms answers an object */
    uint8_t params_dir;     /*!< whether it is a directory, not a file */
    /*! the answers that are directories too, bit 0 for the first */
    uint16_t params_dirs;
    /*! the answers whose file has empty forks, bit 0 for the first */
    uint16_t params_empty;
    unsigned int params_answers; /*!< FPGetFileDirParms answered so far */
    uint32_t params_cnid;   /*!< its node ID, or 0 for none in the answer */
    /*! whether node IDs differ by name, the same in either case */
    uint8_t cnid_by_name;
    /*! whether a node ID below the root is its directory's plus one */
    uint8_t params_chain;
    /*! the answer, from 1, whose node ID is 100 higher, or 0 */
    unsigned int params_moved;
    /*! the answer, from 1, that carries no node ID, or 0 */
    unsigned int params_no_id;
    /*! the answer, from 1, that ends behind its node ID, or 0 */
    unsigned int params_cut;
    uint32_t params_mode;   /*!< its mode, or 0 for 0644 and 0755 */
    uint32_t params_access; /*!< the user's rights, or 0 for ownership alone */
    uint32_t params_date;   /*!< its modification date, in network order */
    /*! the answer, from 1, from which the date is a second later, or 0 */
    unsigned int params_later;
    uint32_t listing_entries; /*!< the files FPEnumerateExt2 lists, or 0 */
    /*! the most of them with a short name one of its replies holds */
    uint16_t listing_page;
    /*! the first of them with a name of 100 bytes, or 0 for none */
    uint32_t listing_long;
    /*! the place among the files of a name no reply lists, or 0 for none */
    uint32_t listing_unlisted;
    /*! the first names that a read of the directory after its first lacks */
    uint32_t listing_gone;
    /*! the place of a file that carries the first file's node ID, or 0 */
    uint32_t listing_twin;
    /*! the place of a file that carries the first file's name, or 0 */
    uint32_t listing_same;
    /*! the place of a file whose entry takes 1,200 bytes, or 0 */
    uint32_t listing_fat;
    /*! the entries a reply holds past those its request asks for */
    uint16_t listing_over;
    /*! the entries FPGetFileDirParms counts for the listed directory, or 0
     * for a server that names no such directory */
    uint16_t listing_counted;
    /*! 1 to answer the directory's first page only once its count is asked
     * for too, 2 while that page's answer waits */
    uint8_t listing_beside;
    struct dsi_header listing_kept_header; /*!< that page's answer */
    unsigned char *listing_kept_body;
    uint32_t listing_kept_len;
    uint32_t listing_next;  /*!< the index a request goes on from, or 0 */
    uint32_t listing_at;    /*!< the name such a request starts at */
    /*! whether each listed file carries data_length and params_date */
    uint8_t listing_lengths;
    uint32_t listing_first; /*!< the first name the directory's read found */
    unsigned int listing_reads; /*!< the times the directory was read */
    /*! command whose answers are batched, or 0; never with a listener */
    uint8_t batch;
    uint8_t batch_after;    /*!< its requests answered at once first */
    uint8_t batch_count;    /*!< then this many, answered together */
    unsigned int batch_seen; /*!< its requests so far */
    unsigned int batched;   /*!< the answers that wait */
    struct dsi_header batch_headers[AFP_FAKE_SERVER_BATCH];
    unsigned char *batch_bodies[AFP_FAKE_SERVER_BATCH];
    uint32_t batch_lens[AFP_FAKE_SERVER_BATCH];
    uint32_t data_length;   /*!< that file's data fork length */
    uint32_t resource_length; /*!< and its resource fork length */
    /*! the bitmap of the last FPSetFileDirParms or FPSetDirParms */
    uint16_t set_bitmap;
    uint16_t set_bitmaps;   /*!< every bit those sets carried */
    uint32_t set_uid;       /*!< the owner the last set of ids carried */
    uint32_t set_gid;       /*!< and the group */
    uint32_t set_mode;      /*!< and the permissions */
    /*! whether a read shows the ids and permissions the sets carried */
    uint8_t echo_ids;
    /*! whether a comment keeps every byte, not AFP's 199 and afpd's 128 read */
    uint8_t whole_comment;
    char comment[255];      /*!< the Finder comment */
    uint8_t comment_len;    /*!< its length, 0 for none */
    const char *read_data;  /*!< a link's target, which FPReadExt reads whole */
    const unsigned char *file_data; /*!< a file's data, read in any piece */
    size_t file_data_len;   /*!< and its length */
    unsigned char *written; /*!< keeps the bytes FPWriteExt carries, or NULL */
    size_t written_room;    /*!< its size */
    /*! the bytes at its end an FPWriteExt leaves unwritten, with no error */
    uint32_t write_short;
    uint32_t max_request;   /*!< the longest request it reads, 0 for 64 KiB */
    /*! command whose next answer a shutdown notice goes ahead of, or 0 */
    uint8_t notice_on;
    uint8_t number_forks;   /*!< whether each open gets its own fork number */
    unsigned int forks_granted; /*!< the opens granted so far */
    /*! which of the first 256 of those numbers the client has closed */
    uint8_t forks_closed[256];
    uint8_t read_file;      /*!< whether FPReadExt reads data_length zeros */
    const char *xattr_value; /*!< FPGetExtAttr's value, or NULL */
    int inspected;          /*!< whether listed holds a copy */
    struct afp_file_info listed;
    uint8_t commands[64];   /*!< the first 64 commands received, in order */
    uint32_t lengths[64];   /*!< the length of each of those requests */
    unsigned char requests[64][64]; /*!< the first 64 bytes of each */
    unsigned int ncommands;
    unsigned int forks_open;  /*!< forks granted and not closed */
    uint16_t status_flags;  /*!< the flags of the status reply */
    const char *machine_type; /*!< the type reported, or Netatalk4.2.3 */
    const char *server_name;  /*!< the Mac Roman name, or "fake" */
    uint8_t bad_status;     /*!< whether the status points past its end */
    uint8_t afpd_offsets;   /*!< afpd's four offsets, whatever the type */
    int hold_status_ms;     /*!< ms the status waits for a 2nd connection */
    unsigned int status_sent_after; /*!< connections when the status went */
    uint8_t busy;           /*!< how a session is refused as busy, or 0 */
    unsigned int refused;   /*!< connections refused as busy */
    int listener;           /*!< the listening socket, or -1 */
    struct sockaddr_in listen_addr;
    pthread_t accept_thread;
    pthread_mutex_t lock;   /*!< guards the commands and the connections */
    int stopping;           /*!< whether the listener stops accepting */
    int connections[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    /*! whether each connection asked for the status and opened no session */
    uint8_t status_only[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    pthread_t connection_threads[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    unsigned int accepted;  /*!< the connections accepted */
    uint8_t replay_cache;   /*!< whether sessions announce afpd's replay cache */
    unsigned int repeated_ids; /*!< requests whose ID came again on one
                                    connection, or in the session with a
                                    replay cache */
    /*! a bit for each request ID the session has carried, replay cache on */
    unsigned char session_ids[65536 / 8];
};

int afp_fake_server_start(struct afp_fake_server *fake);
void afp_fake_server_stop(struct afp_fake_server *fake);
int afp_fake_server_wait_held(struct afp_fake_server *fake);
void afp_fake_server_release(struct afp_fake_server *fake);
void afp_fake_server_hold_again(struct afp_fake_server *fake,
                                uint8_t command);
int afp_fake_server_stall(struct afp_fake_server *fake,
                          struct afp_server *server);
unsigned int afp_fake_server_open_access(const struct afp_fake_server *fake);
int afp_fake_server_listen(struct afp_fake_server *fake);
void afp_fake_server_drop(struct afp_fake_server *fake);
void afp_fake_server_stop_listening(struct afp_fake_server *fake);
unsigned int afp_fake_server_count(struct afp_fake_server *fake,
                                   uint8_t command);
int afp_fake_server_count_becomes(struct afp_fake_server *fake,
                                  uint8_t command, unsigned int want);
int afp_fake_server_request_of(struct afp_fake_server *fake, uint8_t command,
                               unsigned int nth);
uint64_t afp_fake_server_value_of(const struct afp_fake_server *fake, int i,
                                  int at);
uint64_t afp_fake_server_queued(const struct afp_fake_server *fake);
int afp_fake_server_queued_becomes(const struct afp_fake_server *fake,
                                   uint64_t want);
int afp_fake_server_refused_for_room(const struct afp_fake_server *fake);
unsigned int afp_fake_server_received(const struct afp_fake_server *fake,
                                      uint8_t command);
void afp_fake_server_listed_name(char name[101], uint32_t file, uint16_t len);
void afp_fake_server_list_dir(struct afp_fake_server *fake, char *path,
                              size_t size);
void afp_fake_server_dirty_stack(void);

#endif
