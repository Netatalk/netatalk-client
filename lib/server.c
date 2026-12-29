/*
 *  server.c
 *
 *  Copyright (C) 2007 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The steps of a connection after the socket: session, version, login
 *
 * Part of the session layer: a first connection's steps after the socket.
 * Lane: session.
 * Northbound: connect.c of its own layer.
 * Southbound: afp.c and the protocol layer.
 */

#include <errno.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "afp_internal.h"
#include "client.h"
#include "codepage.h"
#include "compat.h"
#include "uam_registry.h"
#include "users.h"
#include "utils.h"

/*!
 * @brief Open the DSI session, log in, take its token, read server parameters
 *
 * The password is wiped as soon as the login returns, whether or not it
 * succeeded.
 *
 * @param[in]     priv               the caller's context for log messages
 * @param[in,out] server             server with a connected socket and its
 *                                   status's versions and UAMs
 * @param[in]     username           the user to log in as
 * @param[in]     password           the user's password
 * @param[in]     requested_version  the highest AFP version to use, 0 for
 *                                   the highest both sides support
 * @param[in]     uam_mask           the UAMs the caller allows
 * @returns server, or NULL with errno set and the server removed
 */
struct afp_server *afp_server_complete_connection(
    void *priv,
    struct afp_server * server, char *username, char *password,
    unsigned int requested_version, unsigned int uam_mask)
{
    char loginmsg[AFP_LOGINMESG_LEN];
    int using_uam;
    int connection_error;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(loginmsg, 0, AFP_LOGINMESG_LEN);

    if (afp_validate_username(username, NULL) != 0) {
        errno = EINVAL;
        goto error;
    }

    server->requested_version = requested_version;

    if (strlcpy(server->username, username, sizeof(server->username))
            >= sizeof(server->username)) {
        errno = ENAMETOOLONG;
        goto error;
    }

    strlcpy(server->password, password, sizeof(server->password));

    if (afp_server_open_session(server) != 0) {
        log_for_client(priv, AFPFSD, LOG_ERR,
                       "Could not open DSI session");
        errno = ECONNRESET;
        goto error;
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "afp_server_complete_connection -- DSI session: quantum=%u",
                   __atomic_load_n(&server->quantum, __ATOMIC_RELAXED));

    /* Figure out what version we're using */
    if (((server->using_version =
                pick_version(server->versions,
                             (unsigned char) requested_version)) == NULL)) {
        log_for_client(priv, AFPFSD, LOG_ERR,
                       "Server cannot handle AFP version %d",
                       requested_version);
        errno = EPROTONOSUPPORT;
        goto error;
    }

    unsigned int version_uams = uams_for_afp_version(
                                    server->using_version->av_number);
    using_uam = pick_uam(server->supported_uams & version_uams, uam_mask);

    if (using_uam == -1) {
        int incompatible_uam = pick_uam(server->supported_uams, uam_mask);
        int min_version = incompatible_uam != -1
                          ? uam_min_afp_version((unsigned int) incompatible_uam)
                          : 0;

        if (min_version > server->using_version->av_number) {
            const char *uam_name = uam_bitmap_to_string(
                                       (unsigned int) incompatible_uam);
            log_for_client(priv, AFPFSD, LOG_ERR,
                           "%s requires AFP %d.%d or later",
                           uam_name != NULL ? uam_name : "Selected UAM",
                           min_version / 10, min_version % 10);
        } else {
            log_for_client(priv, AFPFSD, LOG_ERR,
                           "Could not pick a matching UAM");
        }

        errno = EPROTONOSUPPORT;
        goto error;
    }

    server->using_uam = using_uam;
    errno = 0;

    if (afp_server_login(server, mesg, &len, MAX_ERROR_LEN)) {
        int login_errno = (errno == EILSEQ || errno == ENAMETOOLONG
                           || errno == ENOMEM) ? errno : EACCES;
        explicit_bzero(server->password, sizeof(server->password));
        log_for_client(priv, AFPFSD, LOG_ERR,
                       "Login error: %s", mesg);
        errno = login_errno;
        goto error;
    }

    explicit_bzero(server->password, sizeof(server->password));
    afp_server_take_token(server);

    if (afp_getsrvrparms(server)) {
        log_for_client(priv, AFPFSD, LOG_ERR,
                       "Could not get server parameters");
        /* afpd keeps a closed connection's session for its disconnect time. */
        afp_server_logout(server);
        errno = EPROTO;
        return NULL;
    }

    /* If we haven't gotten a proper date back, so set it to the connect time. */
    if (server->connect_time == afp_date_to_unix(NULL, 0)) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        server->connect_time = tv.tv_sec;
    }

    afp_getsrvrmsg(server, AFPMESG_LOGIN,
                   ((server->using_version && server->using_version->av_number >= 30) ? 1 : 0),
                   loginmsg);

    if (strlen(loginmsg) > 0)
        log_for_client(priv, AFPFSD, LOG_NOTICE,
                       "Login message: %s", loginmsg);

    memcpy(server->loginmesg, loginmsg, AFP_LOGINMESG_LEN);
    /* A removal, or a disconnect no reconnect repaired, while the login
     * ran took the descriptor or changed the state under the list lock;
     * the connection then fails. A reconnect a request of the login ran
     * published a descriptor of its own and left it connected. */
    afp_lock_server_list();

    if (__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE) < 0 ||
            server->connect_state == SERVER_STATE_DISCONNECTED ||
            server->connect_state == SERVER_STATE_DESTROYED) {
        afp_unlock_server_list();
        log_for_client(priv, AFPFSD, LOG_ERR,
                       "Connection to %s ended during the login",
                       server->server_name_printable);
        errno = EIO;
        goto error;
    }

    __atomic_store_n(&server->connect_state, SERVER_STATE_CONNECTED,
                     __ATOMIC_RELEASE);
    afp_unlock_server_list();
    /* A connected connection's tickles change the loop's timeout, and its
     * sends skip their own wakes (fill_slot()). */
    signal_main_thread();
    return server;
error:
    connection_error = errno;
    afp_server_remove(server);
    errno = connection_error;
    return NULL;
}
