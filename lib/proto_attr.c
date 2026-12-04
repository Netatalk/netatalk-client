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
 * Part of the protocol layer (afp_*): one call per AFP command.
 * Lane: metadata.
 * Northbound: the mid level.
 * Southbound: the DSI layer.
 */

#include <errno.h>
#include <string.h>
#include <stdlib.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "compat.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "utils.h"

/* RJVB 20140707: someone forgot one ought to check for volume before doing volume->server ...
 * and every time! */

int afp_listextattr(struct afp_volume * volume,
                    unsigned int dirid, unsigned short bitmap,
                    char *pathname, struct afp_extattr_info * info)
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
            uint16_t reqcount;
            uint32_t startindex;
            uint32_t maxreplysize;
        } __attribute__((__packed__)) *request_packet;
        struct afp_server * server = volume->server;
        unsigned int len = sizeof(*request_packet) + sizeof_path_header(
                               volume) + strlen(pathname);
        char *pathptr;
        char *msg = malloc(len);

        if (!msg) {
            log_for_client(NULL, AFPFSD, LOG_WARNING, "Out of memory in afp_listextattr");
            return -1;
        };

        pathptr = msg + (sizeof(*request_packet));

        request_packet = (void *) msg;

        struct dsi_header hdr;

        afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
        memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
        request_packet->command = afpListExtAttrs;
        request_packet->pad = 0;
        request_packet->volid = htons(volume->volid);
        request_packet->dirid = htonl(dirid);
        request_packet->reqcount = 0;
        request_packet->startindex = 0;
        request_packet->bitmap = htons(bitmap);
        request_packet->maxreplysize = htonl(info->maxsize);
        copy_path(volume, pathptr, pathname, strlen(pathname));
        unixpath_to_afppath(volume, pathptr);
        ret = afpc_dsi_send(server, (char *) request_packet, len, DSI_DEFAULT_TIMEOUT,
                            afpListExtAttrs, (void *) info);
        free(msg);
    }

    return ret;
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


int afp_getextattr(struct afp_volume * volume, unsigned int dirid,
                   unsigned short bitmap, unsigned int replysize,
                   const char *pathname, unsigned short namelen, const char *name,
                   struct afp_extattr_info * i)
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
            uint64_t offset;
            uint64_t reqcount;
            uint32_t maxreplysize;
        } __attribute__((__packed__)) *request_packet;
        struct afp_server * server = volume->server;
        unsigned int pathlen = sizeof_path_header(volume) + strlen(pathname);
        unsigned int path_offset = sizeof(*request_packet);
        unsigned int padding = (path_offset + pathlen) & 1;
        unsigned int len = sizeof(*request_packet) + pathlen + padding + 2 + namelen;
        char *p, *p2;
        char *msg = malloc(len);

        if (!msg) {
            log_for_client(NULL, AFPFSD, LOG_WARNING, "Out of memory in afp_getextattr");
            return -1;
        };

        p = msg + sizeof(*request_packet);

        request_packet = (void *) msg;

        struct dsi_header hdr;

        afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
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
        /* Copy path */
        copy_path(volume, p, pathname, strlen(pathname));
        unixpath_to_afppath(volume, p);
        p2 = p + pathlen;

        /* Pad the following EA name field to an even packet offset. */
        if (padding) {
            *p2++ = 0;
        }

        /* EA name: length-prefixed (2 bytes length + name) */
        *((uint16_t *)p2) = htons(namelen);
        memcpy(p2 + 2, name, namelen);
        ret = afpc_dsi_send(server, (char *) request_packet, len, DSI_DEFAULT_TIMEOUT,
                            afpGetExtAttr, (void *) i);
        free(msg);
    }

    return ret;
}

/*!
 * @brief Set an extended attribute's value with FPSetExtAttr
 *
 * The request's own wait grows with the value, at AFP_DATA_BYTES_PER_SECOND.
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
 * @returns the server's AFP result, -1 without a volume, for a NULL value
 *          with a length or when the request cannot be built, -E2BIG for a
 *          request longer than the server's quantum, or afpc_dsi_send_data()'s
 *          error when it fails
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
        /* The packet ends at the value's size; the value goes as data. */
        unsigned int len = sizeof(*request_packet) + pathlen + padding
                           + 2 + namelen + 4;
        uint32_t value_size = htonl(attribdatalen);
        int wait = afpc_dsi_transfer_wait(server, attribdatalen,
                                          AFP_DATA_BYTES_PER_SECOND);
        char *p, *p2;
        char *msg;

        /* afpd drops the connection of a command longer than its
         * quantum. */
        if (server->quantum && (uint64_t) len - sizeof(struct dsi_header)
                + attribdatalen > server->quantum) {
            return -E2BIG;
        }

        msg = malloc(len);

        if (!msg) {
            log_for_client(NULL, AFPFSD, LOG_WARNING, "Out of memory in afp_setextattr");
            return -1;
        };

        p = msg + sizeof(*request_packet);

        request_packet = (void *) msg;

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
        *((uint16_t *)p2) = htons(namelen);
        memcpy(p2 + 2, name, namelen);
        p2 += 2 + namelen;
        /* EA data size (4 bytes), at whatever offset the name leaves */
        memcpy(p2, &value_size, sizeof(value_size));
        ret = afpc_dsi_send_data(server, (char *) request_packet, len,
                                 attribdata, attribdatalen, wait,
                                 afpSetExtAttr, NULL);
        free(msg);
    }

    return ret;
}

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
        char *p, *p2;
        char *msg = malloc(len);

        if (!msg) {
            log_for_client(NULL, AFPFSD, LOG_WARNING, "Out of memory in afp_removeextattr");
            return -1;
        }

        p = msg + sizeof(*request_packet);
        request_packet = (void *) msg;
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
        *((uint16_t *)p2) = htons(namelen);
        memcpy(p2 + 2, name, namelen);
        ret = afpc_dsi_send(server, (char *) request_packet, len, DSI_DEFAULT_TIMEOUT,
                            afpRemoveExtAttr, NULL);
        free(msg);
    }

    return ret;
}
