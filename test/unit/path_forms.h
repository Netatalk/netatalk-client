/*!
 * @file
 * @brief The unit tests' requests by path, in the library's target forms
 */

#ifndef NETATALK_CLIENT_TEST_PATH_FORMS_H_
#define NETATALK_CLIENT_TEST_PATH_FORMS_H_

#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "lib/afp_internal.h"
#include "lib/midlevel.h"
#include "lib/resource.h"

/*!
 * @brief Read the attributes at a path, from the cache while it holds them
 *
 * @param[in]  volume  the volume
 * @param[in]  path    UTF-8 path of a file, a folder or a pseudo-file
 * @param[out] st      receives the attributes
 * @returns 0, or a negative errno
 */
static inline int getattr_path(struct afp_volume *volume, const char *path,
                               struct stat *st)
{
    struct ml_target t;
    struct afp_dirent e;
    int ret;
    memset(st, 0, sizeof(*st));
    ret = appledouble_getattr(volume, path, st);

    if (ret) {
        return ret < 0 ? ret : 0;
    }

    ret = ml_resolve_cached(volume, path, &t);
    ret = ret ? ret : ml_lookup_at(volume, &t, &e);
    return ret ? ret : ml_dirent_to_stat(volume, &t, &e, st);
}

/*!
 * @brief Read a symbolic link's target at a path
 *
 * @param[in]  volume  the volume
 * @param[in]  path    UTF-8 path of the link
 * @param[out] buf     receives the target
 * @param[in]  size    bytes of buf
 * @returns 0, or a negative errno
 */
static inline int readlink_path(struct afp_volume *volume, const char *path,
                                char *buf, size_t size)
{
    struct ml_target t;
    int ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_readlink_at(volume, &t, 0, buf, size);
}

/*!
 * @brief Make a symbolic link at a path
 *
 * @param[in] volume  the volume
 * @param[in] target  the link's target
 * @param[in] path    UTF-8 path of the link
 * @returns 0, or a negative errno
 */
static inline int symlink_path(struct afp_volume *volume, const char *target,
                               const char *path)
{
    struct ml_target t;
    int ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_symlink_at(volume, target, &t);
}

/*!
 * @brief Create a file at a path and open it
 *
 * @param[in]  volume  the volume
 * @param[in]  path    UTF-8 path of the file
 * @param[in]  flags   the open's flags
 * @param[in]  mode    the new file's mode
 * @param[out] fp      receives the open fork
 * @returns 0, or a negative errno
 */
static inline int create_open_path(struct afp_volume *volume,
                                   const char *path, int flags, mode_t mode,
                                   struct afp_file_info **fp)
{
    struct ml_target t;
    int ret = ml_resolve(volume, path, &t);
    return ret ? ret : ml_create_open_at(volume, &t, flags, mode, fp);
}

/*!
 * @brief Rename an object at a path, running its tail before the return
 *
 * @param[in] volume  the volume
 * @param[in] from    UTF-8 path of the object
 * @param[in] to      UTF-8 path it takes
 * @param[in] flags   ML_RENAME_EXCL, ML_RENAME_REPLACE or 0
 * @returns 0, or a negative errno
 */
static inline int rename_flags_path(struct afp_volume *volume,
                                    const char *from, const char *to,
                                    unsigned int flags)
{
    struct ml_target source;
    struct ml_target dest;
    struct ml_tail tail;
    int ret = ml_resolve(volume, from, &source);
    ret = ret ? ret : ml_resolve(volume, to, &dest);

    if (ret) {
        return ret;
    }

    ret = ml_rename_flags_at(volume, &source, &dest, flags, &tail);
    ml_tail_run(&tail);
    return ret;
}

#endif
