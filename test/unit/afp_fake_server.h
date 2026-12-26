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

/* The fork number of every open the server grants. */
#define AFP_FAKE_SERVER_FORK 42
/* The seconds a wait for a case's event lasts, which only a hung case meets */
#define AFP_FAKE_SERVER_DEAD_WAIT 60
/* The signature of every status reply. */
#define AFP_FAKE_SERVER_SIGNATURE "0123456789abcdef"
/* The session token every login is given. */
#define AFP_FAKE_SERVER_TOKEN "TOKEN123"
/* The most connections a listening server serves. */
#define AFP_FAKE_SERVER_MAX_CONNECTIONS 32
/* The node ID of the directory FPEnumerateExt2 lists. */
#define AFP_FAKE_SERVER_LISTED_DID 77U
/* The entries of refusals[], each refusing one answer */
#define AFP_FAKE_SERVER_REFUSALS 4
/* Busy as afpd at its cap: the session's connection refused unasked, */
#define AFP_FAKE_SERVER_BUSY_AT_ACCEPT 1
/* or the first DSIOpenSession refused in its answer, */
#define AFP_FAKE_SERVER_BUSY_AT_OPEN 2
/* or every connection's first request, the status's among them. */
#define AFP_FAKE_SERVER_BUSY_ALWAYS 3
/* The objects a table holds */
#define AFP_FAKE_SERVER_OBJECTS 8

/*! @brief An object of the fake server's table */
struct afp_fake_object {
    uint32_t did;           /*!< its folder, or 0 for a free entry */
    char name[32];          /*!< its name as requests carry it */
    uint32_t cnid;
    /*! FPGetFileDirParms' attributes; rename-inhibit refuses its move */
    uint16_t attributes;
    uint8_t isdir;
    /*! its contents' tag, which FPCopyFile copies and FPExchangeFiles swaps */
    uint32_t data;
};

/* The server end of a session: a socketpair or a loopback listener. */
struct afp_fake_server {
    struct afp_server *server;
    struct afp_volume volume;
    int peer;
    pthread_t thread;
    uint8_t refuse;         /*!< command refused, or 0; locked once running */
    /*! its requests answered before the only one refused; 0 refuses all */
    uint8_t refuse_skip;
    unsigned int refuse_seen; /*!< its requests so far */
    uint8_t refuse_privs;   /*!< whether a privileges change is refused */
    uint8_t refuse_unlock;  /*!< whether a byte-range unlock is refused */
    /*! whether a refused FPSetForkParms cuts the data fork first */
    uint8_t refuse_cuts;
    int32_t refusal;        /*!< their answer, kFPAccessDenied when 0 */
    /*! command's request nth, from 0, refused with code; command 0 for none */
    struct {
        uint8_t command;
        uint8_t nth;
        int32_t code;
        unsigned int seen;  /*!< its requests so far */
    } refusals[AFP_FAKE_SERVER_REFUSALS];
    uint8_t inspect;        /*!< command whose request copies listed, or 0 */
    uint8_t hold;           /*!< command held until released, or 0 */
    uint8_t hold_skip;      /*!< its requests answered before the one held */
    /*! whether the held request waits aside as those after it are answered */
    uint8_t hold_aside;
    int aside_pipe[2];      /*!< the release's byte for a request aside */
    uint8_t hold_close;     /*!< whether a session's end is held too */
    /*! command whose next answer an attention goes ahead of, or 0; locked */
    uint8_t notice_on;
    uint16_t notice_flags;  /*!< its flags, AFPATTN_SHUTDOWN when 0 */
    uint32_t hold_unread;   /*!< a request longer is held unread, once, or 0 */
    uint32_t max_request;   /*!< the longest request it reads, 64 KiB at 0 */
    int held;               /*!< whether the held request or end has arrived */
    int released;           /*!< whether the test let it go */
    pthread_mutex_t hold_mutex;
    pthread_cond_t hold_cond;
    uint8_t read_only;      /*!< whether to answer as a read-only filesystem */
    uint16_t volume_id;     /*!< the ID FPOpenVol answers, or 1 when 0 */
    /*! whether each FPOpenVol gives a new volume ID, the old ones refused */
    uint8_t volume_ids_by_session;
    /*! whether FPOpenVol answers a volume without fixed directory IDs */
    uint8_t volume_variable;
    uint8_t second_volume;  /*!< whether FPGetSrvrParms lists vol2 after vol */
    uint32_t server_time;   /*!< FPGetSrvrParms' date, in network order, or 0 */
    uint8_t name_taken;     /*!< whether a soft create finds the name taken */
    /*! whether FPGetFileDirParms, FPResolveID, FPGetForkParms find an object */
    uint8_t file_params;
    uint8_t params_dir;     /*!< whether it is a directory, not a file */
    /*! the answers that are directories too, bit 0 for the first */
    uint16_t params_dirs;
    /*! the answers whose file has empty forks, bit 0 for the first */
    uint16_t params_empty;
    unsigned int params_answers; /*!< FPGetFileDirParms answered so far */
    uint32_t params_cnid;   /*!< its node ID, or 0 for none in the answer */
    /*! the parent ID an answer carries where asked, or 0 for none */
    uint32_t params_parent;
    const char *params_name; /*!< and its UTF-8 name, "file" when NULL */
    /*! the last FPOpenFork's node ID, which FPGetForkParms answers */
    uint32_t opened_cnid;
    /*! whether node IDs differ by name, the same in either case */
    uint8_t cnid_by_name;
    /*! whether a node ID below the root is its directory's plus one */
    uint8_t params_chain;
    /*! the answer, from 1, whose node ID is 100 higher, or 0 */
    unsigned int params_moved;
    /*! the answer, from 1, that carries no node ID, or 0 */
    unsigned int params_no_id;
    uint32_t params_mode;   /*!< its mode, or 0 for 0644 and 0755 */
    uint32_t params_access; /*!< the user's rights, or 0 for ownership alone */
    uint32_t params_date;   /*!< its modification date, in network order */
    /*! the FPOpenFork granted, from 1, whose node ID is 100 higher, or 0 */
    unsigned int open_moved;
    unsigned int open_answers; /*!< FPOpenFork granted so far */
    uint8_t open_no_date;   /*!< whether FPOpenFork leaves the date out */
    uint8_t open_no_length; /*!< and whether it leaves the length out */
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
    /*! the listed directory's offspring count, 0 for kFPObjectNotFound */
    uint16_t listing_counted;
    uint32_t listing_next;  /*!< the index a request goes on from, or 0 */
    uint32_t listing_at;    /*!< the name such a request starts at */
    /*! whether each listed file carries data_length and params_date */
    uint8_t listing_lengths;
    uint32_t listing_first; /*!< the first name the directory's read found */
    unsigned int listing_reads; /*!< the times the directory was read */
    uint32_t data_length;   /*!< that file's data fork length */
    uint32_t resource_length; /*!< and its resource fork length */
    /*! FPOpenFork's and FPGetFileDirParms' 64-bit data fork length, or 0 */
    uint64_t answered_length;
    unsigned char *written; /*!< keeps the bytes FPWriteExt carries, or NULL */
    size_t written_room;
    /*! the bytes at its end an FPWriteExt leaves unwritten, with no error */
    uint32_t write_short;
    /*! the bitmap of the last FPSetFileDirParms or FPSetDirParms */
    uint16_t set_bitmap;
    uint16_t set_bitmaps;   /*!< every bit those sets carried */
    uint32_t set_uid;       /*!< the owner the last set of ids carried */
    uint32_t set_gid;       /*!< and the group */
    uint8_t echo_ids;       /*!< whether a read answers those ids once set */
    /*! whether a comment keeps every byte, not AFP's 199 and afpd's 128 read */
    uint8_t whole_comment;
    char comment[255];      /*!< the Finder comment */
    uint8_t comment_len;    /*!< its length, 0 for none */
    const char *read_data;  /*!< a link's target, which FPReadExt reads whole */
    uint8_t read_file;      /*!< whether FPReadExt reads data_length zeros */
    /*! whether that file holds afp_fake_server_byte()'s bytes, not zeros */
    uint8_t read_pattern;
    /*! whether it holds the bytes written, which written keeps */
    uint8_t read_written;
    /*! the bytes one FPReadExt's reply leaves off at kFPNoErr, or 0 */
    uint32_t read_short;
    uint8_t read_short_skip; /*!< the FPReadExt requests answered whole first */
    /*! whether the FPReadExt request read_empty_skip answers no bytes at
     * kFPNoErr, short of the file's end */
    uint8_t read_empty;
    uint8_t read_empty_skip; /*!< the FPReadExt requests answered whole first */
    /*! the payload bytes one FPReadExt's reply sends before its connection
     * ends, or 0 */
    uint32_t read_cut;
    uint8_t read_cut_skip;  /*!< the FPReadExt requests answered whole first */
    unsigned int reads_seen;
    /*! FPGetExtAttr's value, or NULL; with one, FPListExtAttrs lists "k" */
    const char *xattr_value;
    uint64_t volume_free;   /*!< the bytes free FPGetVolParms answers */
    uint64_t volume_total;  /*!< and the volume's bytes */
    uint32_t volume_block;  /*!< and its block size, 4096 when 0 */
    int inspected;          /*!< whether listed holds a copy */
    struct afp_file_info listed;
    uint8_t commands[64];   /*!< the first 64 commands received, in order */
    uint32_t lengths[64];   /*!< the length of each of those requests */
    unsigned char requests[64][64]; /*!< the first 64 bytes of each */
    unsigned int ncommands;
    unsigned int tickles;     /*!< the DSITickle requests received */
    /*! atomic: a reconnect's connection answers beside the old one */
    unsigned int forks_open;
    /*! whether a fork takes the lowest free number from AFP_FAKE_SERVER_FORK */
    uint8_t forks_numbered;
    /*! each fork number's node ID, which FPGetForkParms answers; 0 is free */
    uint32_t fork_cnids[8];
    /*! whether an open asking deny-write is refused while a fork is open */
    uint8_t deny_conflicts;
    uint16_t status_flags;  /*!< the flags of the status reply */
    const char *machine_type; /*!< the type reported, or Netatalk4.2.3 */
    const char *server_name;  /*!< the Mac Roman name, or "fake" */
    const char *const *versions; /*!< AFP versions reported, or AFP3.4 */
    const char *const *uams;  /*!< UAMs reported, or guest and cleartext */
    uint8_t bad_status;     /*!< whether the status points past its end */
    uint8_t afpd_offsets;   /*!< afpd's four offsets, whatever the type */
    int hold_status_ms;     /*!< ms the status waits for a 2nd connection */
    unsigned int status_sent_after; /*!< connections when the status went */
    uint8_t busy;           /*!< how a session is refused as busy, or 0 */
    /*! the quantum DSIOpenSession answers, or 0 for its default */
    uint32_t session_quantum;
    unsigned int refused;   /*!< connections refused as busy */
    int listener;           /*!< the listening socket, or -1 */
    struct sockaddr_in listen_addr;
    pthread_t accept_thread;
    pthread_mutex_t lock;   /*!< guards the commands, connections and table */
    int stopping;           /*!< whether the listener stops accepting */
    int connections[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    /*! whether each connection asked for the status and opened no session */
    uint8_t status_only[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    pthread_t connection_threads[AFP_FAKE_SERVER_MAX_CONNECTIONS];
    unsigned int accepted;  /*!< the connections accepted */
    uint8_t replay_cache;   /*!< whether sessions announce a replay cache */
    /*! the size they announce, afpd's 128 when 0 */
    uint16_t replay_cache_size;
    unsigned int repeated_ids; /*!< requests whose ID came again on one
                                    connection, or in the session with a
                                    replay cache */
    /*! a bit for each request ID the session has carried, replay cache on */
    unsigned char session_ids[65536 / 8];
    /*! whether requests find and change objects, locked once running */
    uint8_t table;
    /*! Netatalk 3.1's refusal of a file's own number, or 0 for main's answer */
    int32_t file_number_refusal;
    /*! whether names match in either case, a rename to another case allowed */
    uint8_t table_folds_case;
    struct afp_fake_object objects[AFP_FAKE_SERVER_OBJECTS];
    uint32_t next_cnid;     /*!< a create's node ID, 900 on when 0 */
    /*! the tag of a file the next FPCopyFile finds at its new name, or 0 */
    uint32_t copy_taken;
    /*! command whose request drop_nth, from 0, is done, its connection ended */
    uint8_t drop;
    uint8_t drop_nth;
    unsigned int drop_seen; /*!< its requests so far */
};

struct afp_fake_object *afp_fake_server_object(struct afp_fake_server *fake,
                                               uint32_t did,
                                               const char *name);

int afp_fake_server_start(struct afp_fake_server *fake);
void afp_fake_server_stop(struct afp_fake_server *fake);
int afp_fake_server_wait_held(struct afp_fake_server *fake);
void afp_fake_server_release(struct afp_fake_server *fake);
void afp_fake_server_release_aside(struct afp_fake_server *fake);
unsigned int afp_fake_server_open_access(const struct afp_fake_server *fake);
unsigned int afp_fake_server_open_bitmap(const struct afp_fake_server *fake);
int afp_fake_server_connect_within(int fd, const struct sockaddr_in *addr);
int afp_fake_server_listen(struct afp_fake_server *fake);
struct afp_server *afp_fake_server_connect(const struct afp_fake_server *fake);
struct afp_server *afp_fake_server_mount(struct afp_fake_server *fake,
                                         unsigned int readahead,
                                         unsigned int writebehind,
                                         unsigned int prefetch,
                                         const char *path,
                                         struct afp_volume **volume,
                                         struct afp_file_info **fp);
void afp_fake_server_drop(struct afp_fake_server *fake);
void afp_fake_server_refuse(struct afp_fake_server *fake, uint8_t command);
void afp_fake_server_busy(struct afp_fake_server *fake, uint8_t busy);
void afp_fake_server_notice(struct afp_fake_server *fake, uint8_t command,
                            uint16_t flags);
void afp_fake_server_stop_listening(struct afp_fake_server *fake);
unsigned int afp_fake_server_count(struct afp_fake_server *fake,
                                   uint8_t command);
unsigned int afp_fake_server_received(const struct afp_fake_server *fake,
                                      uint8_t command);
void afp_fake_server_listed_name(char name[101], uint32_t file, uint16_t len);
unsigned char afp_fake_server_byte(uint64_t offset);
void afp_fake_server_dirty_stack(void);

#endif
