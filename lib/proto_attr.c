/*
 *  proto_attr.c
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
 * @brief FPListExtAttrs, FPGetExtAttr, FPSetExtAttr and FPRemoveExtAttr
 *
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lane: metadata.
 * Northbound: the mid level.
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

/* RJVB 20140707: someone forgot one ought to check for volume before doing volume->server ...
 * and every time! */

/*!
 * @brief List an object's extended attributes with FPListExtAttrs
 *
 * @param[in]     volume    the object's volume, or NULL
 * @param[in]     dirid     the directory the path starts from
 * @param[in]     bitmap    kXAttrNoFollow, or 0
 * @param[in]     pathname  the object's path
 * @param[in,out] info      the reply's room, maxsize bytes, which receives
 *                          the names
 * @returns the server's AFP result, -1 without a volume, -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_listextattr(struct afp_volume * volume,
                    unsigned int dirid, unsigned short bitmap,
                    const char *pathname, struct afp_extattr_info * info)
{
    char frame[AFP_FRAME_MAX];
    int len;

    if (!volume) {
        return -1;
    }

    len = afp_listextattr_request(volume, dirid, bitmap, pathname,
                                  info->maxsize, frame, sizeof(frame));
    return len < 0 ? len : afpc_dsi_send(volume->server, frame, len,
                                         afpListExtAttrs, (void *) info);
}

/*!
 * @brief Build an FPListExtAttrs request in a caller's frame
 *
 * @param[in]  volume    the object's volume
 * @param[in]  dirid     the directory the path starts from
 * @param[in]  bitmap    kXAttrNoFollow, or 0
 * @param[in]  pathname  the object's path
 * @param[in]  maxsize   the reply's room
 * @param[out] frame     receives the request
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG for a frame too small
 */
int afp_listextattr_request(struct afp_volume *volume, unsigned int dirid,
                            unsigned short bitmap, const char *pathname,
                            unsigned int maxsize, char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t bitmap;
        uint16_t reqcount;
        uint32_t startindex;
        uint32_t maxreplysize;
    } __attribute__((__packed__)) *request_packet;
    size_t len = sizeof(*request_packet) + sizeof_path_header(volume)
                 + strlen(pathname);
    struct dsi_header hdr;
    char *pathptr;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    pathptr = frame + (sizeof(*request_packet));
    request_packet = (void *) frame;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpListExtAttrs;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    request_packet->reqcount = 0;
    request_packet->startindex = 0;
    request_packet->bitmap = htons(bitmap);
    request_packet->maxreplysize = htonl(maxsize);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);
    return (int) len;
}

int afp_listextattrs_reply(struct afp_server *server _U_,
                           char *buf,
                           unsigned int size, void *x)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t reserved;
        uint32_t datalength;
        char data[];
    } __attribute__((__packed__)) * reply = (void *) buf;
    struct afp_extattr_info * i = x;
    unsigned int datalength;
    unsigned int available;
    unsigned int len;

    if (!i) {
        return 0;
    }

    i->size = 0;
    i->copied = 0;

    if (size < sizeof(struct dsi_header)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Short ListExtAttrs reply header: %u byte(s)", size);
        return 0;
    }

    /* Check for error before parsing reply data */
    if (reply->header.return_code.error_code != 0) {
        return 0;  /* DSI extracts error_code from header automatically */
    }

    if (size < sizeof(*reply)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Short ListExtAttrs reply: %u byte(s)", size);
        return 0;
    }

    datalength = ntohl(reply->datalength);
    available = size - sizeof(*reply);
    len = min(i->maxsize, min(datalength, available));

    if (datalength > available) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Truncated ListExtAttrs reply: declared=%u available=%u",
                       datalength, available);
    }

    i->size = datalength;
    i->copied = len;

    if (len > 0) {
        memcpy(i->data, reply->data, len);
    }

    return 0;
}

int afp_getextattr_reply(struct afp_server *server _U_,
                         char *buf,
                         unsigned int size, void *x)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t bitmap;
        uint32_t datalength;
        char data[];
    } __attribute__((__packed__)) * reply = (void *) buf;
    struct afp_extattr_info * i = x;
    unsigned int datalength;
    unsigned int available;
    unsigned int len;

    if (i) {
        i->size = 0;
        i->copied = 0;
    }

    if (size < sizeof(struct dsi_header)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Short GetExtAttr reply header: %u byte(s)", size);
        return 0;
    }

    /* Check for error before parsing reply data */
    if (reply->header.return_code.error_code != 0) {
        return 0;  /* DSI extracts error_code from header automatically */
    }

    if (i) {
        if (size < sizeof(*reply)) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Short GetExtAttr reply: %u byte(s)", size);
            return 0;
        }

        datalength = ntohl(reply->datalength);
        available = size - sizeof(*reply);
        len = min(i->maxsize, min(datalength, available));

        if (datalength > available) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Truncated GetExtAttr reply: declared=%u available=%u",
                           datalength, available);
        }

        i->size = datalength;
        i->copied = len;

        if (len > 0) {
            memcpy(i->data, reply->data, len);
        }
    }

    return 0;
}


/*!
 * @brief Read an extended attribute's value with FPGetExtAttr
 *
 * @param[in]     volume     the object's volume, or NULL
 * @param[in]     dirid      the directory the path starts from
 * @param[in]     bitmap     kXAttrNoFollow, or 0
 * @param[in]     replysize  the most bytes of value the reply may carry
 * @param[in]     pathname   the object's path
 * @param[in]     namelen    bytes of name
 * @param[in]     name       the attribute's name
 * @param[in,out] i          the reply's room, maxsize bytes, which receives
 *                           the value
 * @returns the server's AFP result, -1 without a volume, -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_getextattr(struct afp_volume * volume, unsigned int dirid,
                   unsigned short bitmap, unsigned int replysize,
                   const char *pathname, unsigned short namelen, const char *name,
                   struct afp_extattr_info * i)
{
    char frame[AFP_FRAME_MAX];
    int len;

    if (!volume) {
        return -1;
    }

    len = afp_getextattr_request(volume, dirid, bitmap, replysize, pathname,
                                 namelen, name, frame, sizeof(frame));
    return len < 0 ? len : afpc_dsi_send(volume->server, frame, len,
                                         afpGetExtAttr, (void *) i);
}

/*!
 * @brief Build an FPGetExtAttr request in a caller's frame
 *
 * @param[in]  volume     the object's volume
 * @param[in]  dirid      the directory the path starts from
 * @param[in]  bitmap     kXAttrNoFollow, or 0
 * @param[in]  replysize  the reply's room, 0 to ask the value's length
 * @param[in]  pathname   the object's path
 * @param[in]  namelen    bytes of name
 * @param[in]  name       the attribute's name
 * @param[out] frame      receives the request
 * @param[in]  size       bytes of frame
 * @returns the request's length, or -ENAMETOOLONG for a frame too small
 */
int afp_getextattr_request(struct afp_volume *volume, unsigned int dirid,
                           unsigned short bitmap, unsigned int replysize,
                           const char *pathname, unsigned short namelen,
                           const char *name, char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t bitmap;
        uint64_t offset;
        uint64_t reqcount;
        uint32_t maxreplysize;
    } __attribute__((__packed__)) *request_packet;
    unsigned int pathlen = sizeof_path_header(volume) + strlen(pathname);
    unsigned int path_offset = sizeof(*request_packet);
    unsigned int padding = (path_offset + pathlen) & 1;
    unsigned int len = sizeof(*request_packet) + pathlen + padding + 2
                       + namelen;
    uint16_t wire_namelen = htons(namelen);
    struct dsi_header hdr;
    char *p, *p2;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    p = frame + sizeof(*request_packet);
    request_packet = (void *) frame;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpGetExtAttr;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    request_packet->bitmap = htons(bitmap);
    request_packet->offset = hton64(0);
    /* Reserved by the AFP specification; clients must send -1. */
    request_packet->reqcount = UINT64_MAX;
    request_packet->maxreplysize = htonl(replysize);
    copy_path(volume, p, pathname, strlen(pathname));
    unixpath_to_afppath(volume, p);
    p2 = p + pathlen;

    /* Pad the following EA name field to an even packet offset. */
    if (padding) {
        *p2++ = 0;
    }

    /* EA name: length-prefixed (2 bytes length + name) */
    memcpy(p2, &wire_namelen, sizeof(wire_namelen));
    memcpy(p2 + 2, name, namelen);
    return (int) len;
}

/*!
 * @brief Set an extended attribute's value with FPSetExtAttr
 *
 * @param[in] volume         the object's volume, or NULL
 * @param[in] dirid          the directory the path starts from
 * @param[in] bitmap         kXAttrNoFollow, kXAttrCreate and kXAttrReplace,
 *                           or 0
 * @param[in] offset         where the value goes in the attribute, 0
 * @param[in] pathname       the object's path
 * @param[in] namelen        bytes of name
 * @param[in] name           the attribute's name
 * @param[in] attribdatalen  bytes of the value
 * @param[in] attribdata     the value, or NULL with a length of 0
 * @returns the AFP result, -1 for no volume or a NULL value with a length,
 *          -E2BIG past the server's quantum, -ENAMETOOLONG or the send's error
 */
int afp_setextattr(struct afp_volume * volume, unsigned int dirid,
                   unsigned short bitmap, uint64_t offset, const char *pathname,
                   unsigned short namelen, const char *name,
                   unsigned int attribdatalen, const char *attribdata)
{
    int ret = -1;

    if (attribdata == NULL && attribdatalen > 0) {
        return -1;
    }

    if (volume) {
        struct {
            struct dsi_header dsi_header __attribute__((__packed__));
            uint8_t command;
            uint8_t pad;
            uint16_t volid;
            uint32_t dirid;
            uint16_t bitmap;
            uint64_t offset;
        } __attribute__((__packed__)) *request_packet;
        struct afp_server * server = volume->server;
        unsigned int pathlen = sizeof_path_header(volume) + strlen(pathname);
        unsigned int path_offset = sizeof(*request_packet);
        unsigned int padding = (path_offset + pathlen) & 1;
        unsigned int quantum = __atomic_load_n(&server->quantum,
                                               __ATOMIC_RELAXED);
        /* The packet ends at the value's size; the value goes as data. */
        unsigned int len = sizeof(*request_packet) + pathlen + padding
                           + 2 + namelen + 4;
        uint32_t value_size = htonl(attribdatalen);
        uint16_t wire_namelen = htons(namelen);
        char frame[AFP_FRAME_MAX];
        char *p, *p2;

        /* afpd drops the connection of a command longer than its
         * quantum. */
        if (quantum && (uint64_t) len - sizeof(struct dsi_header)
                + attribdatalen > quantum) {
            return -E2BIG;
        }

        if (len > sizeof(frame)) {
            return -ENAMETOOLONG;
        }

        p = frame + sizeof(*request_packet);
        request_packet = (void *) frame;
        struct dsi_header hdr;
        afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
        memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
        request_packet->command = afpSetExtAttr;
        request_packet->pad = 0;
        request_packet->volid = htons(volume->volid);
        request_packet->dirid = htonl(dirid);
        request_packet->bitmap = htons(bitmap);
        request_packet->offset = hton64(offset);
        /* Copy path */
        copy_path(volume, p, pathname, strlen(pathname));
        unixpath_to_afppath(volume, p);
        p2 = p + pathlen;

        /* Pad the following EA name field to an even packet offset. */
        if (padding) {
            *p2++ = 0;
        }

        /* EA name: length-prefixed (2 bytes length + name) */
        memcpy(p2, &wire_namelen, sizeof(wire_namelen));
        memcpy(p2 + 2, name, namelen);
        p2 += 2 + namelen;
        /* EA data size (4 bytes), at whatever offset the name leaves */
        memcpy(p2, &value_size, sizeof(value_size));
        ret = afpc_dsi_send_data(server, frame, len, attribdata,
                                 attribdatalen, afpSetExtAttr, NULL);
    }

    return ret;
}

/*!
 * @brief Remove an extended attribute with FPRemoveExtAttr
 *
 * @param[in] volume    the object's volume, or NULL
 * @param[in] dirid     the directory the path starts from
 * @param[in] bitmap    kXAttrNoFollow, or 0
 * @param[in] pathname  the object's path
 * @param[in] namelen   bytes of name
 * @param[in] name      the attribute's name
 * @returns the server's AFP result, -1 without a volume, -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_removeextattr(struct afp_volume * volume, unsigned int dirid,
                      unsigned short bitmap, const char *pathname,
                      unsigned short namelen, const char *name)
{
    int ret = -1;

    if (volume) {
        struct {
            struct dsi_header dsi_header __attribute__((__packed__));
            uint8_t command;
            uint8_t pad;
            uint16_t volid;
            uint32_t dirid;
            uint16_t bitmap;
        } __attribute__((__packed__)) *request_packet;
        struct afp_server * server = volume->server;
        unsigned int pathlen = sizeof_path_header(volume) + strlen(pathname);
        unsigned int path_offset = sizeof(*request_packet);
        unsigned int padding = (path_offset + pathlen) & 1;
        unsigned int len = sizeof(*request_packet) + pathlen + padding + 2 + namelen;
        uint16_t wire_namelen = htons(namelen);
        char frame[AFP_FRAME_MAX];
        char *p, *p2;

        if (len > sizeof(frame)) {
            return -ENAMETOOLONG;
        }

        p = frame + sizeof(*request_packet);
        request_packet = (void *) frame;
        struct dsi_header hdr;
        afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
        memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
        request_packet->command = afpRemoveExtAttr;
        request_packet->pad = 0;
        request_packet->volid = htons(volume->volid);
        request_packet->dirid = htonl(dirid);
        request_packet->bitmap = htons(bitmap);
        /* Copy path */
        copy_path(volume, p, pathname, strlen(pathname));
        unixpath_to_afppath(volume, p);
        p2 = p + pathlen;

        /* Pad the following EA name field to an even packet offset. */
        if (padding) {
            *p2++ = 0;
        }

        /* EA name: length-prefixed (2 bytes length + name) */
        memcpy(p2, &wire_namelen, sizeof(wire_namelen));
        memcpy(p2 + 2, name, namelen);
        ret = afpc_dsi_send(server, frame, len, afpRemoveExtAttr, NULL);
    }

    return ret;
}
