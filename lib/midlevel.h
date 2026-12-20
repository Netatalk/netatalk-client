/*!
 * @file
 * @brief POSIX file operations on a volume, for the FUSE and afpsld front ends
 *
 * The mid level's interface (ml_*).
 * Lanes: data, metadata, directory.
 * Northbound: the front ends.
 */

#ifndef __MIDLEVEL_H_
#define __MIDLEVEL_H_

#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <stdint.h>
#include <utime.h>

#include "afp_internal.h"

int ml_start_deferred_sender(struct afp_volume *volume, unsigned int readahead,
                             unsigned int writebehind, unsigned int prefetch);
int ml_resolve(struct afp_volume *volume, const char *path,
               struct ml_target *t);
int ml_name_target(const struct afp_volume *volume, uint32_t did,
                   const char *name, struct ml_target *t);
int ml_resolve_cached(struct afp_volume *volume, const char *path,
                      struct ml_target *t);
/* How ml_entry() reads a record */
#define ML_ENTRY_CACHED 0
#define ML_ENTRY_FRESH 1
#define ML_ENTRY_FORK 2

int ml_entry(struct afp_volume *volume, const char *path, int how,
             struct ml_target *t, struct afp_dirent *e);
int ml_entry_at(struct afp_volume *volume, const struct ml_target *t, int how,
                struct afp_dirent *e);
int ml_lookup_at(struct afp_volume *volume, const struct ml_target *t,
                 struct afp_dirent *e);
int ml_entry_from_cache(struct afp_volume *volume, const char *path, int how,
                        struct ml_target *t, struct afp_dirent *e);
unsigned int ml_node_id(struct afp_volume *volume, const struct ml_target *t);
int ml_dirent_to_stat(struct afp_volume *volume, const struct ml_target *t,
                      struct afp_dirent *e, struct stat *stbuf);
int ml_listed_to_stat(struct afp_volume *volume, const struct afp_listing *l,
                      const struct ml_target *t, struct afp_dirent *e,
                      struct stat *stbuf);
int ml_list_directory(struct afp_volume *volume, const char *path,
                      struct afp_listing *l);
int ml_list_directory_at(struct afp_volume *volume, const struct ml_target *t,
                         struct afp_listing *l);

int ml_open(struct afp_volume * volume, const char *path, int flags,
            struct afp_file_info **newfp);
int ml_open_at(struct afp_volume *volume, const struct ml_target *t,
               int flags, struct afp_file_info **newfp);
int ml_create_open_at(struct afp_volume *volume, const struct ml_target *t,
                      int flags, mode_t mode, struct afp_file_info **newfp);
int ml_free_steps(struct afp_file_info *fp, int drains, int *gated);

int ml_creat(struct afp_volume * volume, const char *path, mode_t mode,
             unsigned char *created);
int ml_creat_at(struct afp_volume *volume, const struct ml_target *t,
                unsigned char *created);

void ml_set_created_mode(struct afp_volume * volume, const char *path,
                         mode_t mode, int read_back);
void ml_set_created_mode_at(struct afp_volume *volume,
                            const struct ml_target *t, mode_t mode,
                            int read_back);

int ml_readdir(struct afp_volume * volume,
               const char *path,
               struct afp_listing *l);

int ml_read(struct afp_volume * volume,
            char *buf, size_t size, off_t offset,
            struct afp_file_info *fp, int *eof);

/* A read's answer: its bytes where they lie, its end, and 0 or -errno */
typedef int (*ml_read_answer_fn)(void *arg, const struct iovec *pieces,
                                 unsigned int count, int eof, int error);

int ml_read_answer(struct afp_volume *volume, char *buf, size_t size,
                   off_t offset, struct afp_file_info *fp,
                   ml_read_answer_fn answer, void *arg);
size_t ml_pieces_copy(char *buf, const struct iovec *pieces,
                      unsigned int count);

int ml_chmod(struct afp_volume * vol, const char *path, mode_t mode);

/* A tail's work: none, its hidden file's FPDelete's answer, the
 * connection's-end routine, or a server copy's FPCloseFork and FPDelete */
#define ML_TAIL_NONE 0
#define ML_TAIL_DELETE 1
#define ML_TAIL_ENDED 2
#define ML_TAIL_COPY 3

/* The changes the connection's-end routine reads back: a rename that hides
 * its destination, an unlink's hide, and a swap's three moves */
#define ML_CHANGE_RENAME 0
#define ML_CHANGE_UNLINK 1
#define ML_CHANGE_SWAP 2

/*!
 * @brief A change's work after the kernel's answer, in its caller's storage
 *
 * The caller runs ml_tail_run() once, after the answer.
 */
struct ml_tail {
    struct afp_volume *volume;
    unsigned char kind;     /*!< an ML_TAIL_* kind */
    unsigned char change;   /*!< an ML_CHANGE_* kind */
    /*! 1 where the tail lets go the change's write hold of open_lock */
    unsigned char holds;
    unsigned char sent;     /*!< 1 where call left */
    struct afp_call call;   /*!< ML_TAIL_DELETE's FPDelete */
    /*! from's and to's node IDs, read before the requests */
    unsigned int ids[2];
    int hide_rc;            /*!< the hide's answer, or its request's failure */
    struct ml_target from;  /*!< the rename's source, or a swap's first name */
    /*! its destination, the unlinked file, or a swap's second name */
    struct ml_target to;
    struct ml_target hidden;
    /*! a server copy's destination handle, its old fork's number and session */
    struct afp_file_info *fp;
    unsigned short forkid;
    unsigned int session;
};

void ml_tail_run(struct ml_tail *tail);

int ml_unlink(struct afp_volume * vol, const char *path);
int ml_unlink_at(struct afp_volume *vol, const struct ml_target *t,
                 struct ml_tail *tail);

int ml_mkdir(struct afp_volume * vol, const char *path, mode_t mode);
int ml_mkdir_at(struct afp_volume *vol, const struct ml_target *t,
                mode_t mode);

int ml_close(struct afp_volume * volume, struct afp_file_info * fp);
int ml_flush(struct afp_file_info *fp);

int ml_fsync(struct afp_volume * volume, struct afp_file_info * fp);

int ml_close_flush(struct afp_volume *volume, struct afp_file_info *fp,
                   unsigned char flags);

int ml_getattr_fresh(struct afp_volume *volume, const char *path,
                     struct stat *stbuf);

int ml_write(struct afp_volume * volume,
             const char *data, size_t size, off_t offset, int append,
             struct afp_file_info * fp);

ssize_t ml_copy_range_within(struct afp_volume *volume,
                             struct afp_file_info *fp_in, off_t off_in,
                             struct afp_file_info *fp_out, off_t off_out,
                             size_t len, size_t client_max);
ssize_t ml_copy_range_at(struct afp_volume *volume,
                         struct afp_file_info *fp_in, off_t off_in,
                         struct afp_file_info *fp_out, off_t off_out,
                         size_t len, size_t client_max, struct ml_tail *tail);

int ml_readlink_at(struct afp_volume *vol, const struct ml_target *t,
                   uint32_t node, char *buf, size_t size);

int ml_rmdir(struct afp_volume * vol, const char *path);
int ml_rmdir_at(struct afp_volume *vol, const struct ml_target *t);

int ml_truncate(struct afp_volume * vol, const char *path, off_t offset);
int ml_truncate_at(struct afp_volume *vol, const struct ml_target *t,
                   uint32_t node, off_t offset);

int ml_ftruncate(struct afp_volume * vol, struct afp_file_info * fp,
                 off_t offset);

int ml_utime(struct afp_volume * vol, const char *path,
             struct utimbuf * timebuf);

/* The members ml_setattr() sets */
#define ML_SET_MODE  0x1U
#define ML_SET_UID   0x2U
#define ML_SET_GID   0x4U
#define ML_SET_MTIME 0x8U

int ml_setattr(struct afp_volume * vol, const char *path, unsigned int which,
               mode_t mode, uid_t uid, gid_t gid, time_t mtime);
int ml_setattr_at(struct afp_volume *vol, const struct ml_target *t,
                  unsigned int which, mode_t mode, uid_t uid, gid_t gid,
                  time_t mtime);

int ml_carries_time(const struct afp_dirent *e);

/* The type and creator of a symlink's Finder information */
#define ML_SYMLINK_FINDERINFO "slnkrhap"

int ml_symlink_at(struct afp_volume *vol, const char *path1,
                  const struct ml_target *t);

int ml_rename(struct afp_volume * vol,
              const char *path_from, const char *path_to);

/* ml_rename_flags_at()'s flags: refuse a taken name; replace an empty folder */
#define ML_RENAME_EXCL 0x1U
#define ML_RENAME_REPLACE 0x2U

int ml_rename_flags_at(struct afp_volume *vol, const struct ml_target *source,
                       const struct ml_target *dest, unsigned int flags,
                       struct ml_tail *tail);

int ml_swap_at(struct afp_volume *vol, const struct ml_target *a,
               const struct ml_target *b, struct ml_tail *tail);

int ml_statfs(struct afp_volume * vol, const char *path, struct statvfs *stat);

struct afp_extattr_info;

/* ml_*_ask()'s answers beside a negative errno: the finish is armed; sent
 * with none, the caller waits; or answered on the worker, in the ask */
#define ML_ASK_ARMED 1
#define ML_ASK_SENT 2
#define ML_ASK_ANSWERED 3

/*!
 * @brief A request one reply answers, in its caller's record
 *
 * The finish owns the record once armed.
 */
struct ml_ask {
    struct afp_call call;
    struct afp_volume *volume;
    struct ml_target t;         /*!< the request's address */
    uint32_t node;              /*!< the object's node ID, or 0 for a name's */
    unsigned int kind;          /*!< a pseudo-file's AFP_META_* kind, or 0 */
    uint64_t sent;              /*!< dir_cache_changes() before the send */
    unsigned char fork;         /*!< 1 for an open fork's FPGetForkParms */
    struct afp_dirent e;        /*!< FPGetFileDirParms' or FPGetForkParms' */
    struct afp_volparms vp;     /*!< FPGetVolParms' */
    /*! an extended attribute's reply, in the caller's storage, or NULL */
    struct afp_extattr_info *info;
    char xname[256];            /*!< its AFP name, AFP_XATTR_NAME_MAX bytes */
    unsigned short xnamelen;
    unsigned char answered;     /*!< 1 where the worker answered */
    /*! the worker's answer: 0, a length, or a negative errno */
    int result;
    struct stat st;             /*!< a getattr's attributes the worker read */
};

int ml_statfs_ask(struct afp_volume *vol, struct ml_ask *a,
                  void (*finish)(void *owner), void *owner);
int ml_statfs_answer(struct ml_ask *a, struct statvfs *stat);
int ml_entry_cached(struct afp_volume *volume, const struct ml_target *t,
                    struct afp_dirent *e);
int ml_entry_ask(struct afp_volume *volume, const struct ml_target *t,
                 struct ml_ask *a, void (*finish)(void *owner), void *owner);
int ml_entry_answer(struct ml_ask *a, struct afp_dirent *e);
int ml_getattr_cached(struct afp_volume *volume, uint32_t node,
                      unsigned int kind, struct stat *stbuf);
int ml_getattr_ask(struct afp_volume *volume, uint32_t node,
                   unsigned int kind, struct afp_file_info *fh,
                   struct ml_ask *a, void (*finish)(void *owner), void *owner);
int ml_getattr_answer(struct ml_ask *a, struct stat *stbuf);
int ml_getxattr_cached(struct afp_volume *volume, uint32_t node,
                       const char *name, int *answer);
int ml_getxattr_ask(struct afp_volume *volume, uint32_t node,
                    const char *name, struct ml_ask *a,
                    void (*finish)(void *owner), void *owner);
int ml_getxattr_answer(struct ml_ask *a);
int ml_listxattr_ask(struct afp_volume *volume, uint32_t node, char *list,
                     size_t size, struct ml_ask *a,
                     void (*finish)(void *owner), void *owner);
int ml_listxattr_answer(struct ml_ask *a, char *list, size_t size);

/* Extended Attributes (AFP 3.2+) */

int ml_getxattr(struct afp_volume * volume, const char *path,
                const char *name, void *value, size_t size);

int ml_setxattr(struct afp_volume * volume, const char *path,
                const char *name, const void *value, size_t size, int flags);

int ml_listxattr(struct afp_volume * volume, const char *path,
                 char *list, size_t size);

int ml_removexattr(struct afp_volume * volume, const char *path,
                   const char *name);

/* By node ID: the address from a handle, an open fork, the cache or a lookup
 * of the ID, a reply's node ID checked; -ESTALE for an object gone */
int ml_getattr_node(struct afp_volume *volume, uint32_t node,
                    unsigned int kind, struct afp_file_info *fh,
                    struct stat *stbuf);
int ml_open_node(struct afp_volume *volume, uint32_t node, unsigned int kind,
                 int flags, struct afp_file_info **newfp);
int ml_setattr_node(struct afp_volume *volume, uint32_t node,
                    unsigned int which, mode_t mode, uid_t uid, gid_t gid,
                    time_t mtime);
int ml_truncate_node(struct afp_volume *volume, uint32_t node,
                     unsigned int kind, off_t offset);
int ml_readlink_node(struct afp_volume *volume, uint32_t node, char *buf,
                     size_t size);
int ml_getxattr_node(struct afp_volume *volume, uint32_t node,
                     const char *name, void *value, size_t size);
int ml_setxattr_node(struct afp_volume *volume, uint32_t node,
                     const char *name, const void *value, size_t size,
                     int flags);
int ml_getresourcefork_node(struct afp_volume *volume, uint32_t node,
                            void *value, size_t size, off_t position);
int ml_setresourcefork_flags_node(struct afp_volume *volume, uint32_t node,
                                  const void *value, size_t size,
                                  off_t position, int flags);
int ml_listxattr_node(struct afp_volume *volume, uint32_t node, char *list,
                      size_t size);
int ml_removexattr_node(struct afp_volume *volume, uint32_t node,
                        const char *name);
int ml_parent_node(struct afp_volume *volume, uint32_t node, uint32_t *parent);
int ml_list_node(struct afp_volume *volume, uint32_t node,
                 struct afp_listing *l);

int ml_getxattr_at(struct afp_volume *volume, const struct ml_target *t,
                   uint32_t node, const char *name, void *value, size_t size);
int ml_setxattr_at(struct afp_volume *volume, const struct ml_target *t,
                   uint32_t node, const char *name, const void *value,
                   size_t size, int flags);
int ml_listxattr_at(struct afp_volume *volume, const struct ml_target *t,
                    char *list, size_t size);
int ml_removexattr_at(struct afp_volume *volume, const struct ml_target *t,
                      uint32_t node, const char *name);

int ml_getresourcefork(struct afp_volume * volume, const char *path,
                       void *value, size_t size, off_t position);

int ml_setresourcefork(struct afp_volume * volume, const char *path,
                       const void *value, size_t size, off_t position);

int ml_setresourcefork_flags(struct afp_volume * volume, const char *path,
                             const void *value, size_t size, off_t position,
                             int flags);

int ml_truncateresourcefork(struct afp_volume * volume, const char *path,
                            uint64_t size);

int ml_removeresourcefork(struct afp_volume * volume, const char *path);

int ml_getfinderinfo(struct afp_volume * volume, const char *path,
                     void *value, size_t size);

int ml_setfinderinfo(struct afp_volume * volume, const char *path,
                     const void *value, size_t size);

int ml_setfinderinfo_flags(struct afp_volume * volume, const char *path,
                           const void *value, size_t size, int flags);

int ml_removefinderinfo(struct afp_volume * volume, const char *path);

int ml_getresourcefork_at(struct afp_volume *volume,
                          const struct ml_target *t, uint32_t node,
                          void *value, size_t size, off_t position);
int ml_setresourcefork_flags_at(struct afp_volume *volume,
                                const struct ml_target *t, uint32_t node,
                                const void *value, size_t size,
                                off_t position, int flags);
int ml_truncateresourcefork_at(struct afp_volume *volume,
                               const struct ml_target *t, uint32_t node,
                               uint64_t size);
int ml_removeresourcefork_at(struct afp_volume *volume,
                             const struct ml_target *t, uint32_t node);
int ml_getfinderinfo_at(struct afp_volume *volume, const struct ml_target *t,
                        void *value, size_t size);
int ml_setfinderinfo_at(struct afp_volume *volume, const struct ml_target *t,
                        const void *value, size_t size);
int ml_setfinderinfo_flags_at(struct afp_volume *volume,
                              const struct ml_target *t, const void *value,
                              size_t size, int flags);
int ml_removefinderinfo_at(struct afp_volume *volume,
                           const struct ml_target *t);


#endif
