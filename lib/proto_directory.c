/*
 *  proto_directory.c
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
 * @brief AFP requests that create a directory, move, rename, exchange or
 *        enumerate, and the parsers of the replies that carry data
 *
 * Part of the protocol layer (afp_*): calls that send AFP requests.
 * Lanes: metadata, directory.
 * Northbound: the low and mid levels.
 * Southbound: the DSI layer.
 */

#include <string.h>
#include <stdlib.h>
#include <limits.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "afp_replies.h"
#include "compat.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "utils.h"

typedef struct reply_entry {
    uint8_t size;
    uint8_t isdir;
} __attribute__((__packed__)) reply_entry;

typedef struct ext2_reply_entry {
    uint16_t size;
    uint8_t isdir;
    uint8_t pad;
} __attribute__((__packed__)) ext2_reply_entry;

/* FPEnumerate and FPEnumerateExt carry MaxReplySize in a legacy signed
 * 16-bit field.  Classic AFP servers reject 0x8000 and above, so keep the
 * common cap within INT16_MAX even though the local receive buffer is larger.
 */
#define AFP_ENUMERATE_MAX_REPLY_SIZE INT16_MAX

/* The file and directory bitmaps and the entry count open an enumerate
 * reply. The offered MaxReplySize excludes them, so a server's reply that
 * counts them outside MaxReplySize still fits the receive buffer. */
#define AFP_ENUMERATE_REPLY_HEADER_BYTES 6

/*!
 * @brief Compute how many bytes of entries an enumerate reply may carry
 *
 * @param[in] server  server whose receive buffer takes the reply
 * @returns the receive buffer less the DSI header and the reply's own
 *          header, 0 when the buffer holds no more
 */
static unsigned int enumerate_max_payload(struct afp_server *server)
{
    const int reserved = sizeof(struct dsi_header)
                         + AFP_ENUMERATE_REPLY_HEADER_BYTES;

    if (server->bufsize <= reserved) {
        return 0;
    }

    return server->bufsize - reserved;
}

/*!
 * @brief Compute the reply size FPEnumerate and FPEnumerateExt may offer
 *
 * Their MaxReplySize field is a signed 16-bit value.
 *
 * @param[in] server  server whose receive buffer takes the reply
 * @returns enumerate_max_payload(), capped at AFP_ENUMERATE_MAX_REPLY_SIZE
 */
static unsigned int enumerate_max_reply_size(struct afp_server *server)
{
    unsigned int max_payload = enumerate_max_payload(server);
    return min(AFP_ENUMERATE_MAX_REPLY_SIZE, max_payload);
}

/*!
 * @brief Swap two files' contents with FPExchangeFiles
 *
 * @param[in] volume    volume of both files
 * @param[in] src_did   directory of the first
 * @param[in] dst_did   directory of the second
 * @param[in] src_path  AFP name of the first in src_did
 * @param[in] dst_path  AFP name of the second in dst_did
 * @returns the server's AFP result, afpc_dsi_send()'s error when the request
 *          fails, or -1 without memory for the request
 */
int afp_exchangefiles(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      char *src_path, char *dst_path)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t src_did;
        uint32_t dst_did;
    } __attribute__((__packed__)) * request_packet;
    char *p;
    char *msg;
    struct afp_server * server = volume->server;
    size_t slen = src_path ? strnlen(src_path, AFP_MAX_UTF8_PATH_STORAGE) : 0;
    size_t dlen = dst_path ? strnlen(dst_path, AFP_MAX_UTF8_PATH_STORAGE) : 0;
    unsigned short header_len = sizeof_path_header(volume);
    size_t len = sizeof(*request_packet) + (2 * header_len) + slen + dlen;
    int ret;

    if ((msg = malloc(len)) == NULL) {
        return -1;
    }

    request_packet = (void *) msg;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpExchangeFiles;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->src_did = htonl(src_did);
    request_packet->dst_did = htonl(dst_did);
    p = msg + sizeof(*request_packet);
    copy_path(volume, p, src_path, slen);
    unixpath_to_afppath(volume, p);
    p += header_len + slen;
    copy_path(volume, p, dst_path, dlen);
    unixpath_to_afppath(volume, p);
    ret = afpc_dsi_send(server, msg, (int)len, DSI_DEFAULT_TIMEOUT,
                        afpExchangeFiles,
                        NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Move an object, renaming it, with FPMoveAndRename
 *
 * @param[in] volume    volume of the object
 * @param[in] src_did   its directory
 * @param[in] dst_did   the directory it moves to
 * @param[in] src_path  AFP name of the object in src_did
 * @param[in] dst_path  AFP name of a folder in dst_did to move into, or
 *                      NULL
 * @param[in] new_name  the name it takes
 * @returns the server's AFP result, afpc_dsi_send()'s error when the request
 *          fails, or -1 without memory for the request
 */
int afp_moveandrename(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      char *src_path, char *dst_path, char *new_name)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t src_did;
        uint32_t dst_did;
    } __attribute__((__packed__)) * request_packet;
    char *p;
    char *msg;
    struct afp_server * server = volume->server;
    size_t len;
    size_t dlen = 0, slen = 0, nlen = 0;
    int ret;
    unsigned short header_len = sizeof_path_header(volume);
    char null_path[255];

    if (dst_path == NULL) {
        null_path[0] = '\0';
        dlen = 0;
        dst_path = null_path;
    } else {
        dlen = strlen(dst_path);
    }

    if (src_path) {
        slen = strlen(src_path);
    }

    if (new_name) {
        nlen = strlen(new_name);
    }

    len = sizeof(*request_packet) +
          (3 * header_len) +
          dlen + slen + nlen;

    if ((msg = malloc(len)) == NULL) {
        return -1;
    }

    request_packet = (void *) msg;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpMoveAndRename;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->src_did = htonl(src_did);
    request_packet->dst_did = htonl(dst_did);
    p = msg + sizeof(*request_packet);
    copy_path(volume, p, src_path, slen);
    unixpath_to_afppath(volume, p);
    p += sizeof_path_header(volume) + slen;
    copy_path(volume, p, dst_path, dlen);
    unixpath_to_afppath(volume, p);
    p += sizeof_path_header(volume) + dlen;
    copy_path(volume, p, new_name, nlen);
    unixpath_to_afppath(volume, p);
    ret = afpc_dsi_send(server, msg, (int)len, DSI_DEFAULT_TIMEOUT,
                        afpMoveAndRename,
                        NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Rename an object within its directory with FPRename
 *
 * @param[in] volume     volume of the object
 * @param[in] dirid      its directory
 * @param[in] path_from  its AFP name
 * @param[in] path_to    the AFP name it takes
 * @returns the server's AFP result, afpc_dsi_send()'s error when the request
 *          fails, or -1 without memory for the request
 */
int afp_rename(struct afp_volume *volume,
               unsigned int dirid,
               char *path_from, char *path_to)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
    } __attribute__((__packed__)) * request_packet;
    char *pathfromptr, *pathtoptr;
    char *msg;
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(path_from) +
                       sizeof_path_header(volume) + strlen(path_to);
    int ret;

    if ((msg = malloc(len)) == NULL) {
        return -1;
    }

    request_packet = (void *) msg;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpRename;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    pathfromptr = msg + sizeof(*request_packet);
    copy_path(volume, pathfromptr, path_from, strlen(path_from));
    unixpath_to_afppath(volume, pathfromptr);
    pathtoptr = pathfromptr + sizeof_path_header(volume) + strlen(path_from);
    copy_path(volume, pathtoptr, path_to, strlen(path_to));
    unixpath_to_afppath(volume, pathtoptr);
    ret = afpc_dsi_send(server, msg, len, DSI_DEFAULT_TIMEOUT, afpRename, NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Create a folder with FPCreateDir
 *
 * @param[in]  volume    volume of the folder
 * @param[in]  dirid     its parent's directory ID
 * @param[in]  pathname  its AFP name in dirid
 * @param[out] did_p     receives the new folder's ID from a reply, 0 from
 *                       a reply without one
 * @returns the server's AFP result, afpc_dsi_send()'s error when the request
 *          fails, or -1 without memory for the request
 */
int afp_createdir(struct afp_volume * volume, unsigned int dirid,
                  const char *pathname, unsigned int *did_p)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
    } __attribute__((__packed__)) * request_packet;
    char *pathptr;
    char *msg;
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(pathname);
    int ret;

    if ((msg = malloc(len)) == NULL) {
        return -1;
    }

    pathptr = msg + sizeof(*request_packet);
    request_packet = (void *) msg;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCreateDir;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);
    ret = afpc_dsi_send(server, msg, len, DSI_DEFAULT_TIMEOUT,
                        afpCreateDir, (void *)did_p);
    free(msg);
    return ret;
}

/*!
 * @brief Read the new directory's ID from an FPCreateDir reply
 *
 * @param[in]  server  unused
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   unsigned int, receives the ID, or 0 without one
 * @returns 0, or non-zero for an error reply or one too short for the ID
 */
int afp_createdir_reply(struct afp_server *server _U_,
                        char *buf, unsigned int size, void *other)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint32_t did;
    } __attribute__((__packed__)) * reply_packet = (void *) buf;
    unsigned int *did_p = other;
    *did_p = 0;

    if (reply_packet->header.return_code.error_code) {
        return reply_packet->header.return_code.error_code;
    }

    if (size < sizeof(*reply_packet)) {
        return -1;
    }

    *did_p = ntohl(reply_packet->did);
    return 0;
}

/*!
 * @brief Parse an enumerate reply's entries into a listing
 *
 * A malformed entry, a name too long or a page the listing cannot hold
 * drops the whole page.
 *
 * @param[in]     server  server of the session
 * @param[in]     buf     the reply, DSI header first
 * @param[in]     size    bytes of buf
 * @param[in]     ext     1 for the FPEnumerateExt and FPEnumerateExt2
 *                        entry header, 0 for FPEnumerate's
 * @param[in,out] l       the listing the entries join
 * @returns 0, or non-zero for an error reply or a malformed one
 */
static int enumerate_reply(struct afp_server *server, char *buf,
                           unsigned int size, int ext, struct afp_listing *l)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint16_t reqcount;
    } __attribute__((__packed__)) * reply = (void *) buf;
    const char *p = buf + sizeof(*reply);
    const char *max = buf + size;
    size_t header = ext ? sizeof(ext2_reply_entry) : sizeof(reply_entry);
    uint32_t count = l->count;
    uint32_t pool_used = l->pool_used;
    int i;

    if (size < sizeof(reply->dsi_header)) {
        return -1;
    }

    if (reply->dsi_header.return_code.error_code) {
        return reply->dsi_header.return_code.error_code;
    }

    if (size < sizeof(*reply)) {
        return -1;
    }

    for (i = 0; i < ntohs(reply->reqcount); i++) {
        struct afp_dirent *e;
        unsigned int entry_size;
        unsigned char isdir;
        char *name;

        if ((size_t)(max - p) < header) {
            goto malformed;
        }

        if (ext) {
            const ext2_reply_entry *entry = (const void *) p;
            entry_size = ntohs(entry->size);
            isdir = entry->isdir;
        } else {
            const reply_entry *entry = (const void *) p;
            entry_size = entry->size;
            isdir = entry->isdir;
        }

        if (entry_size < header || (size_t)(max - p) < entry_size
                || afp_listing_reserve(l, 1, AFPC_MAX_NAME_BYTES) < 0) {
            goto malformed;
        }

        e = &l->entries[l->count];
        name = l->pool + l->pool_used;

        if (parse_reply_block(server, p + header, entry_size - header, isdir,
                              ntohs(reply->filebitmap),
                              ntohs(reply->dirbitmap), e, name,
                              AFPC_MAX_NAME_BYTES) < 0) {
            goto malformed;
        }

        afp_listing_commit(l);
        p += entry_size;
    }

    l->reply_size = size;
    return 0;
malformed:
    l->count = count;
    l->pool_used = pool_used;
    return -1;
}

/*!
 * @brief Parse an FPEnumerate reply into the listing other points at
 *
 * @param[in]     server  server of the session
 * @param[in]     buf     the reply, DSI header first
 * @param[in]     size    bytes of buf
 * @param[in,out] other   the struct afp_listing the entries join
 * @returns enumerate_reply()'s result
 */
int afp_enumerate_reply(struct afp_server *server, char *buf,
                        unsigned int size, void *other)
{
    return enumerate_reply(server, buf, size, 0, other);
}

/*!
 * @brief Parse an FPEnumerateExt or FPEnumerateExt2 reply into a listing
 *
 * The two commands share the entry header.
 *
 * @param[in]     server  server of the session
 * @param[in]     buf     the reply, DSI header first
 * @param[in]     size    bytes of buf
 * @param[in,out] other   the struct afp_listing the entries join
 * @returns enumerate_reply()'s result
 */
int afp_enumerateext2_reply(struct afp_server *server, char *buf,
                            unsigned int size, void *other)
{
    return enumerate_reply(server, buf, size, 1, other);
}

/*!
 * @brief List a page of a directory with FPEnumerate
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       its parent's ID
 * @param[in]     filebitmap  parameters to read for a file
 * @param[in]     dirbitmap   parameters to read for a directory
 * @param[in]     reqcount    entries asked for
 * @param[in]     startindex  index of the first, from 1
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[in,out] l           the listing the page's entries join
 * @returns the server's AFP result, kFPObjectNotFound past the last entry,
 *          afpc_dsi_send()'s error when the request fails, or -1 without
 *          memory for the request or the listing, or for a malformed reply
 */
int afp_enumerate(
    struct afp_volume * volume,
    unsigned int dirid,
    unsigned int filebitmap, unsigned int dirbitmap,
    unsigned short reqcount,
    unsigned short startindex,
    const char *pathname,
    struct afp_listing *l)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint16_t reqcount;
        uint16_t startindex;
        uint16_t maxreplysize;
    } __attribute__((__packed__)) * afp_enumerate_request_packet;
    unsigned short len;
    char *data;
    int rc;
    struct afp_server * server = volume->server;
    char *path;
    len = sizeof_path_header(volume) + strlen(pathname) +
          sizeof(*afp_enumerate_request_packet);

    if ((data = malloc(len)) == NULL) {
        return -1;
    }

    path = data + sizeof(*afp_enumerate_request_packet);
    afp_enumerate_request_packet = (void *) data;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&afp_enumerate_request_packet->dsi_header, &hdr,
           sizeof(struct dsi_header));
    afp_enumerate_request_packet->command = afpEnumerate;
    afp_enumerate_request_packet->pad = 0;
    afp_enumerate_request_packet->volid = htons(volume->volid);
    afp_enumerate_request_packet->dirid = htonl(dirid);
    afp_enumerate_request_packet->filebitmap = htons(filebitmap);
    afp_enumerate_request_packet->dirbitmap = htons(dirbitmap);
    afp_enumerate_request_packet->reqcount = htons(reqcount);
    afp_enumerate_request_packet->startindex = htons(startindex);
    afp_enumerate_request_packet->maxreplysize =
        htons((uint16_t)enumerate_max_reply_size(server));
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    rc = afpc_dsi_send(server, data, len, DSI_DEFAULT_TIMEOUT,
                       afpEnumerate, l);
    free(data);
    return rc;
}

/*!
 * @brief List a page of a directory with FPEnumerateExt
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       its parent's ID
 * @param[in]     filebitmap  parameters to read for a file
 * @param[in]     dirbitmap   parameters to read for a directory
 * @param[in]     reqcount    entries asked for
 * @param[in]     startindex  index of the first, from 1
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[in,out] l           the listing the page's entries join
 * @returns the server's AFP result, kFPObjectNotFound past the last entry,
 *          afpc_dsi_send()'s error when the request fails, or -1 without
 *          memory for the request or the listing, or for a malformed reply
 */
int afp_enumerateext(
    struct afp_volume * volume,
    unsigned int dirid,
    unsigned int filebitmap, unsigned int dirbitmap,
    unsigned short reqcount,
    unsigned short startindex,
    const char *pathname,
    struct afp_listing *l)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint16_t reqcount;
        uint16_t startindex;
        uint16_t maxreplysize;
    } __attribute__((__packed__)) * afp_enumerateext_request_packet;
    unsigned short len;
    char *data;
    int rc;
    struct afp_server * server = volume->server;
    char *path;
    len = sizeof_path_header(volume) + strlen(pathname) +
          sizeof(*afp_enumerateext_request_packet);

    if ((data = malloc(len)) == NULL) {
        return -1;
    }

    path = data + sizeof(*afp_enumerateext_request_packet);
    afp_enumerateext_request_packet = (void *) data;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&afp_enumerateext_request_packet->dsi_header, &hdr,
           sizeof(struct dsi_header));
    afp_enumerateext_request_packet->command = afpEnumerateExt;
    afp_enumerateext_request_packet->pad = 0;
    afp_enumerateext_request_packet->volid = htons(volume->volid);
    afp_enumerateext_request_packet->dirid = htonl(dirid);
    afp_enumerateext_request_packet->filebitmap = htons(filebitmap);
    afp_enumerateext_request_packet->dirbitmap = htons(dirbitmap);
    afp_enumerateext_request_packet->reqcount = htons(reqcount);
    afp_enumerateext_request_packet->startindex = htons(startindex);
    afp_enumerateext_request_packet->maxreplysize =
        htons((uint16_t)enumerate_max_reply_size(server));
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    rc = afpc_dsi_send(server, data, len, DSI_DEFAULT_TIMEOUT,
                       afpEnumerateExt, l);
    free(data);
    return rc;
}

/*!
 * @brief Build an FPEnumerateExt2 request
 *
 * Offers the receive buffer less the headers as the reply's 32-bit budget.
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       parent of the directory
 * @param[in]     filebitmap  parameters to read for each file
 * @param[in]     dirbitmap   parameters to read for each directory
 * @param[in]     reqcount    the cap on entries to return
 * @param[in]     startindex  index of the first entry, from 1
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[out]    len         receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *enumerateext2_request(struct afp_volume *volume,
                                   unsigned int dirid,
                                   unsigned int filebitmap,
                                   unsigned int dirbitmap,
                                   unsigned short reqcount,
                                   unsigned long startindex,
                                   const char *pathname, unsigned short *len)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint16_t reqcount;
        uint32_t startindex;
        uint32_t maxreplysize;
    } __attribute__((__packed__)) * afp_enumerateext2_request_packet;
    struct dsi_header hdr;
    char *data;
    char *path;
    *len = (unsigned short)(sizeof_path_header(volume) + strlen(pathname)
                            + sizeof(*afp_enumerateext2_request_packet));

    if ((data = malloc(*len)) == NULL) {
        return NULL;
    }

    path = data + sizeof(*afp_enumerateext2_request_packet);
    afp_enumerateext2_request_packet = (void *) data;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&afp_enumerateext2_request_packet->dsi_header, &hdr,
           sizeof(struct dsi_header));
    afp_enumerateext2_request_packet->command = afpEnumerateExt2;
    afp_enumerateext2_request_packet->pad = 0;
    afp_enumerateext2_request_packet->volid = htons(volume->volid);
    afp_enumerateext2_request_packet->dirid = htonl(dirid);
    afp_enumerateext2_request_packet->filebitmap = htons(filebitmap);
    afp_enumerateext2_request_packet->dirbitmap = htons(dirbitmap);
    afp_enumerateext2_request_packet->reqcount = htons(reqcount);
    afp_enumerateext2_request_packet->startindex = htonl(startindex);
    afp_enumerateext2_request_packet->maxreplysize =
        htonl(enumerate_max_payload(volume->server));
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    return data;
}

/*!
 * @brief List a page of a directory with FPEnumerateExt2
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       parent of the directory
 * @param[in]     filebitmap  parameters to read for each file
 * @param[in]     dirbitmap   parameters to read for each directory
 * @param[in]     reqcount    the cap on entries to return
 * @param[in]     startindex  index of the first entry, from 1
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[in,out] l           the listing the page's entries join
 * @returns the server's AFP result, kFPObjectNotFound past the last entry,
 *          -ENOMEM, afpc_dsi_send()'s error, or -1 for a reply not kept
 */
int afp_enumerateext2(
    struct afp_volume * volume,
    unsigned int dirid,
    unsigned int filebitmap, unsigned int dirbitmap,
    unsigned short reqcount,
    unsigned long startindex,
    const char *pathname,
    struct afp_listing *l)
{
    struct afp_server * server = volume->server;
    unsigned short len;
    char *data = enumerateext2_request(volume, dirid, filebitmap, dirbitmap,
                                       reqcount, startindex, pathname, &len);
    int rc;

    if (data == NULL) {
        return -ENOMEM;
    }

    rc = afpc_dsi_send(server, data, len, DSI_DEFAULT_TIMEOUT,
                       afpEnumerateExt2, l);
    free(data);
    return rc;
}

/*!
 * @brief List a directory's first page and ask for its count beside it
 *
 * The page's request goes first: afpd counts a directory's entries as it
 * lists them.
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       parent of the directory
 * @param[in]     filebitmap  parameters to read for each file
 * @param[in]     dirbitmap   parameters to read for each directory
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[in,out] l           the listing the page's entries join
 * @param[out]    entries     receives the entries the directory counts,
 *                            AFP's 65 535 at most, or 0 without an answer
 * @returns the page's result, as afp_enumerateext2() gives it
 */
int afp_enumerateext2_counted(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              const char *pathname, struct afp_listing *l,
                              unsigned int *entries)
{
    struct afp_server *server = volume->server;
    struct dsi_request requests[2];
    struct afp_dirent counted;
    int results[2] = { 0, 0 };
    unsigned int sent;
    unsigned short len;
    char *data = enumerateext2_request(volume, dirid, filebitmap, dirbitmap,
                                       INT16_MAX, 1, pathname, &len);
    *entries = 0;

    if (data == NULL) {
        return -ENOMEM;
    }

    memset(&counted, 0, sizeof(counted));
    results[0] = afpc_dsi_send_async(server, &requests[0], data, len,
                                     DSI_DEFAULT_TIMEOUT, afpEnumerateExt2, l,
                                     NULL);

    /* Beside its thread's other requests the page may find no place: it
     * goes waited for, which takes none, without the count. */
    if (results[0] == -EAGAIN) {
        results[0] = afpc_dsi_send(server, data, len, DSI_DEFAULT_TIMEOUT,
                                   afpEnumerateExt2, l);
        free(data);
        return results[0];
    }

    free(data);

    if (results[0] != 0) {
        return results[0];
    }

    results[1] = afp_getfiledirparms_ask(volume, dirid, 0,
                                         kFPOffspringCountBit, pathname,
                                         &requests[1], &counted);
    sent = results[1] == 0 ? 2 : 1;
    afpc_dsi_wait_all(server, requests, sent, results);

    if (results[1] == 0 && (counted.valid & kFPOffspringCountBit)) {
        *entries = counted.offspring;
    }

    return results[0];
}

/*! Pages of a directory asked for ahead of their replies, at a stride */
struct afp_listing_queue {
    struct afp_volume *volume;  /*!< volume of the directory */
    unsigned int dirid;         /*!< parent of the directory */
    unsigned int filebitmap;    /*!< parameters to read for each file */
    unsigned int dirbitmap;     /*!< parameters to read for each directory */
    unsigned short reqcount;    /*!< the entries each page asks for */
    unsigned long startindex;   /*!< index of the first page's first entry */
    const char *pathname;       /*!< AFP name of the directory in dirid */
    unsigned long asked;        /*!< pages asked for */
    unsigned long taken;        /*!< pages the caller took */
    int unanswered;             /*!< whether a page went unanswered */
    /*! The requests of the pages asked for and not taken */
    struct dsi_request requests[AFP_LISTING_PAGES];
    /*! The entries of those pages */
    struct afp_listing pages[AFP_LISTING_PAGES];
};

/*!
 * @brief Start a queue of a directory's pages, asked with FPEnumerateExt2
 *
 * Page k asks for reqcount entries from startindex + k * reqcount.
 *
 * @param[in] volume      volume of the directory
 * @param[in] dirid       parent of the directory
 * @param[in] filebitmap  parameters to read for each file
 * @param[in] dirbitmap   parameters to read for each directory
 * @param[in] reqcount    the entries each page asks for
 * @param[in] startindex  index of the first page's first entry, from 1
 * @param[in] pathname    AFP name of the directory in dirid, which outlives
 *                        the queue
 * @returns the queue, which afp_enumerateext2_end() frees, or NULL without
 *          memory
 */
struct afp_listing_queue *afp_enumerateext2_queue(struct afp_volume *volume,
                                                  unsigned int dirid,
                                                  unsigned int filebitmap,
                                                  unsigned int dirbitmap,
                                                  unsigned short reqcount,
                                                  unsigned long startindex,
                                                  const char *pathname)
{
    struct afp_listing_queue *q = calloc(1, sizeof(*q));

    if (q != NULL) {
        q->volume = volume;
        q->dirid = dirid;
        q->filebitmap = filebitmap;
        q->dirbitmap = dirbitmap;
        q->reqcount = reqcount;
        q->startindex = startindex;
        q->pathname = pathname;
    }

    return q;
}

/*!
 * @brief Ask for a queue's next page
 *
 * @param[in,out] q  the queue
 * @returns 0, -EAGAIN while the page has no place in the queue or the replay
 *          cache, -ENOMEM, or afpc_dsi_send_async()'s error
 */
int afp_enumerateext2_ask(struct afp_listing_queue *q)
{
    unsigned int slot = (unsigned int)(q->asked % AFP_LISTING_PAGES);
    unsigned short len;
    char *data;
    int rc;

    if (q->asked - q->taken == AFP_LISTING_PAGES) {
        return -EAGAIN;
    }

    data = enumerateext2_request(q->volume, q->dirid, q->filebitmap,
                                 q->dirbitmap, q->reqcount,
                                 q->startindex + q->asked * q->reqcount,
                                 q->pathname, &len);

    if (data == NULL) {
        return -ENOMEM;
    }

    memset(&q->pages[slot], 0, sizeof(q->pages[slot]));
    rc = afpc_dsi_send_async(q->volume->server, &q->requests[slot], data,
                             len, DSI_DEFAULT_TIMEOUT, afpEnumerateExt2,
                             &q->pages[slot], NULL);
    free(data);
    q->asked += rc == 0;
    return rc;
}

/*!
 * @brief Take the page a queue asked for first
 *
 * Once a page goes unanswered, those asked for after it are given up.
 *
 * @param[in,out] q     the queue, with a page asked for and not taken
 * @param[out]    page  receives the page's entries, which the caller frees
 * @returns the server's AFP result, kFPObjectNotFound past the last entry,
 *          or what afpc_dsi_wait() and afpc_dsi_abandon() give
 */
int afp_enumerateext2_take(struct afp_listing_queue *q,
                           struct afp_listing *page)
{
    struct afp_server *server = q->volume->server;
    unsigned int slot = (unsigned int)(q->taken % AFP_LISTING_PAGES);
    int rc = q->unanswered ? afpc_dsi_abandon(server, &q->requests[slot])
             : afpc_dsi_wait(server, &q->requests[slot]);
    q->taken++;

    if (!q->unanswered && afpc_dsi_unanswered(rc) && q->taken < q->asked) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Giving up the %lu page(s) asked for after request %d",
                       q->asked - q->taken, q->requests[slot].requestid);
    }

    q->unanswered = q->unanswered || afpc_dsi_unanswered(rc);
    *page = q->pages[slot];
    return rc;
}

/*!
 * @brief End a queue, the pages not taken with it
 *
 * @param[in,out] q  the queue, which the call frees
 */
void afp_enumerateext2_end(struct afp_listing_queue *q)
{
    while (q->taken < q->asked) {
        struct afp_listing page;
        afp_enumerateext2_take(q, &page);
        afp_listing_free(&page);
    }

    free(q);
}
