/*!
 * @file
 * @brief The .AppleDouble view: the kinds of its entries and its operations
 *
 * The .AppleDouble view's interface, part of the mid level.
 * Lanes: data, metadata, directory.
 * Northbound: midlevel.c, and the files that read the kinds of its entries.
 */

#ifndef __RESOURCE_H_
#define __RESOURCE_H_

#define AFP_META_NONE 0
#define AFP_META_RESOURCE 1
#define AFP_META_APPLEDOUBLE 2
#define AFP_META_FINDERINFO 3
#define AFP_META_COMMENT 4
#define AFP_META_SERVER_ICON 5

#include <sys/types.h>

int appledouble_creat(struct afp_volume * volume, const char *path,
                      mode_t mode);


int appledouble_truncate(struct afp_volume * volume, const char *path,
                         off_t offset);

int appledouble_ftruncate(struct afp_volume * volume,
                          struct afp_file_info * fp, off_t offset);

int appledouble_getattr(struct afp_volume * volume,
                        const char *path, struct stat *stbuf);


int appledouble_readdir(struct afp_volume * volume,
                        const char *path, struct afp_listing *l);

int appledouble_open(struct afp_volume * volume, const char *path, int flags,
                     struct afp_file_info *newfp);

int appledouble_open_meta(struct afp_volume * volume, const char *path,
                          unsigned int resource, int flags,
                          struct afp_file_info *fp);
int appledouble_open_meta_at(struct afp_volume *volume,
                             const struct ml_target *t, unsigned int resource,
                             int flags, uint32_t node,
                             struct afp_file_info *fp);

int appledouble_read(struct afp_volume * volume, struct afp_file_info *fp,
                     char *buf, size_t size, off_t offset, size_t *amount_read,
                     int *eof);

int appledouble_write(struct afp_volume * volume, struct afp_file_info *fp,
                      const char *data, size_t size, off_t offset, size_t *totalwritten);

int appledouble_close(struct afp_volume * volume, struct afp_file_info * fp);

int appledouble_setattr(struct afp_volume * volume, const char *path);

int appledouble_unlink(struct afp_volume * volume, const char *path);

int appledouble_mkdir(struct afp_volume * volume, const char *path,
                      mode_t mode);

int appledouble_readlink(struct afp_volume * volume, const char *path,
                         char *buf, size_t size);

int appledouble_rmdir(struct afp_volume * volume, const char *path);

int appledouble_rename(struct afp_volume * volume, const char *path_from,
                       const char *path_to);

/* The view by a pseudo-file's kind and the target of the object it stands
 * for, and the kind a name has */
int appledouble_kind_of(const struct afp_volume *volume,
                        unsigned int parent_kind, unsigned int parent_did,
                        const char *name, char *objname, size_t size);
int appledouble_getattr_kind(struct afp_volume *volume,
                             const struct ml_target *t, unsigned int kind,
                             struct stat *stbuf);
int appledouble_open_kind(struct afp_volume *volume,
                          const struct ml_target *t, unsigned int kind,
                          int flags, struct afp_file_info *fp);
int appledouble_readdir_kind(struct afp_volume *volume,
                             const struct ml_target *t, unsigned int kind,
                             struct afp_listing *l);
int appledouble_truncate_kind(struct afp_volume *volume,
                              const struct ml_target *t, unsigned int kind,
                              uint32_t node, off_t offset);




#endif
