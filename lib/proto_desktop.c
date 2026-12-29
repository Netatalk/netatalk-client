/*
 *  proto_desktop.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief AFP Desktop database requests and the parsing of their replies
 *
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lane: metadata.
 * Northbound: the mid level's .AppleDouble view.
 * Southbound: the DSI layer.
 */

#include <errno.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "afp_replies.h"
#include "compat.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "utils.h"

/* closedt, addicon, geticoninfo, addappl, removeappl */

/*!
 * @brief Read an icon's bitmap from the desktop database with FPGetIcon
 *
 * @param[in]     volume       volume of the icon, with its desktop open
 * @param[in]     filecreator  the creator the icon is for
 * @param[in]     filetype     the file type the icon is for
 * @param[in]     icontype     the icon's type
 * @param[in]     length       bytes of the bitmap to ask for
 * @param[in,out] icon         the reply's room, maxsize bytes, which receives
 *                             the bitmap
 * @returns the server's AFP result, -1 for a malformed reply or a bitmap
 *          past maxsize, or afpc_dsi_send()'s error
 */
int afp_geticon(struct afp_volume * volume, unsigned int filecreator,
                unsigned int filetype, unsigned char icontype,
                unsigned short length, struct afp_icon * icon)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad1;
        uint16_t dtrefnum;
        uint32_t filecreator;
        uint32_t filetype;
        uint8_t icontype;
        uint8_t pad2;
        uint16_t length;
    } __attribute__((__packed__)) request_packet;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet.dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet.command = afpGetIcon;
    request_packet.pad1 = 0;
    /* I'm not entirely sure these two should be translated */
    request_packet.dtrefnum = htons(volume->dtrefnum);
    request_packet.filecreator = htonl(filecreator);
    request_packet.filetype = htonl(filetype);
    request_packet.icontype = icontype;
    request_packet.pad2 = 0;
    request_packet.length = htons(length);
    return afpc_dsi_send(volume->server, (char *)&request_packet,
                         sizeof(request_packet), afpGetIcon, (void *) icon);
}

int afp_geticon_reply(struct afp_server *server _U_,
                      char *buf, unsigned int size, void *other)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
    } * reply_packet = (void *) buf;
    struct afp_icon * icon = other;
    unsigned int len;

    if (!icon || (icon->maxsize != 0 && !icon->data)
            || size < sizeof(*reply_packet)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "geticon response is malformed (%u bytes)", size);
        return -1;
    }

    if (reply_packet->header.return_code.error_code != kFPNoErr) {
        return reply_packet->header.return_code.error_code;
    }

    len = size - sizeof(*reply_packet);

    /* AFP explicitly permits a reply shorter than the requested length. */
    if (len > icon->maxsize) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "geticon response exceeds capacity (%u > %u)", len,
                       icon->maxsize);
        return -1;
    }

    icon->size = len;
    memcpy(icon->data, buf + sizeof(*reply_packet), len);
    return 0;
}


/*!
 * @brief Set an object's Finder comment with FPAddComment
 *
 * @param[in] volume        volume of the object, with its desktop open
 * @param[in] did           its directory
 * @param[in] pathname      its AFP name in did
 * @param[in] comment       the comment, or NULL with a size of 0
 * @param[in] comment_size  bytes of comment, 255 at most
 * @returns the server's AFP result, -1 for a bad argument, -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_addcomment_sized(struct afp_volume *volume, unsigned int did,
                         const char *pathname, const void *comment,
                         size_t comment_size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t dtrefnum;
        uint32_t dirid;
    } __attribute__((__packed__)) * request_packet;
    size_t path_size;
    size_t len;
    char frame[AFP_FRAME_MAX];
    char *p;

    if (!volume || !pathname || (!comment && comment_size != 0)
            || comment_size > UINT8_MAX) {
        return -1;
    }

    path_size = strlen(pathname);
    len = sizeof(*request_packet) + sizeof_path_header(volume)
          + path_size;

    if (len & 1U) {
        len++;
    }

    len += 1U + comment_size;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    memset(frame, 0, len);
    p = frame + (sizeof(*request_packet));
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpAddComment;
    request_packet->pad = 0;
    request_packet->dtrefnum = htons(volume->dtrefnum);
    request_packet->dirid = htonl(did);
    copy_path(volume, p, pathname, path_size);
    unixpath_to_afppath(volume, p);
    p = frame + sizeof(*request_packet) + sizeof_path_header(volume)
        + path_size;

    if ((p - frame) & 0x1) {
        /* Make sure we're on an even boundary */
        p++;
    }

    *p++ = (uint8_t)comment_size;

    if (comment_size) {
        memcpy(p, comment, comment_size);
    }

    return afpc_dsi_send(volume->server, frame, (int)len, afpAddComment,
                         NULL);
}

/*!
 * @brief Read an object's Finder comment with FPGetComment
 *
 * @param[in]     volume    volume of the object, with its desktop open
 * @param[in]     did       its directory
 * @param[in]     pathname  its AFP name in did
 * @param[in,out] comment   the reply's room, maxsize bytes, which receives
 *                          the comment
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_getcomment(struct afp_volume *volume, unsigned int did,
                   const char *pathname, struct afp_comment * comment)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t dtrefnum;
        uint32_t dirid;
    } __attribute__((__packed__)) * request_packet;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(pathname);
    char frame[AFP_FRAME_MAX];
    char *path;

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    path = frame + (sizeof(*request_packet));
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpGetComment;
    request_packet->pad = 0;
    request_packet->dtrefnum = htons(volume->dtrefnum);
    request_packet->dirid = htonl(did);
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    return afpc_dsi_send(volume->server, frame, len, afpGetComment,
                         (void *) comment);
}

int afp_getcomment_reply(struct afp_server *server _U_,
                         char *buf, unsigned int size, void *other)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint8_t commentlen;
    } __attribute__((__packed__)) * reply_packet = (void *) buf;
    struct afp_comment * comment = other;
    unsigned int len;

    if (!comment || !comment->data || size < sizeof(*reply_packet)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getcomment response is too short (%u bytes)", size);
        return -1;
    }

    if (reply_packet->header.return_code.error_code != kFPNoErr) {
        return reply_packet->header.return_code.error_code;
    }

    len = reply_packet->commentlen;

    if (len > size - sizeof(*reply_packet) || len > comment->maxsize) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getcomment response length is invalid (%u bytes)", len);
        return -1;
    }

    memcpy(comment->data, buf + sizeof(*reply_packet), len);
    comment->size = len;
    return 0;
}

/*!
 * @brief Close a volume's desktop database with FPCloseDT
 *
 * @param[in] server  server of the desktop's session
 * @param[in] refnum  the desktop's reference number, as FPOpenDT gave it
 * @returns the server's AFP result, or afpc_dsi_send()'s error
 */
int afp_closedt(struct afp_server * server, unsigned short refnum)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t refnum;
    } __attribute__((__packed__)) request_packet;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet.dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet.command = afpCloseDT;
    request_packet.pad = 0;
    request_packet.refnum = htons(refnum);
    return afpc_dsi_send(server, (char *) &request_packet,
                         sizeof(request_packet), afpCloseDT, NULL);
}



/*!
 * @brief Open a volume's desktop database with FPOpenDT
 *
 * @param[in]  volume  the volume
 * @param[out] refnum  receives the desktop's reference number
 * @returns the server's AFP result, -1 for a short reply, or
 *          afpc_dsi_send()'s error
 */
int afp_opendt(struct afp_volume *volume, unsigned short *refnum)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
    } __attribute__((__packed__)) request_packet;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet.dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet.command = afpOpenDT;
    request_packet.pad = 0;
    request_packet.volid = htons(volume->volid);
    return afpc_dsi_send(volume->server, (char *) &request_packet,
                         sizeof(request_packet), afpOpenDT, (void *) refnum);
}


int afp_opendt_reply(struct afp_server *server _U_,
                     char *buf, unsigned int size, void *other)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t refnum;
    } __attribute__((__packed__)) * reply_packet = (void *) buf;
    unsigned short *refnum = other;

    if (!refnum || size < sizeof(*reply_packet)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "opendt response is too short (%u bytes)", size);
        return -1;
    }

    if (reply_packet->header.return_code.error_code != kFPNoErr) {
        return reply_packet->header.return_code.error_code;
    }

    *refnum = ntohs(reply_packet->refnum);
    return 0;
}

/*!
 * @brief Read the type and size of one of a creator's icons with FPGetIconInfo
 *
 * @param[in]  volume       volume of the icons, with its desktop open
 * @param[in]  filecreator  the creator the icons are for
 * @param[in]  index        which of its icons, from 1
 * @param[out] info         receives the icon's tag, file type, icon type and
 *                          size
 * @returns the server's AFP result, -1 without a volume or info or for a
 *          short reply, or afpc_dsi_send()'s error
 */
int afp_geticoninfo(struct afp_volume *volume, unsigned int filecreator,
                    unsigned short index, struct afp_icon_info *info)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t dtrefnum;
        uint32_t filecreator;
        uint16_t index;
    } __attribute__((__packed__)) request;
    struct dsi_header hdr;

    if (!volume || !info) {
        return -1;
    }

    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(hdr));
    request.command = afpGetIconInfo;
    request.pad = 0;
    request.dtrefnum = htons(volume->dtrefnum);
    request.filecreator = htonl(filecreator);
    request.index = htons(index);
    return afpc_dsi_send(volume->server, (char *)&request, sizeof(request),
                         afpGetIconInfo, info);
}

int afp_geticoninfo_reply(struct afp_server *server _U_, char *buf,
                          unsigned int size, void *other)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint32_t tag;
        uint32_t filetype;
        uint8_t icontype;
        uint8_t pad;
        uint16_t icon_size;
    } __attribute__((__packed__)) *reply = (const void *)buf;
    struct afp_icon_info *info = other;

    if (!info || size < sizeof(*reply)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "geticoninfo response is too short (%u bytes)", size);
        return -1;
    }

    if (reply->header.return_code.error_code != kFPNoErr) {
        return reply->header.return_code.error_code;
    }

    info->tag = ntohl(reply->tag);
    info->filetype = ntohl(reply->filetype);
    info->icontype = reply->icontype;
    info->size = ntohs(reply->icon_size);
    return 0;
}

/*!
 * @brief Read one of a creator's applications with FPGetAPPL
 *
 * @param[in]  volume       volume of the database, with its desktop open
 * @param[in]  filecreator  the creator the applications are for
 * @param[in]  index        which of its applications, from 1
 * @param[in]  bitmap       the application file's parameters to read
 * @param[out] appl         receives the application's tag, parameters and
 *                          name
 * @returns the server's AFP result, -1 without a volume or appl or for a
 *          malformed reply, or afpc_dsi_send()'s error
 */
int afp_getappl(struct afp_volume *volume, unsigned int filecreator,
                unsigned short index, unsigned short bitmap,
                struct afp_appl *appl)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t dtrefnum;
        uint32_t filecreator;
        uint16_t index;
        uint16_t bitmap;
    } __attribute__((__packed__)) request;
    struct dsi_header hdr;

    if (!volume || !appl) {
        return -1;
    }

    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(hdr));
    request.command = afpGetAPPL;
    request.pad = 0;
    request.dtrefnum = htons(volume->dtrefnum);
    request.filecreator = htonl(filecreator);
    request.index = htons(index);
    request.bitmap = htons(bitmap);
    return afpc_dsi_send(volume->server, (char *)&request, sizeof(request),
                         afpGetAPPL, appl);
}

/*!
 * @brief Parse an FPGetAPPL reply into the application record
 *
 * @param[in]  server  the server, for the dates
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the struct afp_appl to fill
 * @returns 0, or non-zero for an error reply or a malformed one
 */
int afp_getappl_reply(struct afp_server *server, char *buf,
                      unsigned int size, void *other)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t bitmap;
        uint32_t tag;
    } __attribute__((__packed__)) *reply = (const void *)buf;
    struct afp_appl *appl = other;
    unsigned int bitmap;

    if (!appl || size < sizeof(*reply)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getappl response is too short (%u bytes)", size);
        return -1;
    }

    if (reply->header.return_code.error_code != kFPNoErr) {
        return reply->header.return_code.error_code;
    }

    bitmap = ntohs(reply->bitmap);

    if (parse_reply_block(server, buf + sizeof(*reply), size - sizeof(*reply),
                          0, bitmap, 0, &appl->file, appl->name,
                          sizeof(appl->name)) < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getappl response has malformed file parameters");
        return -1;
    }

    appl->bitmap = (uint16_t)bitmap;
    appl->tag = ntohl(reply->tag);
    return 0;
}
