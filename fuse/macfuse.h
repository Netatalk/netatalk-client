/*!
 * @file
 * @brief macFUSE's two back ends and the volumes of FSKit's
 *
 * The interface of macfuse.c.
 * Lane: control.
 * Northbound: the mount daemon's commands.
 */

#ifndef NETATALK_CLIENT_MACFUSE_H
#define NETATALK_CLIENT_MACFUSE_H

/*! The device of macFUSE's kernel extension, there while it is loaded */
#define MACFUSE_DEVICE "/dev/macfuse0"

int macfuse_names_backend(const char *options);
int macfuse_names_fskit(const char *options);
int macfuse_lacks_extension(void);
int macfuse_fskit_is_sound(const char *pkgversion);
int macfuse_same_path(const char *a, const char *b);
int macfuse_volume_on(const char *mountpoint);

#endif
