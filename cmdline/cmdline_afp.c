/*
    Copyright (C) 1987-2002 Free Software Foundation, Inc.
    Copyright (C) 2007 Alex deVries <alexthepuffin@gmail.com>
    Copyright (C) 2024-2026 Daniel Markstedt <daniel@mindani.net>
    Copyright (C) 2026 Andy Lemin (andylemin)

    This is based on readline's fileman.c example, which is very useful.
    The original fileman.c carries the following notice:

    This file is part of the GNU Readline Library, a library for
    reading lines of text with interactive input and history editing.

    The GNU Readline Library is free software; you can redistribute it
    and/or modify it under the terms of the GNU General Public License
    as published by the Free Software Foundation; either version 2, or
    (at your option) any later version.

    The GNU Readline Library is distributed in the hope that it will be
    useful, but WITHOUT ANY WARRANTY; without even the implied warranty
    of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    The GNU General Public License is often shipped with GNU software, and
    is generally kept in a file called COPYING or LICENSE.  If you do not
    have a copy of the license, write to the Free Software Foundation,
    59 Temple Place, Suite 330, Boston, MA 02111 USA.
*/

/*!
 * @file
 * @brief afpcmd's commands, run on a server and its volumes through libafpsl
 *
 * Part of afpcmd: its commands.
 * Lanes: data, metadata, directory, control.
 * Northbound: the command loop of cmdline_main.c.
 * Southbound: libafpsl.
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <stdint.h>
#include <inttypes.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <syslog.h>
#include <termios.h>
#include <unistd.h>

#ifdef HAVE_LIBBSD
#include <bsd/string.h>
#endif

#ifdef HAVE_LIBREADLINE
#include <readline/readline.h>
#elif defined(HAVE_LIBEDIT)
#ifdef HAVE_EDITLINE_READLINE_H
#include <editline/readline.h>
#else
#include <readline.h>
#endif
#endif

#include "netatalk-client/afpsl.h"

#include "lib/utils.h"
#include "cmdline_afp.h"

#define CMDLINE_ERROR_LEN 1024

static struct afpc_path curdir;
static struct afpc_url url;
static int cmdline_log_min_rank = 2; /* Default rank: notice */
static int verbose_mode = 0;
static char connect_servername[AFPC_SERVER_NAME_UTF8_LEN];
static char last_log_message[CMDLINE_ERROR_LEN];

int full_url = 0;

static void cmdline_stateless_log(void *user_data, int loglevel,
                                  const char *message);

#define DEFAULT_DIRECTORY "/"
#define METADATA_OUTPUT_MODE 0600
#define DIRECTORY_PAGE_SIZE 256

enum directory_prompt_result {
    DIRECTORY_PROMPT_CONTINUE = 0,
    DIRECTORY_PROMPT_QUIT = 1,
    DIRECTORY_PROMPT_ERROR = -1,
};

static void cmdline_secure_clear(void *data, size_t size)
{
    volatile unsigned char *p = data;

    while (size-- > 0) {
        *p++ = 0;
    }
}

static int cmdline_log_rank(int loglevel)
{
    switch (loglevel) {
    case LOG_DEBUG:
        return 0;

    case LOG_INFO:
        return 1;

    case LOG_NOTICE:
        return 2;

    case LOG_WARNING:
        return 3;

    case LOG_ERR:
        return 4;

    default:
        return 2;
    }
}

static void cmdline_sanitize_text(const char *text, char *sanitized,
                                  size_t size)
{
    static const char hex[] = "0123456789abcdef";
    size_t pos = 0;

    if (size == 0) {
        return;
    }

    if (!text) {
        sanitized[0] = '\0';
        return;
    }

    while (*text && pos + 1 < size) {
        unsigned char ch = (unsigned char) * text++;

        if (ch == '\r' || ch == '\n' || ch == '\t') {
            if (pos + 2 >= size) {
                break;
            }

            sanitized[pos++] = '\\';
            sanitized[pos++] = ch == '\r' ? 'r' : ch == '\n' ? 'n' : 't';
        } else if (ch < 0x20 || ch == 0x7f) {
            if (pos + 4 >= size) {
                break;
            }

            sanitized[pos++] = '\\';
            sanitized[pos++] = 'x';
            sanitized[pos++] = hex[ch >> 4];
            sanitized[pos++] = hex[ch & 0x0f];
        } else {
            sanitized[pos++] = (char)ch;
        }
    }

    sanitized[pos] = '\0';
}

static afpc_volume_t vol_id = NULL;
static afpc_server_t server_id = NULL;
static int connected = 0;
static int quit_requested = 0;
static enum afp_metadata_mode transfer_metadata_mode = AFP_METADATA_AUTO;
static unsigned int attach_options = AFP_SL_VOLUME_NO_LOCKING;
/* How to replace an afpsld that lacks what this afpcmd asks of it */
static const char stale_daemon_hint[] =
    "quit every afpcmd, then run afpc sl exit to replace afpsld";
static int metadata_warning_emitted = 0;

static int write_all_fd(int fd, const void *data, size_t size);

static const char *current_directory(void)
{
    return curdir.data ? curdir.data : DEFAULT_DIRECTORY;
}

static int set_current_directory(const char *path)
{
    if (!path || path[0] == '\0') {
        path = DEFAULT_DIRECTORY;
    }

    return afpc_path_set(&curdir, path, AFPC_MAX_UTF8_PATH_BYTES);
}

static char *duplicate_remote_path(const char *path)
{
    struct afpc_path copy = { 0 };

    if (!path || path[0] == '\0') {
        path = DEFAULT_DIRECTORY;
    }

    if (afpc_path_set(&copy, path, AFPC_MAX_UTF8_PATH_BYTES) < 0) {
        return NULL;
    }

    return copy.data;
}

static char *join_remote_path(const char *parent, const char *name)
{
    struct afpc_path path = { 0 };

    if (!parent || parent[0] == '\0') {
        parent = DEFAULT_DIRECTORY;
    }

    if (!name || name[0] == '\0') {
        return duplicate_remote_path(parent);
    }

    if (afpc_path_join(&path, parent, name,
                       AFPC_MAX_UTF8_PATH_BYTES) < 0) {
        return NULL;
    }

    return path.data;
}

static char *join_local_path(const char *parent, const char *name)
{
    struct afpc_path path = { 0 };

    if (afpc_path_join(&path, parent, name, AFPC_PATH_UNBOUNDED) < 0) {
        return NULL;
    }

    return path.data;
}

static const char *display_text(const char *text, char *buf, size_t size)
{
    cmdline_sanitize_text(text, buf, size);
    return buf;
}

/*!
 * @brief A remote path or name for a message, its controls escaped
 *
 * The text lives in a static buffer until the next call, so a recursive
 * copy's frames stay small; afpcmd runs every command on one thread.
 *
 * @param[in] path  the remote path or name
 * @returns the escaped text
 */
static const char *remote_display(const char *path)
{
    static char display[AFPC_MAX_UTF8_PATH_STORAGE * 4];
    return display_text(path, display, sizeof(display));
}

/*!
 * @brief A local path for a message, its controls escaped
 *
 * The text lives in a static buffer until the next call, as
 * remote_display()'s does.
 *
 * @param[in] path  the local path
 * @returns the escaped text
 */
static const char *local_display(const char *path)
{
    static char display[PATH_MAX * 4];
    return display_text(path, display, sizeof(display));
}

/* Metadata sidecars are an implementation detail of the selected local
 * storage mode.  Recursive uploads must not expose them as AFP data files;
 * their contents are transferred while processing the corresponding file. */
static int metadata_sidecar_entry(const char *name)
{
    if (transfer_metadata_mode == AFP_METADATA_AUTO) {
        return strncmp(name, "._", 2) == 0
               || strcmp(name, ".AppleDouble") == 0;
    }

    if (transfer_metadata_mode == AFP_METADATA_MACOS) {
        return strncmp(name, "._", 2) == 0;
    }

    if (transfer_metadata_mode == AFP_METADATA_NETATALK) {
        return strcmp(name, ".AppleDouble") == 0;
    }

    return 0;
}

/* Consume the command-local recursive option.  Command handlers receive the
 * text following the command name, so this deliberately only recognizes -r
 * as the first argument (for example, "get -r directory"). */
static int command_recursive_option(char **arg)
{
    char *p = *arg;

    while (isspace((unsigned char) * p)) {
        p++;
    }

    if (p[0] != '-' || p[1] != 'r'
            || (p[2] != '\0' && !isspace((unsigned char)p[2]))) {
        return 0;
    }

    p += 2;

    while (isspace((unsigned char) * p)) {
        p++;
    }

    *arg = p;
    return 1;
}

static int attach_volume_with_password_prompt(afpc_server_t attach_server_id,
                                              afpc_volume_t *vol_id_ptr,
                                              unsigned int volume_options);

static unsigned int get_uam_mask_for_url(void)
{
    if (url.uamname[0] != '\0') {
        return afp_sl_uam_by_name(url.uamname);
    }

    return afp_sl_default_uams();
}

static int is_recoverable_session_error(int ret)
{
    return afp_sl_recovery_for_error(ret) != AFP_SL_RECOVERY_NONE;
}

static void report_reconnect_identity_failure(void)
{
    printf("Reconnect refused: AFP server identity could not be verified "
           "(ServerSignature changed or is unavailable).\n");
}

/*!
 * @brief Reconnect the session the daemon lost, and attach its volume and
 *        directory again
 *
 * @param[in] restore_volume  1 to attach the volume even when none was
 * @param[in] restore_dir     1 to return to the working directory
 * @returns 0, or -1 when the session or its volume is not restored
 */
static int recover_session(int restore_volume, int restore_dir)
{
    char mesg[CMDLINE_ERROR_LEN];
    unsigned int uam_mask;
    int ret = -1;
    afpc_server_t new_server_id = NULL;
    afpc_volume_t new_vol_id = NULL;
    afpc_server_t old_server_id;
    afpc_volume_t old_vol_id;
    struct afpc_url reconnect_url;
    struct afpc_url resume_url;
    char saved_volume[AFPC_VOLUME_NAME_UTF8_LEN];
    char *saved_dir = NULL;
    int had_volume;
    int was_connected;
    unsigned int volume_options = attach_options;

    if (!connected) {
        return -1;
    }

    memset(mesg, 0, sizeof(mesg));
    strlcpy(saved_volume, url.volumename, sizeof(saved_volume));
    saved_dir = strdup(current_directory());

    if (!saved_dir) {
        return -1;
    }

    had_volume = (vol_id != NULL);
    old_server_id = server_id;
    old_vol_id = vol_id;
    was_connected = connected;
    uam_mask = get_uam_mask_for_url();

    if (uam_mask == 0) {
        free(saved_dir);
        return -1;
    }

    reconnect_url = url;

    if (connect_servername[0] != '\0') {
        strlcpy(reconnect_url.servername, connect_servername,
                sizeof(reconnect_url.servername));
    }

    resume_url = reconnect_url;
    cmdline_secure_clear(resume_url.password, sizeof(resume_url.password));
    /*
     * Prefer resuming the daemon's existing AFP session.  This mirrors the
     * manual recovery path of detaching to the volume list, and avoids tearing
     * down a server connection that may still be usable after an idle timeout.
     */
    ret = afp_sl_resume(&resume_url, uam_mask, &new_server_id, mesg);

    if (ret != 0) {
        /* A signature mismatch means the daemon found the old session but
         * refused to reuse it.  Do not silently turn that into a fresh login
         * to a different AFP server. */
        if (ret == -EPROTO) {
            report_reconnect_identity_failure();
            free(saved_dir);
            return -1;
        }

        ret = afp_sl_connect(&reconnect_url, uam_mask, &new_server_id,
                             mesg);

        if (ret != 0) {
            if (ret == -EPROTO) {
                report_reconnect_identity_failure();
            }

            free(saved_dir);
            return -1;
        }
    }

    if ((restore_volume || had_volume) && saved_volume[0] != '\0') {
        strlcpy(url.volumename, saved_volume, sizeof(url.volumename));
        ret = attach_volume_with_password_prompt(new_server_id, &new_vol_id,
                                                 volume_options);

        if (ret != 0) {
            goto error;
        }
    }

    if (old_server_id && old_server_id != new_server_id
            && afp_sl_disconnect(&old_server_id) != 0) {
        afp_sl_exit();
    }

    server_id = new_server_id;
    connected = 1;
    vol_id = new_vol_id;

    if (restore_dir && saved_dir[0] != '\0'
            && set_current_directory(saved_dir) != 0) {
        goto error;
    }

    free(saved_dir);
    return 0;
error:

    if (new_server_id && new_server_id != old_server_id) {
        afp_sl_disconnect(&new_server_id);
    }

    server_id = old_server_id;
    vol_id = old_vol_id;
    connected = was_connected;
    strlcpy(url.volumename, saved_volume, sizeof(url.volumename));
    (void)set_current_directory(saved_dir);
    free(saved_dir);
    return -1;
}

/* Parse one or two command arguments without imposing a stack-sized path
 * limit.  Callers own the returned strings. */
static int escape_paths_alloc(char **outgoing1, char **outgoing2,
                              const char *incoming)
{
    char *first = NULL;
    char *second = NULL;
    char *writeto;
    size_t incoming_len;
    size_t written = 0;
    int inquote = 0;
    int inescape = 0;
    int donewith1 = 0;

    if (!outgoing1 || !incoming) {
        return -1;
    }

    *outgoing1 = NULL;

    if (outgoing2) {
        *outgoing2 = NULL;
    }

    /* A command line can contain two AFP paths, and quoting or escaping can
     * make its encoded representation longer than either path.  Enforce the
     * AFP limit after splitting, when each path is resolved for the server. */
    incoming_len = strlen(incoming);

    if (incoming_len == 0 || incoming_len == SIZE_MAX) {
        return -1;
    }

    first = malloc(incoming_len + 1U);

    if (!first) {
        return -1;
    }

    if (outgoing2) {
        second = malloc(incoming_len + 1U);

        if (!second) {
            free(first);
            return -1;
        }
    }

    writeto = first;

    for (size_t i = 0; i < incoming_len; i++) {
        char ch = incoming[i];

        if (ch == '"') {
            if (inescape) {
                inescape = 0;
            } else {
                inquote = !inquote;
                continue;
            }
        } else if (ch == ' ' && !inescape && !inquote) {
            if (donewith1 || !outgoing2) {
                break;
            }

            first[written] = '\0';
            writeto = second;
            written = 0;
            donewith1 = 1;
            continue;
        } else if (ch == '\\' && !inescape) {
            inescape = 1;
            continue;
        } else if (inescape) {
            inescape = 0;
        }

        writeto[written++] = ch;
    }

    if (inquote || (outgoing2 && !donewith1)) {
        free(first);
        free(second);
        return -1;
    }

    writeto[written] = '\0';
    *outgoing1 = first;

    if (outgoing2) {
        *outgoing2 = second;
    }

    return 0;
}

static unsigned int tvdiff(struct timeval * starttv, struct timeval * endtv)
{
    unsigned int d;
    d = (endtv->tv_sec - starttv->tv_sec) * 1000;
    d += (endtv->tv_usec - starttv->tv_usec) / 1000;
    return d;
}

static void printdiff(struct timeval * starttv, struct timeval *endtv,
                      unsigned long long *amount_written)
{
    unsigned int diff;
    unsigned long long kb_written;
    diff = tvdiff(starttv, endtv);
    float frac = ((float) diff) / 1000.0; /* Now in seconds */
    printf("    Transferred %lld bytes in ", *amount_written);
    printf("%.3f seconds. ", frac);
    /* Now calculate the transfer rate */
    kb_written = (*amount_written / 1000);
    float rate = (kb_written) / frac;
    printf("(%.0f kB/s)\n", rate);
}

static int cmdline_getpass(void)
{
    char *passwd;

    /* Prompt for password if:
     * - password is "-" (explicit prompt request), or
     * - a username was given but password is empty
     *   (without username, we fall back to guest auth as "nobody") */
    if (strcmp(url.password, "-") == 0 ||
            (url.username[0] != '\0'
             && strcmp(url.username, "nobody") != 0
             && url.password[0] == '\0')) {
        size_t password_len;
        passwd = getpass("Password: ");

        if (!passwd) {
            return -1;
        }

        password_len = strlen(passwd);

        if (password_len >= sizeof(url.password)) {
            cmdline_secure_clear(passwd, password_len);
            fprintf(stderr, "Password is too long.\n");
            return -1;
        }

        memcpy(url.password, passwd, password_len + 1);
        cmdline_secure_clear(passwd, password_len);
    }

    return 0;
}

static int cmdline_get_volpass(void)
{
    char *volpass;
    volpass = getpass("Volume password:");

    if (volpass == NULL) {
        return -1;  /* Ctrl+C or error */
    }

    strlcpy(url.volpassword, volpass, sizeof(url.volpassword));
    /* Clear the getpass() static buffer up to the max we could have used */
    cmdline_secure_clear(volpass, sizeof(url.volpassword) - 1);
    return 0;
}

static int attach_volume_with_password_prompt(afpc_server_t attach_server_id,
                                              afpc_volume_t *vol_id_ptr,
                                              unsigned int volume_options)
{
    enum afp_sl_attach_status status;
    int ret = -1;
    /* Clear any previous password to force a fresh prompt if needed */
    cmdline_secure_clear(url.volpassword, sizeof(url.volpassword));
    /* First attempt */
    ret = afp_sl_attach(attach_server_id, &url, volume_options, vol_id_ptr,
                        &status);

    if (ret == 0) {
        return 0;
    }

    if (status == AFP_SL_ATTACH_STATUS_PASSWORD_REQUIRED) {
        if (cmdline_get_volpass() != 0) {
            printf("Password prompt cancelled.\n");
            return -EACCES;
        }

        /* Second attempt with password */
        ret = afp_sl_attach(attach_server_id, &url, volume_options, vol_id_ptr,
                            &status);
    }

    return ret;
}


static char *get_server_path_alloc(const char *filename)
{
    if (!filename) {
        return NULL;
    }

    if (filename[0] == '/') {
        return duplicate_remote_path(filename);
    }

    return join_remote_path(current_directory(), filename);
}

static void metadata_warn(unsigned int warnings)
{
    if (warnings != AFP_METADATA_WARNING_NONE && !metadata_warning_emitted) {
        fprintf(stderr, "Warning: some metadata could not be represented by "
                        "the selected storage mode.\n");
        metadata_warning_emitted = 1;
    }
}

static int metadata_list_next(const char *list, size_t size, size_t *pos,
                              const char **name)
{
    size_t length;

    if (*pos >= size) {
        return 0;
    }

    length = strnlen(list + *pos, size - *pos);

    if (length == size - *pos) {
        return -EIO;
    }

    *name = list + *pos;
    *pos += length + 1U;
    return 1;
}

static int remote_xattr_list(const char *path, char **list, size_t *size)
{
    int ret = afp_sl_listxattr(&vol_id, path, NULL, 0);
    *list = NULL;
    *size = 0;

    if (ret <= 0) {
        return ret;
    }

    if ((size_t)ret > AFP_SL_XATTR_LIST_MAX) {
        return -E2BIG;
    }

    *list = malloc((size_t)ret);

    if (!*list) {
        return -ENOMEM;
    }

    int got = afp_sl_listxattr(&vol_id, path, *list, (size_t)ret);

    if (got < 0 || got > ret) {
        free(*list);
        *list = NULL;
        return got < 0 ? got : -EIO;
    }

    *size = (size_t)got;
    return 0;
}

static int remote_xattr_get(const char *path, const char *name,
                            void **value, size_t *size)
{
    int ret = afp_sl_getxattr(&vol_id, path, name, NULL, 0);
    *value = NULL;
    *size = 0;

    if (ret < 0) {
        return ret;
    }

    if (ret > AFP_SL_METADATA_CHUNK) {
        return -E2BIG;
    }

    *value = malloc(ret ? (size_t)ret : 1U);

    if (!*value) {
        return -ENOMEM;
    }

    if (ret > 0) {
        int got = afp_sl_getxattr(&vol_id, path, name, *value, (size_t)ret);

        if (got < 0 || got > ret) {
            free(*value);
            *value = NULL;
            return got < 0 ? got : -EIO;
        }

        ret = got;
    }

    *size = (size_t)ret;
    return 0;
}

/*!
 * @brief Read a whole directory through the daemon, a page at a time
 *
 * @param[in]  path   path of the directory on the volume
 * @param[out] files  receives the entries, which the caller frees
 * @param[out] count  receives how many
 * @returns 0, or a negative errno
 */
static int remote_readdir_all(const char *path,
                              struct afpc_file_info **files,
                              unsigned int *count)
{
    struct afpc_file_info *all = NULL;
    size_t total = 0;
    int eod = 0;

    while (!eod) {
        struct afpc_file_info *page = NULL;
        unsigned int page_count = 0;

        if (total > INT_MAX) {
            free(all);
            return -EOVERFLOW;
        }

        /* afpsld lists the directory again for each page. */
        int ret = afp_sl_readdir(&vol_id, path, NULL, (int)total, 1000,
                                 &page_count, &page, &eod);

        if (ret != 0) {
            free(page);
            free(all);
            return ret;
        }

        if (page_count == 0) {
            free(page);
            break;
        }

        if ((size_t)page_count > SIZE_MAX / sizeof(*all) - total) {
            free(page);
            free(all);
            return -EOVERFLOW;
        }

        size_t new_total = total + (size_t)page_count;
        struct afpc_file_info *grown = realloc(all,
                                               new_total * sizeof(*all));

        if (!grown) {
            free(page);
            free(all);
            return -ENOMEM;
        }

        all = grown;
        memcpy(all + total, page, (size_t)page_count * sizeof(*all));
        total = new_total;
        free(page);
    }

    if (total > UINT_MAX) {
        free(all);
        return -EOVERFLOW;
    }

    *files = all;
    *count = (unsigned int)total;
    return 0;
}

static int apply_remote_posix_metadata(const char *path, const struct stat *st)
{
    int ret = afp_sl_chmod(&vol_id, path, NULL, st->st_mode & 07777);

    if (ret != 0 && ret != -ENOTSUP && ret != -ENOSYS && ret != -EACCES) {
        return ret;
    }

    struct utimbuf times = { .actime = st->st_mtime, .modtime = st->st_mtime };

    ret = afp_sl_utime(&vol_id, path, NULL, &times);

    return ret == 0 || ret == -ENOTSUP || ret == -ENOSYS || ret == -EACCES
           ? 0 : ret;
}

static int copy_local_metadata_to_remote(const char *local_path,
                                         const char *remote_path,
                                         const struct stat *st)
{
    unsigned int warnings = 0;

    if (transfer_metadata_mode == AFP_METADATA_NONE) {
        return 0;
    }

    int ret = afp_sl_metadata_copy_local_to_remote(local_path,
                                                   transfer_metadata_mode,
                                                   &vol_id,
                                                   remote_path,
                                                   &warnings);
    metadata_warn(warnings);

    if (ret < 0) {
        return ret;
    }

    return apply_remote_posix_metadata(remote_path, st);
}

static int copy_remote_metadata_to_local(const char *remote_path,
                                         const char *local_path,
                                         const struct stat *st)
{
    unsigned int warnings = 0;

    if (transfer_metadata_mode == AFP_METADATA_NONE) {
        return 0;
    }

    int ret = afp_sl_metadata_copy_remote_to_local(&vol_id,
                                                   remote_path,
                                                   local_path,
                                                   transfer_metadata_mode,
                                                   &warnings);
    metadata_warn(warnings);

    if (ret < 0) {
        return ret;
    }

    if (chmod(local_path, st->st_mode & 07777) < 0 && errno != EPERM) {
        return -errno;
    }

    struct timespec times[2] = {
        { .tv_sec = st->st_mtime, .tv_nsec = 0 },
        { .tv_sec = st->st_mtime, .tv_nsec = 0 },
    };

    return utimensat(AT_FDCWD, local_path, times, 0) < 0 ? -errno : 0;
}

static int copy_remote_metadata(const char *source, const char *target,
                                const struct stat *st)
{
    unsigned int warnings = 0;

    if (transfer_metadata_mode == AFP_METADATA_NONE) {
        return 0;
    }

    int ret = afp_sl_metadata_copy_remote_to_remote(&vol_id, source, &vol_id,
                                                    target, &warnings);
    metadata_warn(warnings);

    if (ret < 0) {
        return ret;
    }

    return apply_remote_posix_metadata(target, st);
}

static void print_file_details_basic(struct afpc_file_info * p,
                                     int size_width)
{
    struct tm * mtime;
    time_t t;
#define DATE_LEN 32
    char datestr[DATE_LEN];
    char mode_str[11];
    uint32_t mode = p->unixprivs.permissions;
    snprintf(mode_str, sizeof(mode_str), "----------");
    t = p->modification_date;
    mtime = localtime(&t);

    if (S_ISDIR(mode)) {
        mode_str[0] = 'd';
    }

    if (mode & S_IRUSR) {
        mode_str[1] = 'r';
    }

    if (mode & S_IWUSR) {
        mode_str[2] = 'w';
    }

    if (mode & S_IXUSR) {
        mode_str[3] = 'x';
    }

    if (mode & S_IRGRP) {
        mode_str[4] = 'r';
    }

    if (mode & S_IWGRP) {
        mode_str[5] = 'w';
    }

    if (mode & S_IXGRP) {
        mode_str[6] = 'x';
    }

    if (mode & S_IROTH) {
        mode_str[7] = 'r';
    }

    if (mode & S_IWOTH) {
        mode_str[8] = 'w';
    }

    if (mode & S_IXOTH) {
        mode_str[9] = 'x';
    }

    strftime(datestr, DATE_LEN, "%F %H:%M", mtime);
    printf("%s %*lld %s %s\n", mode_str, size_width, p->size, datestr, p->name);
}

static enum directory_prompt_result prompt_next_directory_page(
    unsigned int shown)
{
    struct termios old_termios;
    struct termios new_termios;
    char ch;
    int stdin_is_tty = isatty(STDIN_FILENO);

    if (stdin_is_tty) {
        printf("-- %u entries shown; press any key for next page, or q to quit --",
               shown);
    } else {
        printf("-- %u entries shown; press Enter for next page, or q then Enter to quit --",
               shown);
    }

    fflush(stdout);

    if (!stdin_is_tty) {
        char *line = readline("");
        printf("\n");

        if (!line) {
            return DIRECTORY_PROMPT_ERROR;
        }

        enum directory_prompt_result result =
            line[0] == 'q' || line[0] == 'Q'
            ? DIRECTORY_PROMPT_QUIT : DIRECTORY_PROMPT_CONTINUE;
        free(line);
        return result;
    }

    if (tcgetattr(STDIN_FILENO, &old_termios) != 0) {
        int c = getchar();
        printf("\n");

        if (c == EOF) {
            return DIRECTORY_PROMPT_ERROR;
        }

        return c == 'q' || c == 'Q'
               ? DIRECTORY_PROMPT_QUIT : DIRECTORY_PROMPT_CONTINUE;
    }

    new_termios = old_termios;
    new_termios.c_lflag &= ~(ICANON | ECHO);
    new_termios.c_cc[VMIN] = 1;
    new_termios.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSANOW, &new_termios) != 0) {
        int c = getchar();
        printf("\n");

        if (c == EOF) {
            return DIRECTORY_PROMPT_ERROR;
        }

        return c == 'q' || c == 'Q'
               ? DIRECTORY_PROMPT_QUIT : DIRECTORY_PROMPT_CONTINUE;
    }

    ssize_t bytes_read = read(STDIN_FILENO, &ch, 1);
    tcsetattr(STDIN_FILENO, TCSANOW, &old_termios);
    printf("\n");

    if (bytes_read != 1) {
        return DIRECTORY_PROMPT_ERROR;
    }

    return ch == 'q' || ch == 'Q'
           ? DIRECTORY_PROMPT_QUIT : DIRECTORY_PROMPT_CONTINUE;
}

static unsigned int directory_entries_per_screen(void)
{
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0
            && ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) != 0) {
        return DIRECTORY_PAGE_SIZE;
    }

    if (ws.ws_row <= 1) {
        return 1;
    }

    return (unsigned int)ws.ws_row - 1U;
}

/*!
 * @brief Attach a volume of the connected server by its name, and start at
 *        its root
 *
 * @param[in] volume_name  the volume's name
 * @returns 0, or -1 after printing why
 */
static int attach_named_volume(const char *volume_name)
{
    unsigned int volume_options = attach_options;
    int ret;

    if (strlcpy(url.volumename, volume_name, sizeof(url.volumename))
            >= sizeof(url.volumename)) {
        printf("Volume name is too long\n");
        return -1;
    }

    ret = attach_volume_with_password_prompt(server_id, &vol_id,
                                             volume_options);

    if (ret != 0
            && is_recoverable_session_error(ret)
            && recover_session(0, 0) == 0) {
        ret = attach_volume_with_password_prompt(server_id, &vol_id,
                                                 volume_options);
    }

    if (ret != 0) {
        if (ret == -EACCES) {
            printf("Could not attach to volume %s: authentication failed\n",
                   url.volumename);
        } else if (ret == -ENODEV) {
            printf("Volume %s does not exist on this server\n",
                   url.volumename);
        } else if (ret == -ENOTSUP) {
            printf("afpsld cannot refuse a second writer; %s\n",
                   stale_daemon_hint);
        } else {
            printf("Could not attach to volume %s\n", url.volumename);
        }

        url.volumename[0] = '\0';
        return -1;
    }

    printf("Attached to volume %s\n", url.volumename);

    if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
        return -1;
    }

    return 0;
}

static int parse_volume_slot(const char *line, unsigned int numvols,
                             unsigned int *index)
{
    char *end;
    const char *start = line;
    unsigned long slot;

    while (isspace((unsigned char) * start)) {
        start++;
    }

    if (!isdigit((unsigned char) * start)) {
        return -EINVAL;
    }

    errno = 0;
    slot = strtoul(start, &end, 10);

    while (isspace((unsigned char) * end)) {
        end++;
    }

    if (errno != 0 || end == start || *end != '\0'
            || slot == 0 || slot > numvols) {
        return -EINVAL;
    }

    *index = (unsigned int)slot - 1;
    return 0;
}

static void render_volume_picker(const struct afpc_volume_info *vols,
                                 unsigned int numvols)
{
    printf("\nAvailable volumes on %s:\n\n", url.servername);

    for (unsigned int i = 0; i < numvols; i++) {
        printf("  %u  %s\n", i + 1, vols[i].volume_name_printable);
    }

    puts("\n  q  Quit\n");
}

static int pick_volume(void)
{
    unsigned int numvols = 0;
    struct afpc_volume_info *vols;
    unsigned int count = 100; /* Reasonable limit for CLI listing */
    int ret;
    vols = malloc(sizeof(struct afpc_volume_info) * count);

    if (!vols) {
        printf("Out of memory\n");
        return -1;
    }

    ret = afp_sl_getvols(server_id, &url, 0, count, &numvols, vols);

    if (ret != 0 && is_recoverable_session_error(ret)
            && recover_session(0, 0) == 0) {
        numvols = 0;
        ret = afp_sl_getvols(server_id, &url, 0, count, &numvols, vols);
    }

    if (ret != 0) {
        printf("Could not list volumes\n");
        free(vols);
        return -1;
    }

    if (numvols == 0) {
        printf("\nAvailable volumes on %s:\n\n", url.servername);
        puts("  No volumes available.");
        free(vols);
        return 0;
    }

    for (;;) {
        char *line;
        unsigned int index;
        render_volume_picker(vols, numvols);
        line = readline("afpcmd: ");

        if (!line || strcmp(line, "q") == 0) {
            free(line);
            quit_requested = 1;
            cmdline_afp_exit();
            ret = 0;
            break;
        }

        if (parse_volume_slot(line, numvols, &index) != 0) {
            fputs("Choose a listed volume number, or q to quit.\n",
                  stderr);
            free(line);
            continue;
        }

        free(line);
        ret = attach_named_volume(vols[index].volume_name_printable);

        if (ret == 0) {
            break;
        }
    }

    free(vols);
    return ret;
}

int com_pass(char *unused)
{
    (void)unused;
    const char *old_password;
    const char *new_password;
    const char *new_password_confirm;
    enum afp_sl_password_change_status status;
    int ret;

    if (!connected) {
        printf("You're not connected to a server.\n");
        return -1;
    }

    old_password = getpass("Old password: ");

    if (old_password == NULL || old_password[0] == '\0') {
        printf("Password change cancelled.\n");
        return -1;
    }

    /* stash old_password since getpass uses a static buffer */
    char old_pw_buf[AFPC_MAX_PASSWORD_LEN];
    strlcpy(old_pw_buf, old_password, sizeof(old_pw_buf));
    new_password = getpass("New password: ");

    if (new_password == NULL || new_password[0] == '\0') {
        printf("Password change cancelled.\n");
        cmdline_secure_clear(old_pw_buf, sizeof(old_pw_buf));
        return -1;
    }

    /* stash new_password since getpass uses a static buffer */
    char new_pw_buf[AFPC_MAX_PASSWORD_LEN];
    strlcpy(new_pw_buf, new_password, sizeof(new_pw_buf));
    new_password_confirm = getpass("Confirm new password: ");

    if (new_password_confirm == NULL) {
        printf("Password change cancelled.\n");
        cmdline_secure_clear(old_pw_buf, sizeof(old_pw_buf));
        cmdline_secure_clear(new_pw_buf, sizeof(new_pw_buf));
        return -1;
    }

    if (strcmp(new_pw_buf, new_password_confirm) != 0) {
        printf("Passwords do not match.\n");
        cmdline_secure_clear(old_pw_buf, sizeof(old_pw_buf));
        cmdline_secure_clear(new_pw_buf, sizeof(new_pw_buf));
        return -1;
    }

    ret = afp_sl_changepw(&url, old_pw_buf, new_pw_buf, &status);
    cmdline_secure_clear(old_pw_buf, sizeof(old_pw_buf));
    cmdline_secure_clear(new_pw_buf, sizeof(new_pw_buf));

    if (ret != 0) {
        switch (status) {
        case AFP_SL_PASSWORD_CHANGE_STATUS_ACCESS_DENIED:
            printf("Password change failed: access denied.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_INCORRECT_OLD_PASSWORD:
            printf("Password change failed: incorrect old password.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_UNSUPPORTED_AUTHENTICATION:
            printf("Password change failed: not supported by the current "
                   "authentication method.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_UNCHANGED:
            printf("Password change failed: new password must be different "
                   "from old password.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_TOO_SHORT:
            printf("Password change failed: new password is too short.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_EXPIRED:
            printf("Password change failed: password has expired.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_POLICY_VIOLATION:
            printf("Password change failed: new password does not meet "
                   "the server's password policy.\n");
            break;

        case AFP_SL_PASSWORD_CHANGE_STATUS_INVALID_PARAMETER:
            printf("Password change failed: invalid parameter.\n");
            break;

        default:
            printf("Password change failed with unknown error.\n");
            break;
        }

        return -1;
    }

    printf("Password changed successfully.\n");
    return 0;
}

int com_dir(char *arg)
{
    if (!arg) {
        arg = "";
    }

    struct afpc_file_info *filebase = NULL;

    struct afpc_file_info *screenbase = NULL;
    unsigned int numfiles = 0;
    unsigned int fetchedfiles = 0;
    unsigned int shownfiles = 0;
    unsigned int batch_index = 0;
    int eod = 0;
    int ret = -1;
    int stop_listing = 0;
    char *path = NULL;
    char *dir_path = NULL;

    if (!vol_id) {
        if (connected) {
            pick_volume();
            return 0;
        }

        printf("You're not connected to a server\n");
        goto out;
    }

    /* If an argument is provided, use it; otherwise use current directory */
    if (arg[0] != '\0') {
        if (escape_paths_alloc(&path, NULL, arg)) {
            printf("Invalid path\n");
            goto out;
        }

        /* Handle "." as the current directory */
        if (strcmp(path, ".") == 0) {
            dir_path = duplicate_remote_path(current_directory());
        } else {
            dir_path = get_server_path_alloc(path);
        }
    } else {
        dir_path = duplicate_remote_path(current_directory());
    }

    if (!dir_path) {
        printf("Path too long\n");
        goto out;
    }

    while (!stop_listing) {
        unsigned int screen_entries = directory_entries_per_screen();
        unsigned int screen_count = 0;
        screenbase = malloc((size_t)screen_entries * sizeof(*screenbase));

        if (!screenbase) {
            printf("Out of memory\n");
            ret = -1;
            goto out;
        }

        while (screen_count < screen_entries) {
            if (batch_index >= numfiles) {
                free(filebase);
                filebase = NULL;
                batch_index = 0;
                numfiles = 0;

                if (eod) {
                    break;
                }

                if (fetchedfiles > INT_MAX) {
                    printf("Too many directory entries\n");
                    ret = -1;
                    goto out;
                }

                ret = afp_sl_readdir(&vol_id, dir_path, NULL,
                                     (int)fetchedfiles, DIRECTORY_PAGE_SIZE,
                                     &numfiles, &filebase, &eod);

                if (ret != 0 && is_recoverable_session_error(ret)
                        && recover_session(1, 1) == 0) {
                    if (filebase) {
                        free(filebase);
                        filebase = NULL;
                    }

                    numfiles = 0;
                    ret = afp_sl_readdir(&vol_id, dir_path, NULL,
                                         (int)fetchedfiles,
                                         DIRECTORY_PAGE_SIZE, &numfiles,
                                         &filebase, &eod);
                }

                if (ret != 0) {
                    printf("Could not read directory\n");
                    goto out;
                }

                if (numfiles == 0) {
                    break;
                }

                if (UINT_MAX - fetchedfiles < numfiles) {
                    printf("Too many directory entries\n");
                    ret = -1;
                    goto out;
                }

                fetchedfiles += numfiles;
            }

            screenbase[screen_count++] = filebase[batch_index++];
        }

        if (screen_count == 0) {
            ret = 0;
            goto out;
        }

        /* Calculate max width for file size column in this screen page. */
        int max_width = 0;

        for (unsigned int i = 0; i < screen_count; i++) {
            char size_str[32];
            int width = snprintf(size_str, sizeof(size_str), "%lld",
                                 screenbase[i].size);

            if (width > max_width) {
                max_width = width;
            }
        }

        for (unsigned int i = 0; i < screen_count; i++) {
            print_file_details_basic(&screenbase[i], max_width);
        }

        if (UINT_MAX - shownfiles < screen_count) {
            printf("Too many directory entries\n");
            ret = -1;
            goto out;
        }

        shownfiles += screen_count;
        free(screenbase);
        screenbase = NULL;

        if (batch_index < numfiles || !eod) {
            enum directory_prompt_result prompt_ret =
                prompt_next_directory_page(shownfiles);

            if (prompt_ret == DIRECTORY_PROMPT_ERROR) {
                printf("Could not read prompt input\n");
                ret = -1;
                goto out;
            }

            if (prompt_ret == DIRECTORY_PROMPT_QUIT) {
                stop_listing = 1;
            }
        }
    }

    ret = 0;
out:

    if (screenbase) {
        free(screenbase);
    }

    if (filebase) {
        free(filebase);
    }

    free(path);
    free(dir_path);
    return ret;
}

int com_touch(char *arg)
{
    char *filename = NULL;
    char *server_fullname = NULL;
    struct utimbuf times;
    int ret = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&filename, NULL, arg)) {
        printf("expecting format: touch <filename>\n");
        goto out;
    }

    server_fullname = get_server_path_alloc(filename);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto out;
    }

    ret = afp_sl_creat(&vol_id, server_fullname, NULL, 0644);

    if (ret == 0) {
        goto out;
    } else if (ret == -EEXIST) {
        time_t now = time(NULL);
        times.actime = now;
        times.modtime = now;
        ret = afp_sl_utime(&vol_id, server_fullname, NULL, &times);

        if (ret != 0) {
            printf("Could not update timestamp for %s (result=%d)\n", filename, ret);
            goto out;
        }

        goto out;
    }

    printf("Could not create file %s (result=%d)\n", filename, ret);
out:
    free(filename);
    free(server_fullname);
    return ret == 0 ? 0 : -1;
}

static int chmod_remote_tree(const char *server_path, mode_t mode)
{
    struct afpc_file_info *entries = NULL;
    unsigned int count = 0;
    int ret = 0;

    if (remote_readdir_all(server_path, &entries, &count) != 0) {
        printf("Could not read directory %s\n", server_path);
        return -1;
    }

    for (unsigned int i = 0; i < count; i++) {
        const struct afpc_file_info *entry = &entries[i];
        char *child;

        if (strcmp(entry->name, ".") == 0 || strcmp(entry->name, "..") == 0) {
            continue;
        }

        child = join_remote_path(server_path, entry->name);

        if (!child) {
            char display_server_path[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            char display_name[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Path too long: %s/%s\n",
                   display_text(server_path, display_server_path,
                                sizeof(display_server_path)),
                   display_text(entry->name, display_name, sizeof(display_name)));
            ret = -1;
            continue;
        }

        if (S_ISLNK(entry->unixprivs.permissions)) {
            char display_child[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Symlinks are not supported: %s\n",
                   display_text(child, display_child, sizeof(display_child)));
            ret = -1;
        } else if (S_ISDIR(entry->unixprivs.permissions)
                   && chmod_remote_tree(child, mode) < 0) {
            ret = -1;
        } else if (!S_ISDIR(entry->unixprivs.permissions)
                   && afp_sl_chmod(&vol_id, child, NULL, mode)
                   != 0) {
            char display_child[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Could not chmod %s\n",
                   display_text(child, display_child, sizeof(display_child)));
            ret = -1;
        }

        free(child);
    }

    free(entries);

    if (afp_sl_chmod(&vol_id, server_path, NULL, mode)
            != 0) {
        char display_server_path[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not chmod %s\n",
               display_text(server_path, display_server_path,
                            sizeof(display_server_path)));
        ret = -1;
    }

    return ret;
}

int com_chmod(char *arg)
{
    char *mode_str = NULL;
    char *filename = NULL;
    char *server_fullname = NULL;
    mode_t mode;
    char *endptr;
    int ret = -1;
    int recursive = command_recursive_option(&arg);

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&mode_str, &filename, arg)) {
        printf("expecting format: chmod [-r] <mode> <filename>\n");
        goto out;
    }

    mode = (mode_t)strtol(mode_str, &endptr, 8);

    if (*endptr != '\0') {
        printf("Invalid mode: %s\n", mode_str);
        goto out;
    }

    server_fullname = get_server_path_alloc(filename);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto out;
    }

    if (recursive) {
        struct stat st;

        if (afp_sl_stat(&vol_id, server_fullname, NULL, &st)
                != 0) {
            char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("File not found: %s\n",
                   display_text(filename, display_filename,
                                sizeof(display_filename)));
            goto out;
        }

        if (S_ISDIR(st.st_mode)) {
            ret = chmod_remote_tree(server_fullname, mode);
            goto out;
        }
    }

    ret = afp_sl_chmod(&vol_id, server_fullname, NULL, mode);

    if (ret != 0) {
        if (ret == -EACCES) {
            char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Permission denied changing mode for %s\n",
                   display_text(filename, display_filename,
                                sizeof(display_filename)));
        } else if (ret == -ENOENT) {
            char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("File not found: %s\n",
                   display_text(filename, display_filename,
                                sizeof(display_filename)));
        } else {
            char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Could not chmod %s (result=%d)\n",
                   display_text(filename, display_filename,
                                sizeof(display_filename)), ret);
        }

        goto out;
    }

out:
    free(mode_str);
    free(filename);
    free(server_fullname);
    return ret == 0 ? 0 : -1;
}

/*!
 * @brief Open a file after its create, removing one the create made on failure
 *
 * An open without an answer may still open the file, which then stays, as
 * does one that a deny conflict refuses: another client holds it open.
 *
 * @param[in]  path      path of the file on the volume
 * @param[in]  created   whether the caller's create made the file
 * @param[in]  truncate  whether to empty a file the create found
 * @param[out] fileid    receives the handle
 * @returns 0, or afp_sl_open()'s negative errno
 */
static int open_created_file(const char *path, int created, int truncate,
                             unsigned int *fileid)
{
    int ret = afp_sl_open(&vol_id, path, NULL, fileid,
                          O_RDWR | (truncate && !created ? O_TRUNC : 0));

    if (ret != 0 && created && ret != -ETIMEDOUT && ret != -EBUSY) {
        afp_sl_unlink(&vol_id, path, NULL);
    }

    return ret;
}

/*!
 * @brief Upload a local file to its path on the volume
 *
 * A file at the path is overwritten and ends where a transfer that succeeds
 * does; a failed one leaves what it wrote. Metadata follows the transfer mode.
 *
 * @param[in]  local_filename     path of the local file
 * @param[in]  server_fullname    path of the file on the volume
 * @param[out] bytes_transferred  bytes written, or NULL
 * @returns 0, or a negative value after printing why
 */
static int upload_file(const char *local_filename, const char *server_fullname,
                       unsigned long long *bytes_transferred)
{
    int localfd = -1;
    unsigned int fileid = 0;
    struct stat localstat;
    unsigned long long offset = 0;
    unsigned long long total_written = 0;
#define PUT_BUFSIZE 102400
    char buf[PUT_BUFSIZE];
    ssize_t amount_read;
    int ret = -1;
    struct timeval starttv, endtv;
    int file_opened = 0;
    int created;
    /* A FIFO's open would wait for a writer before the check below refuses
     * it; a leased file refuses the nonblocking open, so it opens blocking. */
    localfd = open(local_filename, O_RDONLY | O_NONBLOCK);

    if (localfd < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        localfd = open(local_filename, O_RDONLY);
    }

    if (localfd < 0) {
        printf("Could not open local file \"%s\"\n",
               local_display(local_filename));
        perror("open");
        goto out;
    }

    if (fstat(localfd, &localstat) != 0) {
        printf("Could not get attributes for local file \"%s\"\n",
               local_display(local_filename));
        perror("fstat");
        goto out;
    }

    if (!S_ISREG(localstat.st_mode)) {
        printf("Not a regular file: %s\n", local_display(local_filename));
        goto out;
    }

    /* A read of a locked range waits, as it would after a blocking open. */
    (void) fcntl(localfd, F_SETFL, 0);

    if (verbose_mode) {
        printf("    Uploading file %s to %s\n", local_display(local_filename),
               remote_display(server_fullname));
    }

    gettimeofday(&starttv, NULL);
    /* The open writes whatever the local file's mode, which the metadata
     * copy then gives the file, unless -M none. */
    ret = afp_sl_creat(&vol_id, server_fullname, NULL,
                       (localstat.st_mode & 0777) | S_IRUSR | S_IWUSR);
    created = ret == 0;

    /* A directory the session may not create in can still hold a file at
     * the path that it may write. */
    if (ret != 0 && ret != -EEXIST && ret != -EACCES) {
        printf("Could not create remote file \"%s\" (result=%d)\n",
               remote_display(server_fullname), ret);
        goto out;
    }

    if (ret == -EEXIST && verbose_mode) {
        printf("    File exists, overwriting...\n");
    }

    ret = open_created_file(server_fullname, created, 0, &fileid);

    if (ret) {
        if (ret == -EACCES) {
            printf("Permission denied opening file \"%s\"\n",
                   remote_display(server_fullname));
        } else if (ret == -ENOENT) {
            printf("Permission denied creating file \"%s\"\n",
                   remote_display(server_fullname));
        } else {
            printf("Could not open remote file for writing (result=%d)\n", ret);
        }

        goto out;
    }

    file_opened = 1;

    while ((amount_read = read(localfd, buf, PUT_BUFSIZE)) > 0) {
        unsigned int written = 0;
        int api_ret = afp_sl_write(&vol_id, fileid, 0, offset, amount_read, &written,
                                   buf);

        if (api_ret || written != (unsigned int)amount_read) {
            printf("Write error at offset %llu (wrote %u of %zd bytes)\n",
                   offset, written, amount_read);
            ret = -1;
            goto out;
        }

        offset += written;
        total_written += written;
    }

    if (amount_read < 0) {
        printf("Error reading local file\n");
        perror("read");
        ret = -1;
        goto out;
    }

    ret = afp_sl_close(&vol_id, fileid);
    file_opened = 0;
    fileid = 0;

    if (ret != 0) {
        printf("Could not close remote file \"%s\" (result=%d)\n",
               remote_display(server_fullname), ret);
        goto out;
    }

    /* A found file keeps its bytes through the transfer, which a local file
     * that is that file still reads. */
    if (!created) {
        ret = afp_sl_truncate(&vol_id, server_fullname, NULL, total_written);

        if (ret != 0) {
            printf("Could not truncate remote file \"%s\" (result=%d)\n",
                   remote_display(server_fullname), ret);
            goto out;
        }
    }

    ret = copy_local_metadata_to_remote(local_filename, server_fullname,
                                        &localstat);

    if (ret < 0) {
        printf("Could not preserve metadata for \"%s\" (error=%d)\n",
               local_display(local_filename), ret);
        goto out;
    }

    gettimeofday(&endtv, NULL);

    if (verbose_mode) {
        unsigned long long elapsed_usec =
            (endtv.tv_sec - starttv.tv_sec) * 1000000ULL +
            (endtv.tv_usec - starttv.tv_usec);
        double elapsed_sec = elapsed_usec / 1000000.0;
        double rate_mbps = 0.0;

        if (elapsed_sec > 0.0) {
            rate_mbps = (total_written * 8.0) / (elapsed_sec * 1000000.0);
        }

        printf("    Transferred %llu bytes in %.2f seconds (%.2f Mbps)\n",
               total_written, elapsed_sec, rate_mbps);
    }

    if (bytes_transferred) {
        *bytes_transferred = total_written;
    }

    ret = 0;
out:

    if (file_opened && fileid) {
        afp_sl_close(&vol_id, fileid);
    }

    if (localfd >= 0) {
        close(localfd);
    }

    return ret;
}

/*!
 * @brief Make a remote directory, or take the directory at its path
 *
 * One it makes gives its owner full access until the metadata copy, unless
 * -M none, gives it the mode.
 *
 * @param[in] path  path of the directory on the volume
 * @param[in] mode  the mode the copy is to give it
 * @returns 0, or -1 after printing why
 */
static int make_remote_directory(const char *path, mode_t mode)
{
    struct stat st;
    int stat_ret = 0;
    int ret = afp_sl_mkdir(&vol_id, path, NULL, (mode & 0777) | S_IRWXU);

    if (ret == -EEXIST) {
        stat_ret = afp_sl_stat(&vol_id, path, NULL, &st);

        if (stat_ret == 0 && S_ISDIR(st.st_mode)) {
            return 0;
        }

        printf("Remote path %s: %s\n", remote_display(path),
               stat_ret != 0 ? "exists and cannot be read"
               : "exists and is not a directory");
        return -1;
    }

    if (ret != 0) {
        printf("Failed to create remote directory %s (error: %d)\n",
               remote_display(path), ret);
        return -1;
    }

    return 0;
}

/*!
 * @brief Upload a local directory tree to its path on the volume
 *
 * A directory it creates gives its owner full access until the metadata
 * copy, unless -M none, gives it the local mode; a file there fails it.
 *
 * @param[in]  local_dirname       path of the local directory
 * @param[in]  server_parent_path  path of the directory on the volume
 * @param[out] total_bytes         bytes written, or NULL
 * @returns 0, or -1 after printing why
 */
static int upload_directory(const char *local_dirname,
                            const char *server_parent_path,
                            unsigned long long *total_bytes)
{
    DIR *dir;
    const struct dirent *entry;
    struct stat st;
    struct stat dir_stat;
    int ret = 0;
    unsigned long long bytes = 0;

    if (total_bytes) {
        *total_bytes = 0;
    }

    if (lstat(local_dirname, &dir_stat) != 0) {
        perror("lstat");
        return -1;
    }

    if (S_ISLNK(dir_stat.st_mode)) {
        printf("Symlinks are not supported: %s\n",
               local_display(local_dirname));
        return -1;
    }

    if (make_remote_directory(server_parent_path, dir_stat.st_mode) < 0) {
        return -1;
    }

    dir = opendir(local_dirname);

    if (!dir) {
        perror("opendir");
        return -1;
    }

    for (;;) {
        /* readdir(3) ends a listing and fails alike, but for errno. */
        errno = 0;
        entry = readdir(dir);

        if (!entry) {
            break;
        }

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (metadata_sidecar_entry(entry->d_name)) {
            continue;
        }

        char *local_path = join_local_path(local_dirname, entry->d_name);
        char *server_path = join_remote_path(server_parent_path, entry->d_name);

        if (!local_path || !server_path) {
            printf("Path too long: %s\n", local_display(entry->d_name));
            free(local_path);
            free(server_path);
            ret = -1;
            continue;
        }

        if (lstat(local_path, &st) != 0) {
            perror("lstat");
            free(local_path);
            free(server_path);
            ret = -1;
            continue;
        }

        if (S_ISLNK(st.st_mode)) {
            printf("Symlinks are not supported: %s\n",
                   local_display(local_path));
            free(local_path);
            free(server_path);
            ret = -1;
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            unsigned long long subdir_bytes = 0;

            if (upload_directory(local_path, server_path, &subdir_bytes) < 0) {
                ret = -1;
            } else {
                bytes += subdir_bytes;
            }
        } else if (S_ISREG(st.st_mode)) {
            unsigned long long file_bytes = 0;

            if (upload_file(local_path, server_path, &file_bytes) < 0) {
                ret = -1;
            } else {
                bytes += file_bytes;
            }
        } else {
            printf("Not a regular file: %s\n", local_display(local_path));
            ret = -1;
        }

        free(local_path);
        free(server_path);
    }

    if (errno != 0) {
        perror("readdir");
        ret = -1;
    }

    closedir(dir);

    if (copy_local_metadata_to_remote(local_dirname, server_parent_path,
                                      &dir_stat) < 0) {
        printf("Could not preserve directory metadata for %s\n",
               local_display(local_dirname));
        ret = -1;
    }

    if (total_bytes) {
        *total_bytes = bytes;
    }

    return ret;
}

int com_put(char *arg)
{
    char *local_filename = NULL;
    char *server_fullname = NULL;
    const char *basename_ptr;
    struct stat st;
    int recursive = command_recursive_option(&arg);
    unsigned long long bytes_transferred = 0;
    int ret = -1;
    metadata_warning_emitted = 0;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto error;
    }

    if (escape_paths_alloc(&local_filename, NULL, arg)) {
        printf("expecting format: put [-r] <filename>\n");
        goto error;
    }

    if (lstat(local_filename, &st) != 0) {
        perror("lstat");
        goto error;
    }

    if (S_ISLNK(st.st_mode)) {
        char display_local[PATH_MAX * 4];
        printf("Symlinks are not supported: %s\n",
               display_text(local_filename, display_local, sizeof(display_local)));
        goto error;
    }

    basename_ptr = basename(local_filename);
    server_fullname = get_server_path_alloc(basename_ptr);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto error;
    }

    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            ret = upload_directory(local_filename, server_fullname, &bytes_transferred);
            goto out;
        } else {
            char display_local[PATH_MAX * 4];
            printf("%s is a directory (use put -r to upload recursively)\n",
                   display_text(local_filename, display_local,
                                sizeof(display_local)));
            goto error;
        }
    }

    ret = upload_file(local_filename, server_fullname, &bytes_transferred);
out:

    if (bytes_transferred > 0) {
        printf("Transfer complete. %llu bytes sent.\n", bytes_transferred);
    }

error:
    free(local_filename);
    free(server_fullname);
    return ret;
}

static int retrieve_file(const char *arg, int fd, struct stat *stat,
                         unsigned long long *amount_written)
{
    unsigned int fileid = 0;
    int file_opened = 0;
    char *path = NULL;
    unsigned long long offset = 0;
#define BUF_SIZE 102400
    unsigned int size = BUF_SIZE;
    char buf[BUF_SIZE];
    unsigned int received, eof = 0;
    unsigned long long total = 0;
    struct timeval starttv, endtv;
    int ret = -1;
    *amount_written = 0;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    path = get_server_path_alloc(arg);

    if (!path) {
        printf("Invalid path\n");
        goto out;
    }

    gettimeofday(&starttv, NULL);

    if (afp_sl_stat(&vol_id, path, NULL, stat)) {
        printf("Could not get file attributes for file %s\n", path);
        goto out;
    }

    if (afp_sl_open(&vol_id, path, NULL, &fileid, O_RDONLY)) {
        printf("Could not open %s on server\n", arg);
        goto out;
    }

    file_opened = 1;

    /* Read file in chunks */
    while (!eof) {
        memset(buf, 0, BUF_SIZE);
        int api_ret = afp_sl_read(&vol_id, fileid, 0, offset, size, &received, &eof,
                                  buf);

        if (api_ret) {
            printf("Error reading file\n");
            ret = -1;
            goto out;
        }

        if (received == 0) {
            break;
        }

        if (write_all_fd(fd, buf, received) < 0) {
            printf("Error writing local file\n");
            ret = -1;
            goto out;
        }

        total += received;
        offset += received;
    }

    /* A server can return a short kFPNoErr response.  Do not present the
     * resulting partial local file as a successful download: the remote
     * catalog size captured above is the expected data-fork length. */
    if (stat->st_size < 0 || total != (unsigned long long)stat->st_size) {
        fprintf(stderr, "Incomplete download of %s: received %llu of %lld bytes\n",
                path, total, (long long)stat->st_size);
        ret = -EIO;
        goto out;
    }

    if (verbose_mode) {
        gettimeofday(&endtv, NULL);
        printdiff(&starttv, &endtv, &total);
    }

    *amount_written = total;
    ret = 0;
out:

    /* Do not close fd here, caller owns it */
    if (file_opened && fileid) {
        afp_sl_close(&vol_id, fileid);
    }

    free(path);
    return ret;
}

static int download_directory(const char *server_path, const char *local_path,
                              unsigned long long *total_bytes)
{
    struct afpc_file_info *filebase = NULL;
    unsigned int numfiles = 0;
    int ret = 0;
    struct stat st;
    struct stat dir_stat;
    unsigned long long bytes = 0;

    if (afp_sl_stat(&vol_id, server_path, NULL, &dir_stat) != 0) {
        char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not stat directory %s\n",
               display_text(server_path, display_remote, sizeof(display_remote)));
        return -1;
    }

    if (mkdir(local_path, dir_stat.st_mode & 0777) < 0 && errno != EEXIST) {
        perror("mkdir");

        if (total_bytes) {
            *total_bytes = 0;
        }

        return -1;
    }

    if (remote_readdir_all(server_path, &filebase, &numfiles) != 0) {
        char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not read directory %s\n",
               display_text(server_path, display_remote, sizeof(display_remote)));

        if (total_bytes) {
            *total_bytes = 0;
        }

        return -1;
    }

    for (unsigned int i = 0; i < numfiles; i++) {
        const struct afpc_file_info *p = &filebase[i];

        if (strcmp(p->name, ".") == 0 || strcmp(p->name, "..") == 0) {
            continue;
        }

        char *new_server_path = join_remote_path(server_path, p->name);
        char *new_local_path = join_local_path(local_path, p->name);

        if (!new_server_path) {
            char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            char display_name[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Path too long: %s/%s\n",
                   display_text(server_path, display_remote,
                                sizeof(display_remote)),
                   display_text(p->name, display_name, sizeof(display_name)));
            free(new_local_path);
            ret = -1;
            continue;
        }

        if (!new_local_path) {
            char display_local[PATH_MAX * 4];
            char display_name[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Local path too long: %s/%s\n",
                   display_text(local_path, display_local, sizeof(display_local)),
                   display_text(p->name, display_name, sizeof(display_name)));
            free(new_server_path);
            ret = -1;
            continue;
        }

        if (S_ISDIR(p->unixprivs.permissions)) {
            unsigned long long subdir_bytes = 0;

            if (download_directory(new_server_path, new_local_path, &subdir_bytes) < 0) {
                ret = -1;
            } else {
                bytes += subdir_bytes;
            }
        } else if (S_ISLNK(p->unixprivs.permissions)) {
            char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("Symlinks are not supported: %s\n",
                   display_text(new_server_path, display_remote,
                                sizeof(display_remote)));
            ret = -1;
        } else {
            int fd = open(new_local_path, O_CREAT | O_TRUNC | O_RDWR, 0644);

            if (fd < 0) {
                perror("open");
                free(new_server_path);
                free(new_local_path);
                ret = -1;
                continue;
            }

            /* Construct a stat struct for retrieve_file */
            memset(&st, 0, sizeof(st));
            st.st_mode = p->unixprivs.permissions;
            st.st_size = p->size;
            st.st_uid = p->unixprivs.uid;
            st.st_gid = p->unixprivs.gid;
            st.st_mtime = p->modification_date;
            unsigned long long amount = 0;

            if (verbose_mode) {
                char display_name[AFPC_MAX_UTF8_PATH_STORAGE * 4];
                printf("    Downloading file %s\n",
                       display_text(p->name, display_name, sizeof(display_name)));
            }

            if (retrieve_file(new_server_path, fd, &st, &amount) < 0) {
                ret = -1;
            } else {
                bytes += amount;
            }

            close(fd);

            if (copy_remote_metadata_to_local(new_server_path, new_local_path,
                                              &st) < 0) {
                char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
                printf("Could not preserve metadata for %s\n",
                       display_text(new_server_path, display_remote,
                                    sizeof(display_remote)));
                ret = -1;
            }
        }

        free(new_server_path);
        free(new_local_path);
    }

    if (filebase) {
        free(filebase);
    }

    if (copy_remote_metadata_to_local(server_path, local_path, &dir_stat) < 0) {
        char display_remote[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not preserve directory metadata for %s\n",
               display_text(server_path, display_remote, sizeof(display_remote)));
        ret = -1;
    }

    if (total_bytes) {
        *total_bytes = bytes;
    }

    return ret;
}

static int com_get_file(char *arg, unsigned long long *total)
{
    int fd;
    struct stat stat;
    const char *localfilename;
    char *filename = NULL;
    char *getattr_path = NULL;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto error;
    }

    if (escape_paths_alloc(&filename, NULL, arg)) {
        printf("expecting format: get <filename>\n");
        goto error;
    }

    localfilename = basename(filename);

    if (verbose_mode) {
        char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("    Downloading file %s\n",
               display_text(filename, display_filename, sizeof(display_filename)));
    }

    getattr_path = get_server_path_alloc(filename);

    if (!getattr_path) {
        printf("Invalid path\n");
        goto error;
    }

    if (afp_sl_stat(&vol_id, getattr_path, NULL, &stat)) {
        char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not get attributes for file \"%s\"\n",
               display_text(filename, display_filename, sizeof(display_filename)));
        goto error;
    }

    fd = open(localfilename, O_CREAT | O_TRUNC | O_RDWR, stat.st_mode);

    if (fd < 0) {
        char display_local[PATH_MAX * 4];
        printf("Failed to open \"%s\" for writing\n",
               display_text(localfilename, display_local, sizeof(display_local)));
        perror("Opening local file");
        goto error;
    }

    if (fchmod(fd, stat.st_mode) < 0) {
        perror("Setting file mode");
        /* Non-fatal error, continue */
    }

    if (retrieve_file(filename, fd, &stat, total) < 0) {
        close(fd);
        goto error;
    }

    close(fd);

    if (copy_remote_metadata_to_local(getattr_path, localfilename, &stat) < 0) {
        char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Could not preserve metadata for %s\n",
               display_text(filename, display_filename, sizeof(display_filename)));
        goto error;
    }

    free(filename);
    free(getattr_path);
    return 0;
error:
    free(filename);
    free(getattr_path);
    return -1;
}

int com_get(char *arg)
{
    unsigned long long amount_written = 0;
    char *filename = NULL;
    char *server_path = NULL;
    struct stat st;
    int recursive = command_recursive_option(&arg);
    int ret = -1;
    metadata_warning_emitted = 0;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto error;
    }

    if (escape_paths_alloc(&filename, NULL, arg)) {
        printf("expecting format: get [-r] <filename>\n");
        goto error;
    }

    server_path = get_server_path_alloc(filename);

    if (!server_path) {
        printf("Invalid path\n");
        goto error;
    }

    if (afp_sl_stat(&vol_id, server_path, NULL, &st) != 0) {
        char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("File not found: %s\n",
               display_text(filename, display_filename, sizeof(display_filename)));
        goto error;
    }

    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            const char *local_name = basename(filename);
            ret = download_directory(server_path, local_name, &amount_written);
            goto out;
        } else {
            char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
            printf("%s is a directory (use get -r to download recursively)\n",
                   display_text(filename, display_filename,
                                sizeof(display_filename)));
            goto error;
        }
    }

    if (S_ISLNK(st.st_mode)) {
        char display_filename[AFPC_MAX_UTF8_PATH_STORAGE * 4];
        printf("Symlinks are not supported: %s\n",
               display_text(filename, display_filename, sizeof(display_filename)));
        goto error;
    }

    ret = com_get_file(arg, &amount_written);
out:

    if (amount_written > 0) {
        printf("Transfer complete. %llu bytes received.\n", amount_written);
    }

error:
    free(filename);
    free(server_path);
    return ret;
}


int com_view(char *arg)
{
    unsigned long long amount_written;
    char *filename = NULL;
    struct stat stat;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto error;
    }

    if (escape_paths_alloc(&filename, NULL, arg)) {
        printf("expecting format: cat <filename>\n");
        goto error;
    }

    retrieve_file(filename, fileno(stdout), &stat, &amount_written);
    printf("\n");
    free(filename);
    return 0;
error:
    free(filename);
    return -1;
}

int com_rename(char *arg)
{
    char *oldpath = NULL;
    char *newpath = NULL;
    char *server_oldpath = NULL;
    char *server_newpath = NULL;
    int ret = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&oldpath, &newpath, arg)) {
        printf("expecting format: mv <oldname> <newname>\n");
        goto out;
    }

    server_oldpath = get_server_path_alloc(oldpath);

    if (!server_oldpath) {
        printf("Invalid old path\n");
        goto out;
    }

    server_newpath = get_server_path_alloc(newpath);

    if (!server_newpath) {
        printf("Invalid new path\n");
        goto out;
    }

    ret = afp_sl_rename(&vol_id, server_oldpath, server_newpath, NULL);

    if (ret != 0) {
        printf("Failed to move %s to %s (error: %d)\n",
               server_oldpath, server_newpath, ret);
        goto out;
    }

out:
    free(oldpath);
    free(newpath);
    free(server_oldpath);
    free(server_newpath);
    return ret == 0 ? 0 : -1;
}

static void free_command_words(char **words, int count)
{
    if (!words) {
        return;
    }

    for (int i = 0; i < count; i++) {
        free(words[i]);
    }

    free(words);
}

static int parse_command_words_alloc(const char *input, char ***words,
                                     int max_words)
{
    int count = 0;
    const char *p = input;

    if (!input || !words || max_words <= 0) {
        return -EINVAL;
    }

    *words = calloc((size_t)max_words, sizeof(**words));

    if (!*words) {
        return -ENOMEM;
    }

    while (*p) {
        int quoted = 0;
        size_t length = 0;
        size_t remaining;

        while (isspace((unsigned char) * p)) {
            p++;
        }

        if (!*p) {
            break;
        }

        if (count == max_words) {
            goto too_many;
        }

        /* `p` may include additional operands after this word.  Its length
         * is therefore not a limit for the word currently being parsed. */
        remaining = strlen(p);

        if (remaining == SIZE_MAX) {
            goto too_long;
        }

        (*words)[count] = malloc(remaining + 1U);

        if (!(*words)[count]) {
            goto no_memory;
        }

        while (*p && (quoted || !isspace((unsigned char) * p))) {
            if (*p == '"') {
                quoted = !quoted;
                p++;
                continue;
            }

            if (*p == '\\' && p[1] != '\0') {
                p++;
            }

            (*words)[count][length++] = *p++;
        }

        if (quoted) {
            goto invalid;
        }

        (*words)[count][length] = '\0';
        count++;
    }

    return count;
too_many:
    free_command_words(*words, count);
    *words = NULL;
    return -E2BIG;
too_long:
    free_command_words(*words, count);
    *words = NULL;
    return -ENAMETOOLONG;
no_memory:
    free_command_words(*words, count + 1);
    *words = NULL;
    return -ENOMEM;
invalid:
    free_command_words(*words, count + 1);
    *words = NULL;
    return -EINVAL;
}

static int write_all_fd(int fd, const void *data, size_t size)
{
    const unsigned char *p = data;
    size_t written = 0;

    while (written < size) {
        ssize_t amount = write(fd, p + written, size - written);

        if (amount < 0) {
            return -errno;
        }

        if (amount == 0) {
            return -EIO;
        }

        written += (size_t)amount;
    }

    return 0;
}

static int read_binary_file(const char *path, void **data, size_t *size,
                            size_t maximum)
{
    struct stat st;
    int fd = open(path, O_RDONLY);
    int ret = 0;

    if (fd < 0) {
        return -errno;
    }

    if (fstat(fd, &st) < 0) {
        ret = -errno;
        goto out;
    }

    if (!S_ISREG(st.st_mode) || st.st_size < 0
            || (uintmax_t)st.st_size > maximum) {
        ret = -EFBIG;
        goto out;
    }

    *size = (size_t)st.st_size;
    *data = malloc(*size ? *size : 1);

    if (!*data) {
        ret = -ENOMEM;
        goto out;
    }

    size_t offset = 0;

    while (offset < *size) {
        ssize_t amount = read(fd, (unsigned char *)*data + offset, *size - offset);

        if (amount < 0) {
            ret = -errno;
            free(*data);
            *data = NULL;
            goto out;
        }

        if (amount == 0) {
            ret = -EIO;
            free(*data);
            *data = NULL;
            goto out;
        }

        offset += (size_t)amount;
    }

out:
    close(fd);
    return ret;
}

static int write_binary_file(const char *path, const void *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, METADATA_OUTPUT_MODE);
    int ret;

    if (fd < 0) {
        return -errno;
    }

    ret = write_all_fd(fd, data, size);

    if (close(fd) < 0 && ret == 0) {
        ret = -errno;
    }

    return ret;
}

static void print_bounded_hex(const void *data, size_t shown, size_t total)
{
    const unsigned char *bytes = data;

    for (size_t i = 0; i < shown; i++) {
        printf("%02x%s", bytes[i], (i + 1) % 16 == 0 ? "\n" : " ");
    }

    if (shown % 16 != 0) {
        printf("\n");
    }

    if (shown < total) {
        printf("... (%zu of %zu bytes shown)\n", shown, total);
    } else {
        printf("%zu bytes\n", total);
    }
}

static int metadata_command_error(const char *operation, int ret)
{
    if (ret < 0) {
        printf("%s failed: %s (%d)\n", operation, strerror(-ret), ret);
    } else {
        printf("%s failed (result=%d)\n", operation, ret);
    }

    return -1;
}

static int parse_finder_code(const char *text, uint32_t *code)
{
    const char *hex = text;
    uint32_t value = 0;

    if (!text || !code) {
        return -EINVAL;
    }

    if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        hex += 2;
    }

    if (strlen(hex) == 8) {
        for (size_t i = 0; i < 8; i++) {
            unsigned char ch = (unsigned char)hex[i];
            unsigned int digit;

            if (ch >= '0' && ch <= '9') {
                digit = ch - '0';
            } else if (ch >= 'a' && ch <= 'f') {
                digit = ch - 'a' + 10U;
            } else if (ch >= 'A' && ch <= 'F') {
                digit = ch - 'A' + 10U;
            } else {
                digit = 16U;
            }

            if (digit > 15U) {
                value = 0;
                break;
            }

            value = (value << 4) | digit;
        }

        if (value || strcmp(hex, "00000000") == 0) {
            *code = value;
            return 0;
        }
    }

    if (strlen(text) != 4) {
        return -EINVAL;
    }

    *code = ((uint32_t)(unsigned char)text[0] << 24)
            | ((uint32_t)(unsigned char)text[1] << 16)
            | ((uint32_t)(unsigned char)text[2] << 8)
            | (uint32_t)(unsigned char)text[3];
    return 0;
}

static void format_finder_code(uint32_t code, char *text, size_t text_size)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char bytes[4] = {
        (unsigned char)(code >> 24), (unsigned char)(code >> 16),
        (unsigned char)(code >> 8), (unsigned char)code,
    };
    size_t pos = 0;

    if (!text || text_size == 0) {
        return;
    }

    for (size_t i = 0; i < sizeof(bytes) && pos + 1 < text_size; i++) {
        unsigned char ch = bytes[i];

        if (ch >= 0x20 && ch <= 0x7e && ch != '\\' && ch != '\'') {
            text[pos++] = (char)ch;
        } else if (pos + 4 < text_size) {
            text[pos++] = '\\';
            text[pos++] = 'x';
            text[pos++] = hex[ch >> 4];
            text[pos++] = hex[ch & 0xf];
        } else {
            break;
        }
    }

    text[pos] = '\0';
}

static int parse_decimal_u16(const char *text, uint16_t *value)
{
    char *end;
    unsigned long parsed;

    if (!text || !*text || !value || text[0] == '-') {
        return -EINVAL;
    }

    errno = 0;
    parsed = strtoul(text, &end, 10);

    if (errno || *end != '\0' || parsed > UINT16_MAX) {
        return -EINVAL;
    }

    *value = (uint16_t)parsed;
    return 0;
}

static int desktop_command_error(const char *operation, int ret)
{
    if (ret == -EOPNOTSUPP) {
        printf("%s is not supported by this AFP server\n", operation);
    } else {
        return metadata_command_error(operation, ret);
    }

    return -1;
}

static int write_icon_file_exclusive(const char *path, const void *data,
                                     size_t size)
{
    int fd;
    int ret;
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, METADATA_OUTPUT_MODE);

    if (fd < 0) {
        return -errno;
    }

    ret = write_all_fd(fd, data, size);

    if (close(fd) < 0 && ret == 0) {
        ret = -errno;
    }

    if (ret < 0) {
        (void)unlink(path);
    }

    return ret;
}

int com_comment(char *arg)
{
    char **words = NULL;
    char *path = NULL;
    char comment[AFP_SL_DESKTOP_COMMENT_MAX];
    int argc = parse_command_words_alloc(arg, &words, 3);
    int ret;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (argc < 2 || !(path = get_server_path_alloc(words[1]))) {
        printf("usage: comment get REMOTE-PATH | set REMOTE-PATH TEXT\n");
        goto out;
    }

    if (strcmp(words[0], "get") == 0 && argc == 2) {
        ret = afp_sl_desktop_get_comment(&vol_id, path, comment, sizeof(comment));

        if (ret == -AFP_SL_DESKTOP_COMMENT_MISSING) {
            printf("No Desktop database comment for %s\n", words[1]);
            goto out;
        }

        if (ret < 0) {
            desktop_command_error("comment get", ret);
            goto out;
        }

        fwrite(comment, 1, (size_t)ret, stdout);
        putchar('\n');

        if (verbose_mode) {
            printf("comment_bytes=%d\n", ret);
        }

        free(path);
        free_command_words(words, argc > 0 ? argc : 0);
        return 0;
    }

    if (strcmp(words[0], "set") == 0 && argc == 3) {
        size_t written = 0;
        int truncated = 0;
        ret = afp_sl_desktop_set_comment(&vol_id, path, words[2],
                                         strlen(words[2]), &written,
                                         &truncated);

        if (ret < 0) {
            desktop_command_error("comment set", ret);
            goto out;
        }

        if (truncated) {
            printf("comment set: AFP 2.x truncated input from %zu to %zu bytes\n",
                   strlen(words[2]), written);
        } else if (verbose_mode) {
            printf("comment_bytes=%zu\n", written);
        }

        free(path);
        free_command_words(words, argc > 0 ? argc : 0);
        return 0;
    }

    printf("usage: comment get REMOTE-PATH | set REMOTE-PATH TEXT\n");
    goto out;
out:
    free(path);
    free_command_words(words, argc > 0 ? argc : 0);
    return -1;
}

int com_icon(char *arg)
{
    char **words = NULL;
    uint32_t creator;
    int argc = parse_command_words_alloc(arg, &words, 5);
    int result = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (argc < 2 || parse_finder_code(words[1], &creator) < 0) {
        goto usage;
    }

    if (strcmp(words[0], "list") == 0 && argc == 2) {
        char creator_text[20];
        format_finder_code(creator, creator_text, sizeof(creator_text));

        for (uint32_t index = 1; index <= UINT16_MAX; index++) {
            struct afp_sl_desktop_icon_info info;
            char type[20];
            int ret = afp_sl_desktop_get_icon_info(&vol_id, creator,
                                                   (uint16_t)index, &info);

            if (ret == -ENOENT) {
                result = 0;
                break;
            }

            if (ret < 0) {
                result = desktop_command_error("icon list", ret);
                break;
            }

            format_finder_code(info.type, type, sizeof(type));
            printf("index=%u creator=%s creator_hex=%08" PRIx32
                   " type=%s type_hex=%08" PRIx32
                   " icon_type=%u tag=%" PRIu32 " bytes=%u\n",
                   index, creator_text, creator, type, info.type,
                   info.icon_type, info.tag, info.size);
            result = 0;
        }

        goto out;
    }

    if (strcmp(words[0], "get") == 0 && argc == 5) {
        uint32_t type;
        uint16_t icon_type;
        struct afp_sl_desktop_icon_info info;
        void *data = NULL;
        uint32_t tag = 0;
        int found_info = 0;
        int ret;
        char creator_text[20];
        char type_text[20];

        if (parse_finder_code(words[2], &type) < 0
                || parse_decimal_u16(words[3], &icon_type) < 0
                || icon_type > UINT8_MAX) {
            goto usage;
        }

        for (uint32_t index = 1; index <= UINT16_MAX; index++) {
            ret = afp_sl_desktop_get_icon_info(&vol_id, creator,
                                               (uint16_t)index, &info);

            if (ret == -ENOENT) {
                break;
            }

            if (ret < 0) {
                result = desktop_command_error("icon get", ret);
                goto icon_out;
            }

            if (info.type == type && info.icon_type == (uint8_t)icon_type) {
                tag = info.tag;
                found_info = 1;
                break;
            }
        }

        if (!found_info) {
            printf("Icon not found\n");
            goto icon_out;
        }

        data = malloc(info.size ? info.size : 1U);

        if (!data) {
            result = desktop_command_error("icon get", -ENOMEM);
            goto icon_out;
        }

        ret = afp_sl_desktop_get_icon(&vol_id, creator, type,
                                      (uint8_t)icon_type, data, info.size);

        if (ret < 0) {
            result = desktop_command_error("icon get", ret);
            goto icon_out;
        }

        ret = write_icon_file_exclusive(words[4], data, (size_t)ret);

        if (ret < 0) {
            result = desktop_command_error("icon get output", ret);
            goto icon_out;
        }

        format_finder_code(creator, creator_text, sizeof(creator_text));
        format_finder_code(type, type_text, sizeof(type_text));
        printf("creator=%s creator_hex=%08" PRIx32 " type=%s type_hex=%08" PRIx32
               " icon_type=%u tag=%" PRIu32 " bytes=%d path=%s\n",
               creator_text, creator, type_text, type, icon_type, tag, ret,
               words[4]);
        result = 0;
icon_out:
        free(data);
        goto out;
    }

usage:
    printf("usage: icon list CREATOR | get CREATOR TYPE ICON-TYPE LOCAL-FILE\n");
out:
    free_command_words(words, argc > 0 ? argc : 0);
    return result;
}

int com_appl(char *arg)
{
    char **words = NULL;
    uint32_t creator;
    int argc = parse_command_words_alloc(arg, &words, 3);
    int result = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (argc < 2 || parse_finder_code(words[1], &creator) < 0) {
        goto usage;
    }

    if ((strcmp(words[0], "list") == 0 && argc == 2)
            || (strcmp(words[0], "get") == 0 && argc == 3)) {
        uint32_t first = 1;
        uint32_t last = UINT16_MAX;

        if (argc == 3) {
            uint16_t index;

            if (parse_decimal_u16(words[2], &index) < 0 || index == 0) {
                goto usage;
            }

            first = last = index;
        }

        for (uint32_t index = first; index <= last; index++) {
            struct afp_sl_desktop_appl appl;
            char creator_text[20];
            char pathname[AFPC_MAX_NAME_BYTES * 4U];
            int ret = afp_sl_desktop_get_appl(&vol_id, creator,
                                              (uint16_t)index, &appl);

            if (ret == -ENOENT && argc == 2) {
                result = 0;
                break;
            }

            if (ret < 0) {
                result = desktop_command_error("appl get", ret);
                break;
            }

            format_finder_code(creator, creator_text, sizeof(creator_text));
            printf("index=%u creator=%s creator_hex=%08" PRIx32
                   " tag=%" PRIu32 " directory_id=%" PRIu32
                   " pathname=%s file_bitmap=%04x file_id=%" PRIu32
                   " created=%" PRId64 " modified=%" PRId64
                   " data_bytes=%" PRIu64 " resource_bytes=%" PRIu64 "\n",
                   index, creator_text, creator, appl.tag, appl.directory_id,
                   display_text(appl.pathname, pathname, sizeof(pathname)),
                   appl.file_bitmap, appl.file_id,
                   appl.creation_date, appl.modification_date,
                   appl.data_fork_size, appl.resource_fork_size);
            result = 0;
        }

        goto out;
    }

usage:
    printf("usage: appl list CREATOR | get CREATOR INDEX\n");
out:
    free_command_words(words, argc > 0 ? argc : 0);
    return result;
}

int com_xattr(char *arg)
{
    char **words = NULL;
    char *path = NULL;
    int argc = parse_command_words_alloc(arg, &words, 4);
    int ret;
    int result = -1;

    if (!vol_id) {
        result = metadata_command_error("xattr", -ENODEV);
        goto out;
    }

    if (argc < 2 || !(path = get_server_path_alloc(words[1]))) {
        printf("usage: xattr list PATH | get PATH NAME [OUTPUT] | "
               "set PATH NAME INPUT | remove PATH NAME\n");
        goto out;
    }

    if (strcmp(words[0], "list") == 0 && argc == 2) {
        char *list = NULL;
        size_t size = 0;
        size_t pos = 0;
        const char *name;
        int next;
        ret = remote_xattr_list(path, &list, &size);

        if (ret < 0) {
            result = metadata_command_error("xattr list", ret);
            goto out;
        }

        while ((next = metadata_list_next(list, size, &pos, &name)) > 0) {
            printf("%s\n", name);
        }

        free(list);
        result = next < 0 ? metadata_command_error("xattr list", next) : 0;
        goto out;
    }

    if (strcmp(words[0], "get") == 0 && (argc == 3 || argc == 4)) {
        void *value = NULL;
        size_t size = 0;
        ret = remote_xattr_get(path, words[2], &value, &size);

        if (ret < 0) {
            result = metadata_command_error("xattr get", ret);
            goto out;
        }

        if (argc == 4) {
            ret = write_binary_file(words[3], value, size);
        } else {
            print_bounded_hex(value, size > 256 ? 256 : size, size);
        }

        free(value);
        result = ret < 0 ? metadata_command_error("write output", ret) : 0;
        goto out;
    }

    if (strcmp(words[0], "set") == 0 && argc == 4) {
        void *value = NULL;
        size_t size = 0;
        ret = read_binary_file(words[3], &value, &size, AFP_SL_METADATA_CHUNK);

        if (ret == 0) {
            ret = afp_sl_setxattr(&vol_id, path, words[2], value, size, 0);
        }

        free(value);
        result = ret < 0 ? metadata_command_error("xattr set", ret) : 0;
        goto out;
    }

    if (strcmp(words[0], "remove") == 0 && argc == 3) {
        ret = afp_sl_removexattr(&vol_id, path, words[2]);
        result = ret < 0 ? metadata_command_error("xattr remove", ret) : 0;
        goto out;
    }

    printf("usage: xattr list PATH | get PATH NAME [OUTPUT] | "
           "set PATH NAME INPUT | remove PATH NAME\n");
out:
    free(path);
    free_command_words(words, argc > 0 ? argc : 0);
    return result;
}

int com_finderinfo(char *arg)
{
    char **words = NULL;
    char *path = NULL;
    unsigned char value[32];
    int argc = parse_command_words_alloc(arg, &words, 3);
    int ret;
    int result = -1;

    if (!vol_id) {
        result = metadata_command_error("finderinfo", -ENODEV);
        goto out;
    }

    if (argc < 2 || !(path = get_server_path_alloc(words[1]))) {
        goto usage;
    }

    if (strcmp(words[0], "get") == 0 && (argc == 2 || argc == 3)) {
        ret = afp_sl_getfinderinfo(&vol_id, path, value, sizeof(value));

        if (ret < 0) {
            result = metadata_command_error("finderinfo get", ret);
            goto out;
        }

        if (argc == 3) {
            ret = write_binary_file(words[2], value, sizeof(value));
        } else {
            print_bounded_hex(value, sizeof(value), sizeof(value));
        }

        result = ret < 0 ? metadata_command_error("write output", ret) : 0;
        goto out;
    }

    if (strcmp(words[0], "set") == 0 && argc == 3) {
        void *input = NULL;
        size_t size = 0;
        ret = read_binary_file(words[2], &input, &size, sizeof(value));

        if (ret == 0 && size != sizeof(value)) {
            ret = -EINVAL;
        }

        if (ret == 0) {
            ret = afp_sl_setfinderinfo(&vol_id, path, input, size);
        }

        free(input);
        result = ret < 0 ? metadata_command_error("finderinfo set", ret) : 0;
        goto out;
    }

    if (strcmp(words[0], "remove") == 0 && argc == 2) {
        ret = afp_sl_removefinderinfo(&vol_id, path);
        result = ret < 0 ? metadata_command_error("finderinfo remove", ret) : 0;
        goto out;
    }

usage:
    printf("usage: finderinfo get PATH [OUTPUT] | set PATH INPUT | remove PATH\n");
out:
    free(path);
    free_command_words(words, argc > 0 ? argc : 0);
    return result;
}

int com_resourcefork(char *arg)
{
    char **words = NULL;
    char *path = NULL;
    unsigned char buffer[AFP_SL_METADATA_CHUNK];
    int argc = parse_command_words_alloc(arg, &words, 3);
    int ret;
    int fd = -1;
    int result = -1;

    if (!vol_id) {
        result = metadata_command_error("resourcefork", -ENODEV);
        goto out;
    }

    if (argc < 2 || !(path = get_server_path_alloc(words[1]))) {
        goto usage;
    }

    if (strcmp(words[0], "get") == 0 && (argc == 2 || argc == 3)) {
        ret = afp_sl_getresourcefork(&vol_id, path, NULL, 0, 0);

        if (ret < 0) {
            result = metadata_command_error("resourcefork get", ret);
            goto out;
        }

        size_t total = (size_t)ret;
        size_t offset = 0;

        if (argc == 3) {
            fd = open(words[2], O_WRONLY | O_CREAT | O_TRUNC,
                      METADATA_OUTPUT_MODE);

            if (fd < 0) {
                result = metadata_command_error("open output", -errno);
                goto out;
            }
        }

        size_t limit;

        if (fd >= 0) {
            limit = total;
        } else if (total > 256) {
            limit = 256;
        } else {
            limit = total;
        }

        if (limit == 0 && fd < 0) {
            print_bounded_hex(buffer, 0, 0);
        }

        while (offset < limit) {
            size_t chunk = limit - offset;

            if (chunk > sizeof(buffer)) {
                chunk = sizeof(buffer);
            }

            ret = afp_sl_getresourcefork(&vol_id, path, buffer, chunk, offset);

            if (ret <= 0) {
                result = metadata_command_error("resourcefork get",
                                                ret < 0 ? ret : -EIO);
                goto out;
            }

            size_t amount = (size_t)ret;

            if (fd >= 0) {
                ret = write_all_fd(fd, buffer, amount);

                if (ret < 0) {
                    result = metadata_command_error("write output", ret);
                    goto out;
                }
            } else {
                print_bounded_hex(buffer, amount, total);
            }

            offset += amount;
        }

        if (fd >= 0 && close(fd) < 0) {
            result = metadata_command_error("close output", -errno);
            fd = -1;
            goto out;
        }

        fd = -1;
        result = 0;
        goto out;
    }

    if (strcmp(words[0], "set") == 0 && argc == 3) {
        fd = open(words[2], O_RDONLY);
        unsigned long long offset = 0;

        if (fd < 0) {
            result = metadata_command_error("open input", -errno);
            goto out;
        }

        while (1) {
            ssize_t amount = read(fd, buffer, sizeof(buffer));

            if (amount < 0) {
                ret = -errno;
                break;
            }

            if (amount == 0) {
                ret = 0;
                break;
            }

            ret = afp_sl_setresourcefork(&vol_id, path, buffer,
                                         (size_t)amount, offset);

            if (ret < 0) {
                break;
            }

            offset += (unsigned long long)amount;
        }

        if (ret >= 0) {
            ret = afp_sl_truncateresourcefork(&vol_id, path, offset);
        }

        result = ret < 0 ? metadata_command_error("resourcefork set", ret) : 0;
        goto out;
    }

    if (strcmp(words[0], "remove") == 0 && argc == 2) {
        ret = afp_sl_removeresourcefork(&vol_id, path);
        result = ret < 0 ? metadata_command_error("resourcefork remove", ret) : 0;
        goto out;
    }

usage:
    printf("usage: resourcefork get PATH [OUTPUT] | set PATH INPUT | remove PATH\n");
out:

    if (fd >= 0) {
        close(fd);
    }

    free(path);
    free_command_words(words, argc > 0 ? argc : 0);
    return result;
}

/*!
 * @brief Copy a file within the volume to a path
 *
 * The open empties a target file that exists, and a target that is the
 * source is refused.
 *
 * @param[in] source       path of the source file
 * @param[in] target       path of the copy
 * @param[in] source_stat  the source's attributes
 * @returns 0, or -1 after printing why
 */
static int copy_remote_file(const char *source, const char *target,
                            const struct stat *source_stat)
{
    struct stat target_stat;
    unsigned int source_fid = 0;
    unsigned int target_fid = 0;
    unsigned long long offset = 0;
    unsigned int copy_flags = 0;
    int created;
    int ret = -1;
    int target_stat_ret = afp_sl_stat(&vol_id, target, NULL, &target_stat);

    /* The open empties a target that exists. One the session may not look
     * up, as in a drop box, is not the source; another unknown one may be. */
    if (target_stat_ret != 0 && target_stat_ret != -ENOENT
            && target_stat_ret != -EACCES) {
        printf("Could not stat target file: %s\n", remote_display(target));
        return -1;
    }

    if (target_stat_ret == 0 && target_stat.st_ino == source_stat->st_ino) {
        printf("%s and ", remote_display(source));
        printf("%s are the same file\n", remote_display(target));
        return -1;
    }

    if (afp_sl_open(&vol_id, source, NULL, &source_fid, O_RDONLY)) {
        printf("Could not open source file: %s\n", remote_display(source));
        return -1;
    }

    /* The open writes whatever the source's mode, which the metadata copy
     * then gives the target, unless -M none. */
    ret = afp_sl_creat(&vol_id, target, NULL,
                       (source_stat->st_mode & 0777) | S_IRUSR | S_IWUSR);
    created = ret == 0;

    if (ret == -EACCES) {
        printf("Permission denied creating target file\n");
        goto out;
    } else if (ret != 0 && ret != -EEXIST) {
        printf("Could not create target file: %d\n", ret);
        goto out;
    }

    ret = open_created_file(target, created, 1, &target_fid);

    if (ret != 0) {
        printf("Could not open target file for writing: %s\n",
               strerror(-ret));
        goto out;
    }

    /* The server's copy also carries the metadata that -M none leaves out. */
    if (created && transfer_metadata_mode != AFP_METADATA_NONE) {
        copy_flags = AFP_SL_COPY_NEW_TARGET;
    }

    while (offset < (unsigned long long) source_stat->st_size) {
        unsigned long long copied;
        int api_ret = afp_sl_copy(&vol_id, source_fid, offset, target_fid,
                                  offset,
                                  (unsigned long long) source_stat->st_size
                                  - offset, copy_flags, &copied);

        if (api_ret != 0) {
            printf("Error copying to target: %s\n", strerror(-api_ret));
            ret = -1;
            goto out;
        }

        if (copied == 0) {
            printf("Incomplete copy to %s: copied %llu of %lld bytes\n",
                   remote_display(target), offset,
                   (long long) source_stat->st_size);
            ret = -1;
            goto out;
        }

        offset += copied;
        copy_flags = 0;
    }

    int source_close = afp_sl_close(&vol_id, source_fid);
    int target_close = afp_sl_close(&vol_id, target_fid);
    source_fid = 0;
    target_fid = 0;

    if (source_close != 0 || target_close != 0) {
        printf("Could not close files after copy\n");
        ret = -1;
        goto out;
    }

    ret = copy_remote_metadata(source, target, source_stat);

    if (ret < 0) {
        printf("Could not preserve copied metadata (error=%d)\n", ret);
        goto out;
    }

    ret = 0;
    printf("Copied %llu bytes\n", offset);
out:

    if (source_fid) {
        afp_sl_close(&vol_id, source_fid);
    }

    if (target_fid) {
        afp_sl_close(&vol_id, target_fid);
    }

    return ret == 0 ? 0 : -1;
}

/*!
 * @brief Copy a directory tree within the volume
 *
 * A copy the call creates gives its owner full access while its entries go
 * in; the metadata copy, unless -M none, then gives it the source's mode.
 *
 * @param[in] source       path of the source directory
 * @param[in] target       path of the copy
 * @param[in] source_stat  the source's attributes
 * @returns 0, or -1
 */
static int copy_remote_tree(const char *source, const char *target,
                            const struct stat *source_stat)
{
    struct afpc_file_info *entries = NULL;
    unsigned int count = 0;
    int ret = 0;

    if (make_remote_directory(target, source_stat->st_mode) < 0) {
        return -1;
    }

    if (remote_readdir_all(source, &entries, &count) != 0) {
        printf("Could not read directory %s\n", remote_display(source));
        return -1;
    }

    for (unsigned int i = 0; i < count; i++) {
        const struct afpc_file_info *entry = &entries[i];
        struct stat child_stat;
        char *child_source;
        char *child_target;

        if (strcmp(entry->name, ".") == 0 || strcmp(entry->name, "..") == 0) {
            continue;
        }

        child_source = join_remote_path(source, entry->name);
        child_target = join_remote_path(target, entry->name);

        if (!child_source || !child_target) {
            printf("Path too long while copying %s\n",
                   remote_display(entry->name));
            free(child_source);
            free(child_target);
            ret = -1;
            continue;
        }

        if (S_ISLNK(entry->unixprivs.permissions)) {
            printf("Symlinks are not supported: %s\n",
                   remote_display(child_source));
            ret = -1;
        } else if (afp_sl_stat(&vol_id, child_source, NULL, &child_stat) != 0) {
            printf("Could not stat source file: %s\n",
                   remote_display(child_source));
            ret = -1;
        } else if ((S_ISDIR(child_stat.st_mode)
                    ? copy_remote_tree(child_source, child_target, &child_stat)
                    : copy_remote_file(child_source, child_target,
                                       &child_stat)) < 0) {
            ret = -1;
        }

        free(child_source);
        free(child_target);
    }

    free(entries);

    if (copy_remote_metadata(source, target, source_stat) < 0) {
        printf("Could not preserve copied metadata for %s\n",
               remote_display(source));
        ret = -1;
    }

    return ret;
}

/*!
 * @brief Whether a remote path is a directory or lies in it, by its node
 *
 * The path's bytes can name the directory another way: another Unicode
 * normalization or case, or an empty component.
 *
 * @param[in] path  the path, which need not exist
 * @param[in] dir   the directory's attributes
 * @returns 1 when path or a directory above it is dir, 0 when none is, or
 *          -1 without memory
 */
static int remote_path_within(const char *path, const struct stat *dir)
{
    char *parent = strdup(path);
    struct stat st;
    char *slash;
    int within;

    if (!parent) {
        return -1;
    }

    for (;;) {
        within = afp_sl_stat(&vol_id, parent, NULL, &st) == 0
                 && st.st_ino == dir->st_ino;
        slash = strrchr(parent, '/');

        if (within || !slash || parent[1] == '\0') {
            break;
        }

        /* The parent, or the root for a path of one component. */
        if (slash == parent) {
            parent[1] = '\0';
        } else {
            *slash = '\0';
        }
    }

    free(parent);
    return within;
}

/*!
 * @brief The path of a source's name in a target directory
 *
 * @param[in] target  path of the target directory
 * @param[in] source  the source's path as the command gave it
 * @returns the path, which the caller frees, or NULL after printing why
 */
static char *join_source_name(const char *target, const char *source)
{
    char *source_copy = strdup(source);
    char *joined;

    if (!source_copy) {
        printf("Out of memory\n");
        return NULL;
    }

    joined = join_remote_path(target, basename(source_copy));
    free(source_copy);

    if (!joined) {
        printf("Target path too long\n");
    }

    return joined;
}

/*!
 * @brief Copy a file or, with -r, a directory tree within the volume
 *
 * A target that names a directory receives the source under its own name,
 * and the open empties a target file that exists.
 *
 * @param[in] arg  the command's arguments: [-r] source and target
 * @returns 0, or a negative value
 */
int com_copy(char *arg)
{
    char *source_path = NULL;
    char *target_path = NULL;
    char *server_source = NULL;
    char *server_target = NULL;
    struct stat source_stat;
    struct stat target_stat;
    int ret = -1;
    int recursive = command_recursive_option(&arg);
    metadata_warning_emitted = 0;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    /* A daemon that cannot copy fails the copy before it changes anything. */
    if (afp_sl_copy(&vol_id, 0, 0, 0, 0, 0, 0, NULL) == -ENOTSUP) {
        printf("afpsld cannot copy; %s\n", stale_daemon_hint);
        goto out;
    }

    if (escape_paths_alloc(&source_path, &target_path, arg)) {
        printf("expecting format: cp [-r] <source> <target>\n");
        goto out;
    }

    server_source = get_server_path_alloc(source_path);

    if (!server_source) {
        printf("Invalid source path\n");
        goto out;
    }

    server_target = get_server_path_alloc(target_path);

    if (!server_target) {
        printf("Invalid target path\n");
        goto out;
    }

    if (afp_sl_stat(&vol_id, server_source, NULL, &source_stat)) {
        printf("Could not stat source file: %s\n",
               remote_display(source_path));
        goto out;
    }

    if (S_ISDIR(source_stat.st_mode)) {
        if (!recursive) {
            printf("Source is a directory (use cp -r to copy recursively)\n");
            goto out;
        }

        int target_stat_ret = afp_sl_stat(&vol_id, server_target, NULL,
                                          &target_stat);

        if (target_stat_ret == 0) {
            if (!S_ISDIR(target_stat.st_mode)) {
                printf("Target exists and is not a directory: %s\n",
                       remote_display(target_path));
                goto out;
            }

            char *target_with_base = join_source_name(server_target,
                                                      source_path);

            if (!target_with_base) {
                goto out;
            }

            free(server_target);
            server_target = target_with_base;
        }

        ret = remote_path_within(server_target, &source_stat);

        if (ret < 0) {
            printf("Out of memory\n");
            goto out;
        }

        if (ret) {
            printf("Cannot copy a directory into itself\n");
            ret = -1;
            goto out;
        }

        ret = copy_remote_tree(server_source, server_target, &source_stat);
        goto out;
    }

    if (S_ISLNK(source_stat.st_mode)) {
        printf("Symlinks are not supported: %s\n",
               remote_display(source_path));
        goto out;
    }

    if (afp_sl_stat(&vol_id, server_target, NULL, &target_stat) == 0
            && S_ISDIR(target_stat.st_mode)) {
        char *target_with_base = join_source_name(server_target, source_path);

        if (!target_with_base) {
            goto out;
        }

        free(server_target);
        server_target = target_with_base;
    }

    ret = copy_remote_file(server_source, server_target, &source_stat);
out:
    free(source_path);
    free(target_path);
    free(server_source);
    free(server_target);
    return ret;
}

/*!
 * @brief Remove a directory and what it holds
 *
 * @param[in] server_path  path of the directory on the volume
 * @returns 0, or -1 after printing why
 */
static int delete_directory(const char *server_path)
{
    struct afpc_file_info *filebase = NULL;
    unsigned int numfiles = 0;
    int ret = 0;

    if (remote_readdir_all(server_path, &filebase, &numfiles) != 0) {
        printf("Could not read directory %s\n", server_path);
        return -1;
    }

    for (unsigned int i = 0; i < numfiles; i++) {
        struct afpc_file_info *p = &filebase[i];

        if (strcmp(p->name, ".") == 0 || strcmp(p->name, "..") == 0) {
            continue;
        }

        char *new_server_path = join_remote_path(server_path, p->name);

        if (!new_server_path) {
            printf("Path too long: %s/%s\n", server_path, p->name);
            ret = -1;
            continue;
        }

        if (S_ISDIR(p->unixprivs.permissions)) {
            if (delete_directory(new_server_path) < 0) {
                ret = -1;
            }
        } else {
            int del_ret = afp_sl_unlink(&vol_id, new_server_path, NULL);

            if (del_ret != 0) {
                printf("Failed to delete file %s (error: %d)\n", new_server_path, del_ret);
                ret = -1;
            }
        }

        free(new_server_path);
    }

    if (filebase) {
        free(filebase);
    }

    if (ret == 0) {
        int rmdir_ret = afp_sl_rmdir(&vol_id, server_path, NULL);

        if (rmdir_ret != 0) {
            printf("Failed to remove directory %s (error: %d)\n", server_path, rmdir_ret);
            return -1;
        }
    }

    return ret;
}

int com_delete(char *arg)
{
    char *filename = NULL;
    char *server_fullname = NULL;
    struct stat st;
    int ret = -1;
    int recursive = command_recursive_option(&arg);

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&filename, NULL, arg)) {
        printf("expecting format: rm [-r] <filename>\n");
        goto out;
    }

    server_fullname = get_server_path_alloc(filename);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto out;
    }

    if (afp_sl_stat(&vol_id, server_fullname, NULL, &st) != 0) {
        printf("File not found: %s\n", filename);
        goto out;
    }

    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            ret = delete_directory(server_fullname);

            if (ret == 0) {
                printf("Deleted directory: %s\n", filename);
            }

            goto out;
        } else {
            printf("%s is a directory (use rm -r to delete recursively)\n",
                   filename);
            goto out;
        }
    }

    ret = afp_sl_unlink(&vol_id, server_fullname, NULL);

    if (ret != 0) {
        if (ret == -ENOENT) {
            printf("File not found: %s\n", filename);
        } else if (ret == -EACCES) {
            printf("Permission denied: %s\n", filename);
        } else {
            printf("Failed to delete %s (error: %d)\n", filename, ret);
        }

        goto out;
    }

out:
    free(filename);
    free(server_fullname);
    return ret == 0 ? 0 : -1;
}

int com_mkdir(char *arg)
{
    char *dirname = NULL;
    char *server_fullname = NULL;
    int ret = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&dirname, NULL, arg)) {
        printf("expecting format: mkdir <dirname>\n");
        goto out;
    }

    server_fullname = get_server_path_alloc(dirname);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto out;
    }

    /* Call the stateless library mkdir function with default directory permissions */
    ret = afp_sl_mkdir(&vol_id, server_fullname, NULL, 0755);

    if (ret != 0) {
        if (ret == -EEXIST) {
            printf("Directory already exists: %s\n", dirname);
        } else if (ret == -EACCES) {
            printf("Permission denied: %s\n", dirname);
        } else if (ret == -ENOENT) {
            printf("Parent directory not found: %s\n", dirname);
        } else {
            printf("Failed to create directory %s (error: %d)\n", dirname, ret);
        }

        goto out;
    }

out:
    free(dirname);
    free(server_fullname);
    return ret == 0 ? 0 : -1;
}

int com_rmdir(char *arg)
{
    char *dirname = NULL;
    char *server_fullname = NULL;
    struct stat st;
    int ret = -1;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        goto out;
    }

    if (escape_paths_alloc(&dirname, NULL, arg)) {
        printf("expecting format: rmdir <dirname>\n");
        goto out;
    }

    server_fullname = get_server_path_alloc(dirname);

    if (!server_fullname) {
        printf("Invalid path\n");
        goto out;
    }

    ret = afp_sl_stat(&vol_id, server_fullname, NULL, &st);

    if (ret != 0) {
        if (ret == -ENOENT) {
            printf("Directory not found: %s\n", dirname);
        } else if (ret == -EACCES) {
            printf("Permission denied: %s\n", dirname);
        } else {
            printf("Failed to stat %s (error: %d)\n", dirname, ret);
        }

        goto out;
    }

    if (!S_ISDIR(st.st_mode)) {
        printf("Not a directory: %s\n", dirname);
        goto out;
    }

    ret = afp_sl_rmdir(&vol_id, server_fullname, NULL);

    if (ret != 0) {
        if (ret == -ENOENT) {
            printf("Directory not found: %s\n", dirname);
        } else if (ret == -EACCES) {
            printf("Permission denied: %s\n", dirname);
        } else if (ret == -ENOTEMPTY) {
            printf("Directory not empty: %s\n", dirname);
        } else {
            printf("Failed to remove directory %s (error: %d)\n", dirname, ret);
        }

        goto out;
    }

out:
    free(dirname);
    free(server_fullname);
    return ret == 0 ? 0 : -1;
}

int com_status(char *unused)
{
    (void)unused;
    char text[40960];
    unsigned int len = sizeof(text);
    int ret;
    ret = afp_sl_status(NULL, NULL, text, &len);

    if (ret != 0) {
        printf("Could not get status\n");
        return -1;
    }

    printf("%s", text);
    return 0;
}

int com_statvfs(char *unused)
{
    (void)unused;
    struct statvfs stat;
    char *server_path;
    int ret;
    unsigned long long total_bytes, free_bytes;
    unsigned long long total_mb, free_mb;
    int percent_used;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        return -1;
    }

    server_path = get_server_path_alloc(".");

    if (!server_path) {
        printf("Invalid path\n");
        return -1;
    }

    ret = afp_sl_statfs(&vol_id, server_path, NULL, &stat);

    if (ret != 0) {
        if (ret == -ENOENT) {
            printf("Path not found\n");
        } else if (ret == -EACCES) {
            printf("Permission denied\n");
        } else {
            printf("Failed to get filesystem statistics\n");
        }

        free(server_path);
        return -1;
    }

    total_bytes = (unsigned long long)stat.f_blocks * stat.f_frsize;
    free_bytes = (unsigned long long)stat.f_bfree * stat.f_frsize;
    total_mb = total_bytes / (1024 * 1024);
    free_mb = free_bytes / (1024 * 1024);

    if (total_bytes > 0) {
        percent_used = (int)(((total_bytes - free_bytes) * 100) / total_bytes);
    } else {
        percent_used = 0;
    }

    printf("Filesystem statistics for volume:\n");
    printf("  Total space:     %10llu MB\n", total_mb);
    printf("  Free space:      %10llu MB\n", free_mb);
    printf("  Used:            %10d%%\n", percent_used);
    free(server_path);
    return 0;
}


int com_lcd(char *path)
{
    int ret;
    char *curpath;
    ret = chdir(path);

    if (ret != 0) {
        perror("Changing directories");
    } else {
        curpath = getcwd(NULL, 0);

        if (curpath == NULL) {
            perror("Getting current directory");
        } else {
            printf("Now in local directory %s\n", curpath);
            free(curpath);
        }
    }

    return ret;
}

/* Change to the directory ARG, or attach to volume if not attached. */
int com_cd(char *arg)
{
    char *path = NULL;
    char *dir_path = NULL;
    struct stat statbuf;
    size_t arg_len;
    int ret = -1;
    int show_dir = 0;

    if (!connected) {
        printf("You're not connected to a server\n");
        goto error;
    }

    if (!arg) {
        if (vol_id) {
            if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
                goto error;
            }

            show_dir = 1;
        } else {
            pick_volume();
        }

        goto out;
    }

    arg_len = strnlen(arg, AFPC_MAX_UTF8_PATH_STORAGE);

    if (arg_len >= AFPC_MAX_UTF8_PATH_STORAGE) {
        printf("Path too long\n");
        goto error;
    }

    if (arg_len == 0) {
        if (vol_id) {
            if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
                goto error;
            }

            show_dir = 1;
        } else {
            pick_volume();
        }

        goto out;
    }

    if (escape_paths_alloc(&path, NULL, arg)) {
        printf("Invalid path\n");
        goto error;
    }

    if (vol_id == NULL) {
        /* Not attached to a volume, treat arg as volume name */
        ret = attach_named_volume(path);

        if (ret != 0) {
            goto error;
        }

        goto out;
    }

    /* Attached to volume, treat arg as directory */

    if (strcmp(path, "..") == 0) {
        if (!curdir.data && set_current_directory(DEFAULT_DIRECTORY) != 0) {
            goto error;
        }

        char *p = strrchr(curdir.data, '/');

        if (p && p != curdir.data) {
            *p = '\0';
            curdir.len = (size_t)(p - curdir.data);
        } else {
            if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
                goto error;
            }
        }

        show_dir = 1;
        goto out;
    }

    if (strcmp(path, ".") == 0) {
        goto out;
    }

    if (path[0] == '/') {
        dir_path = duplicate_remote_path(path);
    } else {
        dir_path = get_server_path_alloc(path);
    }

    if (!dir_path) {
        printf("Path too long\n");
        goto error;
    }

    ret = afp_sl_stat(&vol_id, dir_path, NULL, &statbuf);

    if (ret != 0 && is_recoverable_session_error(ret)
            && recover_session(1, 1) == 0) {
        ret = afp_sl_stat(&vol_id, dir_path, NULL, &statbuf);
    }

    if (ret != 0) {
        printf("Directory not found: %s\n", dir_path);
        goto error;
    }

    if (!S_ISDIR(statbuf.st_mode)) {
        printf("Not a directory: %s\n", dir_path);
        goto error;
    }

    if (set_current_directory(dir_path) != 0) {
        printf("Path too long\n");
        goto error;
    }

    show_dir = 1;
out:
    ret = 0;

    if (show_dir) {
        printf("Now in directory %s\n", current_directory());
    }

    free(path);
    free(dir_path);
    return ret;
error:
    free(path);
    free(dir_path);
    return ret;
}

/* Disconnect command - explicitly detach volume and terminate server connection */
int com_disconnect(char *unused)
{
    (void)unused;

    if (!connected) {
        printf("You're not connected to a server\n");
        return -1;
    }

    if (vol_id) {
        afp_sl_detach(&vol_id, NULL);
        vol_id = NULL;
        cmdline_secure_clear(url.volpassword, sizeof(url.volpassword));
    }

    if (server_id) {
        afp_sl_disconnect(&server_id);
        server_id = NULL;
    }

    afp_sl_exit();
    printf("Disconnected from %s\n", url.servername);
    connected = 0;
    return 0;
}

/* Exit command - detach from volume but remain connected */
int com_exit(char *unused)
{
    (void)unused;

    if (!connected) {
        printf("You're not connected to a server\n");
        return -1;
    }

    if (vol_id) {
        afp_sl_detach(&vol_id, NULL);
        vol_id = NULL;
        cmdline_secure_clear(url.volpassword, sizeof(url.volpassword));
        printf("Detached from volume\n");
    }

    if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
        return -1;
    }

    return pick_volume();
}

/* Print out the current working directory locally. */
int com_lpwd(char *unused)
{
    char *dir;
    (void)unused;
    dir = getcwd(NULL, 0);

    if (dir == NULL) {
        perror("Getting current directory");
        return -1;
    }

    printf("Now in local directory %s\n", dir);
    free(dir);
    return 0;
}

/* Print out the current working directory. */
int com_pwd(char *unused)
{
    (void)unused;

    if (!vol_id) {
        printf("You're not attached to a volume\n");
        return -1;
    }

    printf("Now in directory %s\n", current_directory());
    return 0;
}

void cmdline_set_log_level(int loglevel)
{
    cmdline_log_min_rank = cmdline_log_rank(loglevel);
}

void cmdline_set_verbose(int verbose)
{
    verbose_mode = verbose;
}

int cmdline_set_metadata_mode(const char *mode)
{
    return afp_metadata_mode_parse(mode, &transfer_metadata_mode);
}

/*!
 * @brief Choose whether a file open for writing refuses a second open
 *
 * @param[in] mode  yes or no
 * @returns 0, or -1 for any other mode
 */
int cmdline_set_locking(const char *mode)
{
    if (strcmp(mode, "yes") == 0) {
        attach_options = AFP_SL_VOLUME_NO_LOCKING | AFP_SL_VOLUME_DENY_WRITE;
    } else if (strcmp(mode, "no") == 0) {
        attach_options = AFP_SL_VOLUME_NO_LOCKING;
    } else {
        return -1;
    }

    return 0;
}

void cmdline_log_metadata_mode(void)
{
    char message[CMDLINE_ERROR_LEN];
    const char *mode;

    if (transfer_metadata_mode != AFP_METADATA_AUTO) {
        mode = afp_metadata_mode_name(transfer_metadata_mode);
    } else {
#if defined(__APPLE__)
        mode = "native macOS extended attributes";
#else
        mode = "filesystem extended attributes, with Netatalk AppleDouble fallback";
#endif
    }

    snprintf(message, sizeof(message),
             "Selected metadata transfer format: %s",
             mode);
    cmdline_stateless_log(NULL, LOG_DEBUG, message);
}

static void cmdline_stateless_log(void *user_data, int loglevel,
                                  const char *message)
{
    (void)user_data;
    int type_rank = cmdline_log_rank(loglevel);

    if (type_rank < cmdline_log_min_rank) {
        return; /* Filter out less-verbose messages */
    }

    if (!verbose_mode && strcmp(last_log_message, message) == 0) {
        return;
    }

    strlcpy(last_log_message, message, sizeof(last_log_message));
    fprintf(stderr, "%s\n", message);
    syslog(loglevel, "%s", message);
}

/*!
 * @brief Connect to the URL's server, and attach its volume when it names one
 *
 * @param[in] batch_mode  1 for a transfer, whose path may be a file and which
 *                        asks for no volume
 * @returns 0, or -1 after printing why
 */
static int cmdline_server_startup(int batch_mode)
{
    char mesg[CMDLINE_ERROR_LEN];
    int ret;
    memset(mesg, 0, sizeof(mesg));
    unsigned int uam_mask;
    struct afpc_server_info basic;
    uam_mask = get_uam_mask_for_url();

    if (uam_mask == 0) {
        printf("I don't know about UAM %s\n", url.uamname);
        exit(1);
    }

    if (connect_servername[0] == '\0') {
        strlcpy(connect_servername, url.servername, sizeof(connect_servername));
    }

    ret = afp_sl_connect(&url, uam_mask, &server_id, mesg);

    if (ret != 0) {
        int error = ret < 0 ? -ret : ret;
        printf("Could not connect to server: %s\n", strerror(error));
        return -1;
    }

    connected = 1;

    if (afp_sl_serverinfo(&url, &basic) == 0
            && basic.server_name_printable[0] != '\0') {
        snprintf(url.servername, sizeof(url.servername), "%s",
                 basic.server_name_printable);
    }

    printf("Connected to server %s\n", url.servername);

    if (url.volumename[0] != '\0') {
        unsigned int volume_options = attach_options;
        ret = attach_volume_with_password_prompt(server_id, &vol_id,
                                                 volume_options);

        if (ret != 0) {
            if (ret == -EACCES) {
                printf("Could not attach to volume %s: authentication failed\n",
                       url.volumename);
            } else if (ret == -ENODEV) {
                printf("Volume %s does not exist on this server\n", url.volumename);
            } else if (ret == -ENOTSUP) {
                printf("afpsld cannot refuse a second writer; %s\n",
                       stale_daemon_hint);
            } else {
                printf("Could not attach to volume %s\n", url.volumename);
            }

            return -1;
        }

        if (set_current_directory(url.path.data) != 0) {
            printf("Path too long\n");
            return -1;
        }

        /* In non-batch mode, validate that the path (if provided) is a directory */
        if (!batch_mode && url.path.data && url.path.data[0] != '\0') {
            struct stat st;

            if (afp_sl_stat(&vol_id, url.path.data, NULL, &st) != 0) {
                printf("Error: Cannot access path: %s\n", url.path.data);
                return -1;
            }

            if (!S_ISDIR(st.st_mode)) {
                printf("Error: Path points to a file, not a directory. Interactive mode requires a directory path.\n");
                return -1;
            }
        }
    } else if (!batch_mode && pick_volume() != 0) {
        return -1;
    }

    return 0;
}

int cmdline_batch_transfer(char *local_path, int direction, int recursive)
{
    unsigned long long bytes_transferred = 0;
    int ret = -1;
    metadata_warning_emitted = 0;

    if (!connected) {
        printf("Not connected to server.\n");
        goto error;
    }

    if (!vol_id) {
        printf("Not connected to a volume. URL must include volume name.\n");
        goto error;
    }

    /* Validate local_path parameter */
    if (!local_path) {
        printf("Invalid local path.\n");
        goto error;
    }

    /* direction: 0 = GET (remote->local), 1 = PUT (local->remote) */
    if (direction == 0) {
        struct stat st;
        const char *remote_path;

        if (!url.path.data || url.path.data[0] == '\0'
                || url.path.data[1] == '\0') { /* Empty or just "/" */
            remote_path = DEFAULT_DIRECTORY;
        } else {
            remote_path = url.path.data;
        }

        if (afp_sl_stat(&vol_id, remote_path, NULL, &st) != 0) {
            printf("Remote path not found: %s\n", remote_path);
            goto error;
        }

        if (S_ISLNK(st.st_mode)) {
            printf("Symlinks are not supported: %s\n", remote_path);
            goto error;
        }

        if (S_ISDIR(st.st_mode)) {
            if (!recursive) {
                printf("Remote path is a directory (start afpcmd with -r to download recursively)\n");
                goto error;
            }

            ret = download_directory(remote_path, local_path, &bytes_transferred);
            goto out;
        } else {
            /* It's a file. If local_path is a directory, append filename. */
            struct stat local_st;
            char *dest_path;

            if (stat(local_path, &local_st) == 0 && S_ISDIR(local_st.st_mode)) {
                const char *base = strrchr(remote_path, '/');

                if (base) {
                    base++;
                } else {
                    base = remote_path;
                }

                dest_path = join_local_path(local_path, base);
            } else {
                dest_path = strdup(local_path);
            }

            if (!dest_path) {
                printf("Could not allocate destination path\n");
                goto error;
            }

            int fd = open(dest_path, O_CREAT | O_TRUNC | O_RDWR, 0644);

            if (fd < 0) {
                perror("open");
                free(dest_path);
                goto error;
            }

            ret = retrieve_file(remote_path, fd, &st, &bytes_transferred);
            close(fd);

            if (ret == 0
                    && copy_remote_metadata_to_local(remote_path, dest_path, &st) < 0) {
                printf("Could not preserve metadata for %s\n", remote_path);
                ret = -1;
            }

            free(dest_path);
            goto out;
        }
    } else {
        /* PUT: url.path is the destination directory */
        struct stat st;

        if (lstat(local_path, &st) != 0) {
            perror("lstat");
            goto error;
        }

        if (S_ISLNK(st.st_mode)) {
            printf("Symlinks are not supported: %s\n", local_path);
            goto error;
        }

        const char *remote_base;

        if (!url.path.data || url.path.data[0] == '\0') {
            remote_base = DEFAULT_DIRECTORY;
        } else {
            remote_base = url.path.data;
        }

        if (S_ISDIR(st.st_mode)) {
            if (!recursive) {
                printf("Local path is a directory (start afpcmd with -r to upload recursively)\n");
                goto error;
            }

            const char *base = basename(local_path);
            char *dest_path;

            /* If local path is "." or equivalent, upload contents directly to remote_base */
            if (strcmp(base, ".") == 0) {
                dest_path = duplicate_remote_path(remote_base);
            } else {
                dest_path = join_remote_path(remote_base, base);
            }

            if (!dest_path) {
                printf("Destination path too long\n");
                goto error;
            }

            ret = upload_directory(local_path, dest_path, &bytes_transferred);
            free(dest_path);
            goto out;
        } else {
            const char *base = basename(local_path);
            char *dest_path;
            struct stat remote_st;
            int is_dir = 0;

            if (afp_sl_stat(&vol_id, remote_base, NULL, &remote_st) == 0
                    && S_ISDIR(remote_st.st_mode)) {
                is_dir = 1;
            }

            if (is_dir) {
                dest_path = join_remote_path(remote_base, base);
            } else {
                dest_path = duplicate_remote_path(remote_base);
            }

            if (!dest_path) {
                printf("Destination path too long\n");
                goto error;
            }

            ret = upload_file(local_path, dest_path, &bytes_transferred);
            free(dest_path);
            goto out;
        }
    }

out:

    if (bytes_transferred > 0) {
        if (direction == 0) {
            printf("Transfer complete. %llu bytes received.\n", bytes_transferred);
        } else {
            printf("Transfer complete. %llu bytes sent.\n", bytes_transferred);
        }
    }

error:
    return ret;
}

void cmdline_afp_exit(void)
{
    /* Drop our socket and let the daemon clean up the client slot
     * while keeping connections alive. Other clients may be using
     * the same daemon with the same server connection. */
    vol_id = NULL;
    server_id = NULL;
    connected = 0;
    afpc_path_clear(&curdir);
    afp_sl_url_clear(&url);
}

int cmdline_afp_quit_requested(void)
{
    return quit_requested;
}

void cmdline_afp_setup_logging(void)
{
    openlog("afpcmd", LOG_PID | LOG_CONS, LOG_USER);
    last_log_message[0] = '\0';
    afp_sl_set_log_callback(cmdline_stateless_log, NULL);
}


int cmdline_afp_setup(int batch_mode, char *url_string,
                      const char *username_override, int requested_version)
{
    if (set_current_directory(DEFAULT_DIRECTORY) != 0) {
        return -1;
    }

    afp_sl_url_clear(&url);
    memset(connect_servername, 0, sizeof(connect_servername));
    afp_sl_url_init(&url);

    if (url_string) {
        size_t url_len = strnlen(url_string, MAX_INPUT_LEN);

        if (url_len >= MAX_INPUT_LEN) {
            printf("URL too long.\n");
            return -1;
        }

        if (url_len > 1) {
            if (afp_sl_url_parse(&url, url_string)) {
                printf("Could not parse url.\n");
                return -1;
            }

            if (requested_version) {
                url.requested_version = requested_version;
            }

            if (username_override
                    && (afp_validate_username(username_override, NULL) != 0
                        || strlcpy(url.username, username_override,
                                   sizeof(url.username)) >= sizeof(url.username))) {
                fprintf(stderr,
                        "Username must be valid UTF-8 and no more than 255 characters.\n");
                return -1;
            }

            /* If no username was specified in URL, use AFP guest user */
            if (url.username[0] == '\0') {
                strlcpy(url.username, "nobody", AFPC_MAX_USERNAME_LEN);
            }

            strlcpy(connect_servername, url.servername, sizeof(connect_servername));

            if (cmdline_getpass() != 0) {
                return -1;
            }

            if (cmdline_server_startup(batch_mode) != 0) {
                return -1;
            }
        }
    }

    return 0;
}

static char *escape_spaces(const char *str)
{
    size_t len, spaces = 0;

    if (!str) {
        return NULL;
    }

    len = strnlen(str, AFPC_MAX_UTF8_PATH_STORAGE);

    if (len >= AFPC_MAX_UTF8_PATH_STORAGE) {
        return NULL;
    }

    for (size_t i = 0; i < len; i++) {
        if (str[i] == ' ') {
            spaces++;
        }
    }

    if (!spaces) {
        return strdup(str);
    }

    if (len > ((size_t) -1) - spaces - 1) {
        return NULL;
    }

    char *ret = malloc(len + spaces + 1);

    if (!ret) {
        return NULL;
    }

    char *dst = ret;
    const char *end = ret + len + spaces;
    const char *src = str;

    while (*src) {
        if (*src == ' ') {
            if (dst >= end) {
                break;
            }

            *dst++ = '\\';
        }

        if (dst >= end) {
            break;
        }

        *dst++ = *src++;
    }

    *dst = '\0';
    return ret;
}

/* Helper to unescape backslash-escaped spaces in completion text */
static char *unescape_spaces(const char *str)
{
    if (!str) {
        return NULL;
    }

    size_t len = strnlen(str, AFPC_MAX_UTF8_PATH_STORAGE);

    if (len >= AFPC_MAX_UTF8_PATH_STORAGE) {
        return NULL;
    }

    /* Quick check: if no backslashes, just duplicate */
    int has_escape = 0;

    for (size_t i = 0; i < len; i++) {
        if (str[i] == '\\' && i + 1 < len && str[i + 1] == ' ') {
            has_escape = 1;
            break;
        }
    }

    if (!has_escape) {
        return strdup(str);
    }

    char *ret = malloc(len + 1);

    if (!ret) {
        return NULL;
    }

    char *dst = ret;
    const char *src = str;

    while (*src) {
        if (*src == '\\' && *(src + 1) == ' ') {
            *dst++ = ' ';
            src += 2;  /* skip both \ and space */
        } else {
            *dst++ = *src++;
        }
    }

    *dst = '\0';
    return ret;
}

char *afp_remote_file_generator(const char *text, int state)
{
    static struct afpc_file_info *filebase = NULL;
    static struct afpc_volume_info *volbase = NULL;
    static unsigned int count = 0;
    static unsigned int list_index = 0;
    static size_t len = 0;
    static int is_volume_list = 0;
    static char *basename_unescaped = NULL;
    /* Number of unescaped chars already in the buffer before readline's word
       start; non-zero when the library split the word at a backslash-escaped
       space (e.g. libedit gives text="q" for input "cd asdf\ q"). */
    static size_t return_offset = 0;
    const char *name;
    char *ret_str = NULL;

    if (!state) {
        /* Clean up from previous completion */
        if (basename_unescaped) {
            free(basename_unescaped);
            basename_unescaped = NULL;
        }

        if (filebase) {
            free(filebase);
            filebase = NULL;
        }

        if (volbase) {
            free(volbase);
            volbase = NULL;
        }

        count = 0;
        list_index = 0;
        return_offset = 0;

        if (!text) {
            return NULL;
        }

        size_t text_len = strnlen(text, MAX_INPUT_LEN);

        if (text_len >= MAX_INPUT_LEN) {
            return NULL;
        }

        is_volume_list = 0;

        if (!connected) {
            return NULL;
        }

        if (!vol_id) {
            unsigned int numvols = 0;
            volbase = malloc(sizeof(struct afpc_volume_info) * 100);

            if (!volbase) {
                return NULL;
            }

            /* Set up basename matching so the loop doesn't use stale values
               from a previous file-list completion. */
            basename_unescaped = unescape_spaces(text);

            if (!basename_unescaped) {
                free(volbase);
                return NULL;
            }

            len = strnlen(basename_unescaped, AFPC_MAX_UTF8_PATH_STORAGE);

            if (len >= AFPC_MAX_UTF8_PATH_STORAGE) {
                free(basename_unescaped);
                basename_unescaped = NULL;
                free(volbase);
                volbase = NULL;
                return NULL;
            }

            if (afp_sl_getvols(server_id, &url, 0, 100, &numvols,
                               volbase) == 0) {
                count = numvols;
                is_volume_list = 1;
            } else {
                free(volbase);
                volbase = NULL;
                return NULL;
            }
        } else {
            char *dir_path = NULL;
            const char *last_slash = strrchr(text, '/');

            if (last_slash) {
                size_t dir_len = (size_t)(last_slash - text);
                char *prefix = strndup(text, dir_len);

                if (!prefix) {
                    goto file_completion_error;
                }

                if (text[0] == '/') {
                    dir_path = dir_len == 0 ? strdup("/")
                               : duplicate_remote_path(prefix);
                } else {
                    dir_path = get_server_path_alloc(prefix);
                }

                free(prefix);

                if (!dir_path) {
                    goto file_completion_error;
                }

                /* Extract and unescape just the basename for matching. */
                basename_unescaped = unescape_spaces(last_slash + 1);

                if (!basename_unescaped) {
                    goto file_completion_error;
                }

                len = strnlen(basename_unescaped, AFPC_MAX_UTF8_PATH_STORAGE);

                if (len >= AFPC_MAX_UTF8_PATH_STORAGE) {
                    goto file_completion_error;
                }
            } else {
                dir_path = duplicate_remote_path(current_directory());

                if (!dir_path) {
                    goto file_completion_error;
                }

                /* Some readline-compatible libraries (e.g. libedit) split
                   the word at backslash-escaped spaces, so for input like
                   "cd asdf\ q<TAB>" they pass text="q" instead of the full
                   "asdf\ q".  Detect this by scanning rl_line_buffer backward
                   from where the library put the word start; if there are
                   one or more "\ " sequences immediately before it, reconstruct
                   the full unescaped prefix for matching and remember how many
                   unescaped chars are already in the buffer (return_offset) so
                   we return only the suffix readline needs to insert. */
                int readline_start = rl_point - (int)text_len;
                int true_start = readline_start;

                while (true_start >= 2 &&
                        rl_line_buffer[true_start - 1] == ' ' &&
                        rl_line_buffer[true_start - 2] == '\\') {
                    true_start -= 2;

                    while (true_start > 0 &&
                            rl_line_buffer[true_start - 1] != ' ') {
                        true_start--;
                    }
                }

                if (true_start < readline_start) {
                    int raw_prefix_len = readline_start - true_start;
                    char *escaped_prefix;

                    if (raw_prefix_len < 0
                            || (size_t)raw_prefix_len
                            >= AFPC_MAX_UTF8_PATH_STORAGE) {
                        goto file_completion_error;
                    }

                    escaped_prefix = strndup(rl_line_buffer + true_start,
                                             (size_t)raw_prefix_len);

                    if (!escaped_prefix) {
                        goto file_completion_error;
                    }

                    char *unescaped_prefix = unescape_spaces(escaped_prefix);
                    free(escaped_prefix);

                    if (!unescaped_prefix) {
                        goto file_completion_error;
                    }

                    char *unescaped_text = unescape_spaces(text);

                    if (!unescaped_text) {
                        free(unescaped_prefix);
                        goto file_completion_error;
                    }

                    size_t prefix_len = strnlen(unescaped_prefix, AFPC_MAX_UTF8_PATH_STORAGE);
                    size_t unescaped_text_len = strnlen(unescaped_text,
                                                        AFPC_MAX_UTF8_PATH_STORAGE);

                    if (prefix_len >= AFPC_MAX_UTF8_PATH_STORAGE
                            || unescaped_text_len >= AFPC_MAX_UTF8_PATH_STORAGE
                            || prefix_len > AFPC_MAX_UTF8_PATH_STORAGE - 1U
                            - unescaped_text_len) {
                        free(unescaped_prefix);
                        free(unescaped_text);
                        goto file_completion_error;
                    }

                    return_offset = prefix_len;
                    size_t combined_len = prefix_len + unescaped_text_len;
                    basename_unescaped = malloc(combined_len + 1);

                    if (!basename_unescaped) {
                        free(unescaped_prefix);
                        free(unescaped_text);
                        goto file_completion_error;
                    }

                    memcpy(basename_unescaped, unescaped_prefix, prefix_len);
                    memcpy(basename_unescaped + prefix_len, unescaped_text,
                           unescaped_text_len + 1U);
                    free(unescaped_prefix);
                    free(unescaped_text);
                } else {
                    /* Normal case: unescape the whole text for matching */
                    basename_unescaped = unescape_spaces(text);

                    if (!basename_unescaped) {
                        goto file_completion_error;
                    }
                }

                len = strnlen(basename_unescaped, AFPC_MAX_UTF8_PATH_STORAGE);

                if (len >= AFPC_MAX_UTF8_PATH_STORAGE) {
                    goto file_completion_error;
                }
            }

            int eod = 0;

            if (afp_sl_readdir(&vol_id, dir_path, NULL, 0, 1000, &count, &filebase,
                               &eod) != 0) {
                goto file_completion_error;
            }

            free(dir_path);
            dir_path = NULL;
            goto file_completion_done;
file_completion_error:
            free(dir_path);
            free(basename_unescaped);
            basename_unescaped = NULL;
            return NULL;
file_completion_done:
            ;
        }
    }

    while (list_index < count) {
        if (is_volume_list) {
            name = volbase[list_index].volume_name_printable;
        } else {
            name = filebase[list_index].name;
        }

        list_index++;

        if (strncmp(name, basename_unescaped, len) == 0) {
            /* Return only the suffix after the prefix already in the buffer.
               In the normal case return_offset is 0 and the full escaped name
               is returned.  When the library split at an escaped space,
               return_offset > 0 and we skip the part already typed. */
            char *escaped_name = escape_spaces(name + return_offset);

            if (!escaped_name) {
                return NULL;
            }

            if (!is_volume_list) {
                const char *last_slash = strrchr(text, '/');

                if (last_slash) {
                    size_t dir_len = (size_t)(last_slash - text) + 1U;
                    size_t escaped_len = strnlen(escaped_name,
                                                 2U * AFPC_MAX_UTF8_PATH_STORAGE);

                    if (escaped_len >= 2U * AFPC_MAX_UTF8_PATH_STORAGE
                            || dir_len > SIZE_MAX - escaped_len - 1U) {
                        free(escaped_name);
                        return NULL;
                    }

                    size_t total_len = dir_len + escaped_len + 1U;
                    ret_str = malloc(total_len);

                    if (ret_str) {
                        memcpy(ret_str, text, dir_len);
                        memcpy(ret_str + dir_len, escaped_name, escaped_len + 1U);
                    }

                    free(escaped_name);
                    return ret_str;
                }
            }

            return escaped_name;
        }
    }

    return NULL;
}
