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
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lanes: metadata, directory.
 * Northbound: the low and mid levels, and the layer's pipelined operations.
 * Southbound: the DSI layer.
 */

#include <errno.h>
#include <limits.h>
#include <string.h>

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
 * @brief Write an FPExchangeFiles request into a caller's frame
 *
 * @param[in]  volume    volume of both files
 * @param[in]  src_did   directory of the first
 * @param[in]  dst_did   directory of the second
 * @param[in]  src_path  AFP name of the first in src_did
 * @param[in]  dst_path  AFP name of the second in dst_did
 * @param[out] frame     receives the request, DSI header first
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_exchangefiles_request(struct afp_volume *volume, unsigned int src_did,
                              unsigned int dst_did, const char *src_path,
                              const char *dst_path, char *frame, size_t size)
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
    struct afp_server * server = volume->server;
    size_t slen = src_path ? strnlen(src_path, AFP_MAX_UTF8_PATH_STORAGE) : 0;
    size_t dlen = dst_path ? strnlen(dst_path, AFP_MAX_UTF8_PATH_STORAGE) : 0;
    unsigned short header_len = sizeof_path_header(volume);
    size_t len = sizeof(*request_packet) + (2 * header_len) + slen + dlen;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpExchangeFiles;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->src_did = htonl(src_did);
    request_packet->dst_did = htonl(dst_did);
    p = frame + sizeof(*request_packet);
    copy_path(volume, p, src_path, slen);
    unixpath_to_afppath(volume, p);
    p += header_len + slen;
    copy_path(volume, p, dst_path, dlen);
    unixpath_to_afppath(volume, p);
    return (int) len;
}

/*!
 * @brief Swap two files' contents with FPExchangeFiles
 *
 * @param[in] volume    volume of both files
 * @param[in] src_did   directory of the first
 * @param[in] dst_did   directory of the second
 * @param[in] src_path  AFP name of the first in src_did
 * @param[in] dst_path  AFP name of the second in dst_did
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_exchangefiles(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      const char *src_path, const char *dst_path)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_exchangefiles_request(volume, src_did, dst_did, src_path,
                                        dst_path, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpExchangeFiles, NULL);
}

/*!
 * @brief Write an FPMoveAndRename request into a caller's frame
 *
 * @param[in]  volume    volume of the object
 * @param[in]  src_did   its directory
 * @param[in]  dst_did   the directory it moves to
 * @param[in]  src_path  AFP name of the object in src_did
 * @param[in]  dst_path  AFP name of a folder in dst_did to move into, or
 *                       NULL
 * @param[in]  new_name  the name it takes
 * @param[out] frame     receives the request, DSI header first
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_moveandrename_request(struct afp_volume *volume, unsigned int src_did,
                              unsigned int dst_did, const char *src_path,
                              const char *dst_path, const char *new_name,
                              char *frame, size_t size)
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
    struct afp_server * server = volume->server;
    size_t len;
    size_t dlen = 0, slen = 0, nlen = 0;
    unsigned short header_len = sizeof_path_header(volume);

    if (dst_path == NULL) {
        dst_path = "";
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

    if (len > size) {
        return -ENAMETOOLONG;
    }

    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpMoveAndRename;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->src_did = htonl(src_did);
    request_packet->dst_did = htonl(dst_did);
    p = frame + sizeof(*request_packet);
    copy_path(volume, p, src_path, slen);
    unixpath_to_afppath(volume, p);
    p += sizeof_path_header(volume) + slen;
    copy_path(volume, p, dst_path, dlen);
    unixpath_to_afppath(volume, p);
    p += sizeof_path_header(volume) + dlen;
    copy_path(volume, p, new_name, nlen);
    unixpath_to_afppath(volume, p);
    return (int) len;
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
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_moveandrename(struct afp_volume *volume,
                      unsigned int src_did,
                      unsigned int dst_did,
                      const char *src_path, const char *dst_path,
                      const char *new_name)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_moveandrename_request(volume, src_did, dst_did, src_path,
                                        dst_path, new_name, frame,
                                        sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpMoveAndRename, NULL);
}

/*!
 * @brief Rename an object within its directory with FPRename
 *
 * @param[in] volume     volume of the object
 * @param[in] dirid      its directory
 * @param[in] path_from  its AFP name
 * @param[in] path_to    the AFP name it takes
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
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
    char frame[AFP_FRAME_MAX];
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(path_from) +
                       sizeof_path_header(volume) + strlen(path_to);

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpRename;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    pathfromptr = frame + sizeof(*request_packet);
    copy_path(volume, pathfromptr, path_from, strlen(path_from));
    unixpath_to_afppath(volume, pathfromptr);
    pathtoptr = pathfromptr + sizeof_path_header(volume) + strlen(path_from);
    copy_path(volume, pathtoptr, path_to, strlen(path_to));
    unixpath_to_afppath(volume, pathtoptr);
    return afpc_dsi_send(server, frame, len, afpRename, NULL);
}

/*!
 * @brief Create a folder with FPCreateDir
 *
 * @param[in]  volume    volume of the folder
 * @param[in]  dirid     its parent's directory ID
 * @param[in]  pathname  its AFP name in dirid
 * @param[out] did_p     receives the new folder's ID from a reply, 0 from
 *                       a reply without one
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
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
    char frame[AFP_FRAME_MAX];
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(pathname);

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    pathptr = frame + sizeof(*request_packet);
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCreateDir;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);
    return afpc_dsi_send(server, frame, len, afpCreateDir, (void *)did_p);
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
 * @param[in,out] l       the listing the entries join, which takes size as
 *                        its reply_size once the page is parsed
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
 * @returns the AFP result, kFPObjectNotFound past the last entry, -1 for a
 *          malformed reply or no memory, -ENAMETOOLONG or the send's error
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
    size_t len;
    char frame[AFP_FRAME_MAX];
    struct afp_server * server = volume->server;
    char *path;
    len = sizeof_path_header(volume) + strlen(pathname) +
          sizeof(*afp_enumerate_request_packet);

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    path = frame + sizeof(*afp_enumerate_request_packet);
    afp_enumerate_request_packet = (void *) frame;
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
    return afpc_dsi_send(server, frame, (int) len, afpEnumerate, l);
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
 * @returns the AFP result, kFPObjectNotFound past the last entry, -1 for a
 *          malformed reply or no memory, -ENAMETOOLONG or the send's error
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
    size_t len;
    char frame[AFP_FRAME_MAX];
    struct afp_server * server = volume->server;
    char *path;
    len = sizeof_path_header(volume) + strlen(pathname) +
          sizeof(*afp_enumerateext_request_packet);

    if (len > sizeof(frame)) {
        return -ENAMETOOLONG;
    }

    path = frame + sizeof(*afp_enumerateext_request_packet);
    afp_enumerateext_request_packet = (void *) frame;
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
    return afpc_dsi_send(server, frame, (int) len, afpEnumerateExt, l);
}

/*!
 * @brief Write an FPEnumerateExt2 request into a caller's frame
 *
 * Offers the receive buffer less the headers as the reply's 32-bit budget.
 *
 * @param[in]  volume      volume of the directory
 * @param[in]  dirid       parent of the directory
 * @param[in]  filebitmap  parameters to read for each file
 * @param[in]  dirbitmap   parameters to read for each directory
 * @param[in]  reqcount    the cap on entries to return
 * @param[in]  startindex  index of the first entry, from 1
 * @param[in]  pathname    AFP name of the directory in dirid
 * @param[out] frame       receives the request, DSI header first
 * @param[in]  size        bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_enumerateext2_request(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              unsigned short reqcount,
                              unsigned long startindex, const char *pathname,
                              char *frame, size_t size)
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
    size_t pathlen = strlen(pathname);
    size_t len = sizeof_path_header(volume) + pathlen +
                 sizeof(*afp_enumerateext2_request_packet);
    char *path;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    path = frame + sizeof(*afp_enumerateext2_request_packet);
    afp_enumerateext2_request_packet = (void *) frame;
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
    copy_path(volume, path, pathname, pathlen);
    unixpath_to_afppath(volume, path);
    return (int) len;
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
 * @returns the AFP result, kFPObjectNotFound past the last entry, -1 for a
 *          malformed reply or no memory, -ENAMETOOLONG or the send's error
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
    char frame[AFP_FRAME_MAX];
    int len = afp_enumerateext2_request(volume, dirid, filebitmap, dirbitmap,
                                        reqcount, startindex, pathname,
                                        frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpEnumerateExt2, l);
}
