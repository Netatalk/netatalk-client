/*
 *  macfuse.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief macFUSE's two back ends, its kernel extension and FSKit: the option
 *        that chooses one, what each needs, and FSKit's volumes
 *
 * Part of afpfsd, the FUSE front end, and outside AFP: facts about macFUSE.
 * Code that works around FSKit, in any file, has a comment that begins "FSKit
 * workaround" and names the issue of macfuse/macfuse that describes the fault,
 * if there is one. Some of these issues are closed, and the code is still needed.
 * Lane: control.
 * Northbound: the mount daemon's commands.
 * Southbound: the library's conversion of names.
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/param.h>
#include <sys/mount.h>
#endif

#include "lib/codepage.h"

#include "macfuse.h"

/*!
 * @brief Find the back end that a mount's FUSE options name
 *
 * @param[in] options  the options, separated by commas
 * @returns the last backend= among them, from its value on, or NULL
 */
static const char *named_backend(const char *options)
{
    const char *named = NULL;

    for (const char *o = options; o; o = strchr(o, ',')) {
        o += *o == ',';

        if (strncmp(o, "backend=", 8) == 0) {
            named = o + 8;
        }
    }

    return named;
}

/*!
 * @brief Whether a mount's FUSE options name a back end
 *
 * @param[in] options  the options, separated by commas
 * @returns 1 where they do, else 0
 */
int macfuse_names_backend(const char *options)
{
    return named_backend(options) != NULL;
}

/*!
 * @brief Whether a mount's FUSE options name FSKit as the back end
 *
 * macFUSE takes every other name for its kernel extension.
 *
 * @param[in] options  the options, separated by commas
 * @returns 1 where the last backend= among them names fskit, else 0
 */
int macfuse_names_fskit(const char *options)
{
    const char *backend = named_backend(options);
    return backend && strcspn(backend, ",") == 5
           && strncmp(backend, "fskit", 5) == 0;
}

/*!
 * @brief Whether this Mac has no kernel extension of macFUSE for a mount
 *
 * After a restart the extension is not loaded, and has no device, until
 * something mounts. So one that the user has allowed is loaded first.
 *
 * @returns 1 where there is none, else 0, as always outside macOS
 */
int macfuse_lacks_extension(void)
{
#ifdef __APPLE__
    FILE *shell;

    if (access(MACFUSE_DEVICE, F_OK) == 0) {
        return 0;
    }

    /* kmutil(8) lists the extensions that the user has allowed, loaded or not.
     * Loading another one would make macOS ask the user about it. system(3)
     * would block the event loop's wake-up, as macOS gives the signal mask
     * that it restores to every thread. */
    shell = popen("/usr/bin/kmutil showloaded --show all --list-only"
                  " 2> /dev/null"
                  " | /usr/bin/grep -q 'io[.]macfuse[.]filesystems[.]macfuse'"
                  " && /Library/Filesystems/macfuse.fs/Contents/Resources/"
                  "load_macfuse > /dev/null 2>&1", "r");

    if (shell) {
        pclose(shell);
    }

    return access(MACFUSE_DEVICE, F_OK) != 0;
#else
    return 0;
#endif
}

/*!
 * @brief Whether a macFUSE keeps a volume's data whole through FSKit
 *
 * An earlier one stores writes of 1 to 14 bytes as zeros, or hangs a volume
 * whose daemon has ended (macfuse/macfuse#1187, macfuse/macfuse#1201).
 *
 * @param[in] pkgversion  its libfuse's fuse_pkgversion()
 * @returns 1 from macFUSE 5.5.0 on, whose libfuse is 3.18.3, else 0
 */
int macfuse_fskit_is_sound(const char *pkgversion)
{
    int major;
    int minor;
    int patch = 0;

    if (sscanf(pkgversion, "%d.%d.%d", &major, &minor, &patch) < 2) {
        return 0;
    }

    return major * 1000000 + minor * 1000 + patch >= 3018003;
}

/*!
 * @brief Whether two pieces of UTF-8 are one text, A to Z taken as one with
 *        a to z
 *
 * @param[in] a      a piece without a character of four bytes
 * @param[in] a_len  its length
 * @param[in] b      another such piece
 * @param[in] b_len  its length
 * @returns 1 where they are the same once decomposed, else 0
 */
static int same_text(const char *a, size_t a_len, const char *b, size_t b_len)
{
    char one[PATH_MAX];
    char two[PATH_MAX];

    if (convert_utf8pre_to_utf8dec(a, (int) a_len, one, sizeof(one)) == 0
            && convert_utf8pre_to_utf8dec(b, (int) b_len, two,
                                          sizeof(two)) == 0) {
        return strcasecmp(one, two) == 0;
    }

    /* An empty piece, or one that is no UTF-8 */
    return a_len == b_len && strncasecmp(a, b, a_len) == 0;
}

/*!
 * @brief Whether two paths name one folder, A to Z taken as one with a to z
 *
 * macOS can report a name in another case than the user typed, or with its
 * accents as characters of their own.
 *
 * @param[in] a  a path
 * @param[in] b  a path
 * @returns 1 where they do, else 0
 */
int macfuse_same_path(const char *a, const char *b)
{
    /* The first bytes of four-byte characters, such as emoji, which the
     * conversion all turns into '~' */
    static const char first_bytes[] = "\xf0\xf1\xf2\xf3\xf4";

    for (;;) {
        size_t a_len = strcspn(a, first_bytes);
        size_t b_len = strcspn(b, first_bytes);

        if (!same_text(a, a_len, b, b_len)
                || strncmp(a + a_len, b + b_len, 4) != 0) {
            return 0;
        }

        a += a_len;
        b += b_len;

        if (*a == '\0') {
            return 1;
        }

        a += strnlen(a, 4);
        b += strnlen(b, 4);
    }
}

/*!
 * @brief Whether a macFUSE volume is mounted at a path
 *
 * FSKit workaround (macfuse/macfuse#1201, macfuse/macfuse#1227): for the two in
 * commands.c. The kernel's own table answers, as a volume whose daemon has
 * ended would not.
 *
 * @param[in] mountpoint  the path
 * @returns 1 where one is, else 0, as always outside macOS
 */
int macfuse_volume_on(const char *mountpoint)
{
    int found = 0;
#ifdef __APPLE__
    struct statfs *mounts = NULL;
    int count = getmntinfo_r_np(&mounts, MNT_NOWAIT);

    /* macFUSE has a module for local volumes too, macfuse-local */
    for (int i = 0; i < count && !found; i++) {
        found = strncmp(mounts[i].f_fstypename, "macfuse", 7) == 0
                && macfuse_same_path(mounts[i].f_mntonname, mountpoint);
    }

    free(mounts);
#else
    (void) mountpoint;
#endif
    return found;
}
