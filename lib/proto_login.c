/*
 *  proto_login.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2007 Derrik Pates <dpates@dsdk12.net>
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief FPLogin, FPLoginExt, FPLoginCont, FPLogout and FPChangePassword
 *
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lane: session.
 * Northbound: the session layer and its login methods.
 * Southbound: the DSI layer.
 */

#include <errno.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_replies.h"
#include "compat.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "utils.h"

/*!
 * @brief Log out with FPLogout, sent without a wait for its reply
 *
 * It starts no reconnect: a dropped connection refuses it.
 *
 * @param[in] server  the server
 * @returns 0 once the frame left whole, AFP_NEVER_LEFT for one that did not
 *          leave or was refused, or -EINVAL for a server removed or not set up
 */
int afp_logout(struct afp_server *server)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
    }  __attribute__((__packed__)) request;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpLogout;
    request.pad = 0;
    return afpc_dsi_send_no_reply(server, (char *) &request, sizeof(request),
                                  afpLogout);
}

int afp_login_reply(struct afp_server *server _U_,
                    char *buf, unsigned int size,
                    void *other)
{
    struct afp_rx_buffer * rx = other;
    struct {
        struct dsi_header header __attribute__((__packed__));
        char userauthinfo[];
    } * afp_login_reply_packet = (void *)buf;
    size -= sizeof(struct dsi_header);

    if (size > 0 && rx != NULL) {
        if (size > rx->maxsize) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "afp_login_reply: Response truncated from %u to %u bytes",
                           size, rx->maxsize);
            size = rx->maxsize;
        }

        memcpy(rx->data, afp_login_reply_packet->userauthinfo, size);
        rx->size = size;
    }

    return 0;
}

/*!
 * @brief Change the user's password with FPChangePassword
 *
 * @param[in]     server            the server
 * @param[in]     ua_name           the UAM's name
 * @param[in]     userauthinfo      the UAM's authentication info
 * @param[in]     userauthinfo_len  bytes of userauthinfo
 * @param[in,out] rx                receives the reply's authentication
 *                                  info, or NULL
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_changepassword(struct afp_server *server, const char *ua_name,
                       char *userauthinfo, unsigned int userauthinfo_len,
                       struct afp_rx_buffer *rx)
{
    char frame[AFP_FRAME_MAX];
    char *p;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
    }  __attribute__((__packed__)) * request;
    unsigned int ua_pascal_len = (unsigned char)strlen(ua_name) + 1;
    /* Pad to even boundary after UAM pascal string */
    unsigned int ua_pad = (ua_pascal_len & 1) ? 1 : 0;
    unsigned int len =
        sizeof(*request) /* DSI Header */
        + ua_pascal_len + ua_pad /* UAM + alignment */
        + userauthinfo_len;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    request = (void *) frame;
    p = frame + (sizeof(*request));
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request->header, &hdr, sizeof(struct dsi_header));
    request->command = afpChangePassword;
    request->pad = 0;
    p += copy_to_pascal(p, ua_name) + 1;

    if (ua_pad) {
        *p++ = 0;
    }

    memcpy(p, userauthinfo, userauthinfo_len);
    return afpc_dsi_send(server, frame, len, afpChangePassword, (void *)rx);
}

int afp_changepassword_reply(struct afp_server *server _U_,
                             char *buf,
                             unsigned int size, void *other)
{
    struct afp_rx_buffer * rx = other;
    struct {
        struct dsi_header header __attribute__((__packed__));
        char userauthinfo[];
    } * afp_changepassword_reply_packet = (void *)buf;
    size -= sizeof(struct dsi_header);

    if (size > 0 && rx != NULL) {
        if (size > rx->maxsize) {
            size = rx->maxsize;
        }

        memcpy(rx->data, afp_changepassword_reply_packet->userauthinfo, size);
        rx->size = size;
    }

    return 0;
}

/*!
 * @brief Log in with FPLogin
 *
 * @param[in]     server            the server
 * @param[in]     ua_name           the UAM's name
 * @param[in]     userauthinfo      the UAM's authentication info, or NULL
 *                                  for none
 * @param[in]     userauthinfo_len  bytes of userauthinfo, 0 for none
 * @param[in,out] rx                receives the reply's authentication
 *                                  info, or NULL
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_login(struct afp_server *server, const char *ua_name,
              char *userauthinfo, unsigned int userauthinfo_len,
              struct afp_rx_buffer *rx)
{
    char frame[AFP_FRAME_MAX];
    char *p;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t command;
    }  __attribute__((__packed__)) * request;
    unsigned int len =
        sizeof(*request) /* DSI Header */
        + (unsigned int)strnlen(server->using_version->av_name, UINT8_MAX) + 1
        + (unsigned int)strnlen(ua_name, UINT8_MAX) + 1
        + userauthinfo_len;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    request = (void *) frame;
    p = frame + (sizeof(*request));
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request->header, &hdr, sizeof(struct dsi_header));
    request->command = afpLogin;
    p += copy_to_pascal(p, server->using_version->av_name) +1;
    p += copy_to_pascal(p, ua_name) +1;

    /* The guest UAM has no info, and memcpy() takes no NULL source. */
    if (userauthinfo_len > 0) {
        memcpy(p, userauthinfo, userauthinfo_len);
    }

    return afpc_dsi_send(server, frame, len, afpLogin, (void *)rx);
}


/*!
 * @brief Log in with FPLoginExt, the AFP 3 login, naming the user in UTF-8
 *
 * @param[in]     server            the server
 * @param[in]     ua_name           the UAM's name
 * @param[in]     username          the user's name
 * @param[in]     userauthinfo      the UAM's authentication info
 * @param[in]     userauthinfo_len  bytes of userauthinfo
 * @param[in,out] rx                receives the reply's authentication
 *                                  info, or NULL
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_loginext(struct afp_server *server, const char *ua_name,
                 const char *username,
                 char *userauthinfo, unsigned int userauthinfo_len,
                 struct afp_rx_buffer *rx)
{
    char frame[AFP_FRAME_MAX];
    char *p;
    uint16_t name_len;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t flags;
    }  __attribute__((__packed__)) * request;
    unsigned int user_len = (unsigned int)strnlen(username, AFP_MAX_USERNAME_LEN);
    /* Compute offset from start of AFP payload to end of Pathname,
     * to determine if a pad byte is needed for even alignment. */
    unsigned int ver_pascal_len = (unsigned int)strnlen(
                                      server->using_version->av_name, UINT8_MAX) + 1;
    unsigned int uam_pascal_len = (unsigned int)strnlen(ua_name, UINT8_MAX) + 1;
    unsigned int pre_authinfo_len =
        1 + 1 + 2            /* command + pad + flags */
        + ver_pascal_len      /* Version (Pascal string) */
        + uam_pascal_len      /* UAM (Pascal string) */
        + 1 + 2 + user_len   /* Username: type(1) + len(2) + data */
        + 1 + 2;             /* Pathname: type(1) + len(2), empty */
    unsigned int path_pad = (pre_authinfo_len & 1) ? 1 : 0;
    unsigned int len =
        sizeof(*request)
        + ver_pascal_len
        + uam_pascal_len
        + 1 + 2 + user_len
        + 1 + 2
        + path_pad
        + userauthinfo_len;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    memset(frame, 0, len);
    request = (void *)frame;
    p = frame + sizeof(*request);
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request->header, &hdr, sizeof(struct dsi_header));
    request->command = afpLoginExt;
    request->pad = 0;
    request->flags = 0;
    p += copy_to_pascal(p, server->using_version->av_name) + 1;
    p += copy_to_pascal(p, ua_name) + 1;
    /* Username: Type-3 UTF-8 encoding. The names before leave each length
     * at any offset, so it is copied in. */
    *p++ = 3; /* type = UTF-8 */
    name_len = htons((uint16_t)user_len);
    memcpy(p, &name_len, sizeof(name_len));
    p += 2;
    memcpy(p, username, user_len);
    p += user_len;
    /* Pathname: Type-3, empty */
    *p++ = 3;
    name_len = 0;
    memcpy(p, &name_len, sizeof(name_len));
    p += 2;

    /* Pad to even boundary if needed */
    if (path_pad) {
        *p++ = 0;
    }

    /* UserAuthInfo */
    memcpy(p, userauthinfo, userauthinfo_len);
    return afpc_dsi_send(server, frame, len, afpLoginExt, (void *)rx);
}


/*!
 * @brief Go on with a login with FPLoginCont
 *
 * @param[in]     server            the server
 * @param[in]     id                the login's ID, from the server's reply
 * @param[in]     userauthinfo      the UAM's authentication info
 * @param[in]     userauthinfo_len  bytes of userauthinfo
 * @param[in,out] rx                receives the reply's authentication
 *                                  info, or NULL
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_logincont(struct afp_server *server, unsigned short id,
                  char *userauthinfo, unsigned int userauthinfo_len,
                  struct afp_rx_buffer *rx)
{
    char frame[AFP_FRAME_MAX];
    char *p;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t id;
    } __attribute__((__packed__)) * request;
    unsigned int len =
        sizeof(*request) /* DSI header */
        + userauthinfo_len;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    memset(frame, 0, len);
    request = (void *)frame;
    p = frame + sizeof(*request);
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request->header, &hdr, sizeof(struct dsi_header));
    request->command = afpLoginCont;
    request->id = htons(id);
    memcpy(p, userauthinfo, userauthinfo_len);
    return afpc_dsi_send(server, frame, len, afpLoginCont, (void *)rx);
}
