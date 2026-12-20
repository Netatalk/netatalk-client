/*
 *  proto_files.c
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
 * @brief AFP file and parameter requests, reads, writes and copies, and the
 *        parsers of the replies that carry data
 *
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lanes: data, metadata.
 * Northbound: the low and mid levels, and the layer's pipelined operations.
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

/*!
 * @brief Store a 32-bit value already in network order
 *
 * @param[out] p      where the value goes, at any alignment
 * @param[in]  value  the value, in network order
 * @returns the byte after the value
 */
static char *put_word(char *p, uint32_t value)
{
    memcpy(p, &value, sizeof(value));
    return p + sizeof(value);
}

/*!
 * @brief Write an FPSetFileDirParms or FPSetDirParms request into a frame
 *
 * The parameters follow the path in the order of their bits.
 *
 * @param[in]  volume    volume of the object
 * @param[in]  command   afpSetFileDirParms or afpSetDirParms
 * @param[in]  dirid     its directory
 * @param[in]  pathname  its AFP name in dirid
 * @param[in]  bitmap    which to set: attributes, creation and modification
 *                       dates, Finder info, owner, group, UNIX privileges
 * @param[in]  e         their values; kFPOwnerIDBit and kFPGroupIDBit, which a
 *                       directory alone has, take unixprivs' uid and gid
 * @param[out] frame     receives the request, DSI header first
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_setparams_request(struct afp_volume *volume, uint8_t command,
                          unsigned int dirid, const char *pathname,
                          unsigned short bitmap, const struct afp_dirent *e,
                          char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
        uint16_t bitmap;
    }  __attribute__((__packed__)) *request_packet;
    struct afp_server * server = volume->server;
    /* Room for every parameter the bitmap can carry, and a byte of pad. */
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(pathname) + 200 + 1;
    char *pathptr, *p;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    pathptr = frame + sizeof(*request_packet);
    p = pathptr + sizeof_path_header(volume) + strlen(pathname);

    /* The parameters start on an even byte. */
    if ((p - frame) & 0x1) {
        p++;
    }

    memset(frame, 0, len);
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = command;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    request_packet->bitmap = htons(bitmap);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);

    if (bitmap & kFPAttributeBit) {
        uint16_t attributes = htons(e->attributes);
        memcpy(p, &attributes, sizeof(attributes));
        p += sizeof(attributes);
    }

    if (bitmap & kFPCreateDateBit) {
        p = put_word(p, afp_date_from_unix(volume->server,
                                           afp_sec_from_ns(e->create_ns)));
    }

    if (bitmap & kFPModDateBit) {
        p = put_word(p, afp_date_from_unix(volume->server,
                                           afp_sec_from_ns(e->mod_ns)));
    }

    if (bitmap & kFPFinderInfoBit) {
        memcpy(p, e->finderinfo, 32);
        p += 32;
    }

    if (bitmap & kFPOwnerIDBit) {
        p = put_word(p, htonl(e->unixprivs.uid));
    }

    if (bitmap & kFPGroupIDBit) {
        p = put_word(p, htonl(e->unixprivs.gid));
    }

    if (bitmap & kFPUnixPrivsBit) {
        p = put_word(p, htonl(e->unixprivs.uid));
        p = put_word(p, htonl(e->unixprivs.gid));
        p = put_word(p, htonl(e->unixprivs.permissions));
        p = put_word(p, htonl(e->unixprivs.ua_permissions));
    }

    return (int)(p - frame);
}

/*!
 * @brief Set parameters of a file or a directory with one AFP command
 *
 * @param[in] volume    volume of the object
 * @param[in] command   afpSetFileDirParms or afpSetDirParms
 * @param[in] dirid     its directory
 * @param[in] pathname  its AFP name in dirid
 * @param[in] bitmap    the parameters to set
 * @param[in] e         their values
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
static int set_params(struct afp_volume * volume, uint8_t command,
                      unsigned int dirid, const char *pathname,
                      unsigned short bitmap, const struct afp_dirent *e)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_setparams_request(volume, command, dirid, pathname, bitmap,
                                    e, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, command, NULL);
}

/*!
 * @brief Set parameters files and directories share with FPSetFileDirParms
 *
 * @param[in] volume    volume of the object
 * @param[in] dirid     its directory
 * @param[in] pathname  its AFP name in dirid
 * @param[in] bitmap    the parameters to set
 * @param[in] e         their values
 * @returns the server's answer, ETIMEDOUT for a request without one, or a
 *          negative errno for one that failed otherwise, sent or not
 */
int afp_setfiledirparms(struct afp_volume * volume, unsigned int dirid,
                        const char *pathname, unsigned short bitmap,
                        const struct afp_dirent *e)
{
    return set_params(volume, afpSetFileDirParms, dirid, pathname, bitmap, e);
}

/*!
 * @brief Set a directory's parameters with FPSetDirParms
 *
 * @param[in] volume    volume of the directory
 * @param[in] dirid     its parent directory
 * @param[in] pathname  its AFP name in dirid
 * @param[in] bitmap    the parameters to set
 * @param[in] e         their values
 * @returns the server's answer, ETIMEDOUT for a request without one, or a
 *          negative errno for one that failed otherwise, sent or not
 */
int afp_setdirparms(struct afp_volume * volume, unsigned int dirid,
                    const char *pathname, unsigned short bitmap,
                    const struct afp_dirent *e)
{
    return set_params(volume, afpSetDirParms, dirid, pathname, bitmap, e);
}

/*!
 * @brief Write an FPDelete request into a caller's frame
 *
 * @param[in]  volume    volume of the object
 * @param[in]  dirid     its directory
 * @param[in]  pathname  AFP name of the object in dirid
 * @param[out] frame     receives the request, DSI header first
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_delete_request(struct afp_volume *volume, unsigned int dirid,
                       const char *pathname, char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
    }  __attribute__((__packed__)) *request_packet;
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) + sizeof_path_header(
                           volume) + strlen(pathname);
    char *pathptr;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    pathptr = frame + (sizeof(*request_packet));
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpDelete;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);
    return (int) len;
}

/*!
 * @brief Delete a file or an empty directory with FPDelete
 *
 * @param[in] volume    volume of the object
 * @param[in] dirid     its directory
 * @param[in] pathname  AFP name of the object in dirid
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_delete(struct afp_volume * volume,
               unsigned int dirid, const char *pathname)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_delete_request(volume, dirid, pathname, frame,
                                 sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpDelete, NULL);
}

/*!
 * @brief Write an FPCopyFile request into a caller's frame
 *
 * @param[in]  volume   volume of both files
 * @param[in]  srcdid   directory of the source
 * @param[in]  srcname  AFP name of the source in srcdid
 * @param[in]  dstdid   directory of the copy
 * @param[in]  dstname  AFP name of the copy in dstdid
 * @param[out] frame    receives the request, DSI header first
 * @param[in]  size     bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_copyfile_request(struct afp_volume *volume, unsigned int srcdid,
                         const char *srcname, unsigned int dstdid,
                         const char *dstname, char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t srcvolid;
        uint32_t srcdid;
        uint16_t dstvolid;
        uint32_t dstdid;
    }  __attribute__((__packed__)) *request_packet;
    struct afp_server * server = volume->server;
    unsigned int header_len = sizeof_path_header(volume);
    size_t len = sizeof(*request_packet) + 3 * header_len
                 + strlen(srcname) + strlen(dstname);
    char *pathptr;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCopyFile;
    request_packet->pad = 0;
    request_packet->srcvolid = htons(volume->volid);
    request_packet->srcdid = htonl(srcdid);
    request_packet->dstvolid = htons(volume->volid);
    request_packet->dstdid = htonl(dstdid);
    /* The request carries the source path, then the destination directory as
     * an empty path under dstdid, then the new name. */
    pathptr = frame + sizeof(*request_packet);
    copy_path(volume, pathptr, srcname, strlen(srcname));
    unixpath_to_afppath(volume, pathptr);
    pathptr += header_len + strlen(srcname);
    copy_path(volume, pathptr, "", 0);
    pathptr += header_len;
    copy_path(volume, pathptr, dstname, strlen(dstname));
    unixpath_to_afppath(volume, pathptr);
    return (int) len;
}

/*!
 * @brief Copy a file on the server with FPCopyFile
 *
 * The server copies the file with its resource fork and extended attributes
 * to a new file of the same volume. Its reply follows the copy, however long.
 *
 * @param[in] volume   volume of both files
 * @param[in] srcdid   directory of the source
 * @param[in] srcname  AFP name of the source in srcdid
 * @param[in] dstdid   directory of the copy
 * @param[in] dstname  AFP name of the copy in dstdid, which must not exist
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_copyfile(struct afp_volume * volume,
                 unsigned int srcdid, const char *srcname,
                 unsigned int dstdid, const char *dstname)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_copyfile_request(volume, srcdid, srcname, dstdid, dstname,
                                   frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpCopyFile, NULL);
}


/*!
 * @brief Read from an open fork with FPRead, the AFP 2 read
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     forkid  the open fork
 * @param[in]     offset  byte offset to read from
 * @param[in]     count   bytes to read
 * @param[in,out] rx      receives the data and its length
 * @returns the server's AFP result, kFPEOFErr at the end of the fork, or
 *          afpc_dsi_send()'s error when the request fails
 */
int afp_read(struct afp_volume * volume, unsigned short forkid,
             uint32_t offset,
             uint32_t count,
             struct afp_rx_buffer * rx)
{
    int rc;
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t forkrefnum;
        uint32_t offset;
        uint32_t reqcount;
        uint8_t newlinemask;
        uint8_t newlinechar;
    }  __attribute__((__packed__)) readext_packet;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&readext_packet.dsi_header, &hdr, sizeof(struct dsi_header));
    readext_packet.command = afpRead;
    readext_packet.pad = 0x0;
    readext_packet.forkrefnum = htons(forkid);
    readext_packet.offset = htonl(offset);
    readext_packet.reqcount = htonl(count);
    readext_packet.newlinemask = 0;
    readext_packet.newlinechar = 0;
    rc = afpc_dsi_send(volume->server, (char *) &readext_packet,
                       sizeof(readext_packet), afpRead, (void *) rx);
    return rc;
}

/*!
 * @brief Copy an FPRead reply's data into the read's buffer
 *
 * Data past the buffer is dropped, and logged.
 *
 * @param[in]     server  unused
 * @param[in]     buf     the reply
 * @param[in]     size    its length
 * @param[in,out] other   the struct afp_rx_buffer, which receives the data,
 *                        its length and the result
 * @returns 0, or -1 for a reply shorter than a DSI header
 */
int afp_read_reply(struct afp_server *server _U_,
                   char *buf, unsigned int size,
                   void *other)
{
    struct afp_rx_buffer * rx = other;
    struct dsi_header * header = (void *) buf;
    char *ptr = buf + sizeof(struct dsi_header);

    if (size < sizeof(struct dsi_header)) {
        rx->size = 0;
        return -1;
    }

    size -= sizeof(struct dsi_header);

    if (size > rx->maxsize) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "AFP read reply is larger than the receive buffer, dropping %d bytes",
                       size - rx->maxsize);
        size = rx->maxsize;
    }

    memcpy(rx->data, ptr, size);
    rx->size = size;
    rx->errorcode = ntohl(header->return_code.error_code);
    return 0;
}

/*!
 * @brief Write an FPReadExt request into a caller's frame
 *
 * @param[in]  server  server of the fork's session
 * @param[in]  forkid  the open fork
 * @param[in]  offset  byte offset to read from
 * @param[in]  count   bytes to read
 * @param[out] frame   receives the request, AFP_FRAME_MAX long
 * @returns the request's length
 */
int afp_readext_request(struct afp_server *server, unsigned short forkid,
                        uint64_t offset, uint64_t count, char *frame)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t forkrefnum;
        uint64_t offset;
        uint64_t reqcount;
    }  __attribute__((__packed__)) *readext_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&readext_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    readext_packet->command = afpReadExt;
    readext_packet->pad = 0x0;
    readext_packet->forkrefnum = htons(forkid);
    readext_packet->offset = hton64(offset);
    readext_packet->reqcount = hton64(count);
    return (int) sizeof(*readext_packet);
}

/*!
 * @brief Read from an open fork with FPReadExt, the AFP 3 read
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     forkid  the open fork
 * @param[in]     offset  byte offset to read from
 * @param[in]     count   bytes to read
 * @param[in,out] rx      receives the data and its length
 * @returns the server's AFP result, kFPEOFErr at the end of the fork, or
 *          afpc_dsi_send()'s error when the request fails
 */
int afp_readext(struct afp_volume * volume, unsigned short forkid,
                uint64_t offset,
                uint64_t count,
                struct afp_rx_buffer * rx)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_readext_request(volume->server, forkid, offset, count,
                                  frame);
    return afpc_dsi_send(volume->server, frame, len, afpReadExt, (void *) rx);
}

/*!
 * @brief Copy an FPReadExt reply's data into the read's buffer
 *
 * Data past the buffer is dropped, and logged.
 *
 * @param[in]     server  unused
 * @param[in]     buf     the reply
 * @param[in]     size    its length
 * @param[in,out] other   the struct afp_rx_buffer, which receives the data,
 *                        its length and the result
 * @returns 0, or -1 for a reply shorter than a DSI header
 */
int afp_readext_reply(struct afp_server *server _U_,
                      char *buf, unsigned int size,
                      void *other)
{
    struct afp_rx_buffer * rx = other;
    struct dsi_header * header = (void *) buf;
    char *ptr = buf + sizeof(struct dsi_header);

    if (size < sizeof(struct dsi_header)) {
        rx->size = 0;
        return -1;
    }

    size -= sizeof(struct dsi_header);

    if (size > rx->maxsize) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "AFP read reply is larger than the receive buffer, dropping %d bytes",
                       size - rx->maxsize);
        size = rx->maxsize;
    }

    memcpy(rx->data, ptr, size);
    rx->size = size;
    rx->errorcode = ntohl(header->return_code.error_code);
    return 0;
}

/*!
 * @brief Parse an FPGetFileDirParms reply into a record and a name
 *
 * @param[in]  server     the server, for the dates
 * @param[in]  buf        the reply
 * @param[in]  size       its length
 * @param[out] e          the record to fill
 * @param[out] name       receives the name, or NULL
 * @param[in]  name_size  bytes of name
 * @returns 0, or non-zero for an error reply or a malformed one
 */
static int params_reply(struct afp_server *server, char *buf,
                        unsigned int size, struct afp_dirent *e, char *name,
                        size_t name_size)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint8_t isdir;
        uint8_t pad;
    }  __attribute__((__packed__)) * reply_packet = (void *) buf;

    if (size < sizeof(*reply_packet)) {
        return -1;
    }

    if (reply_packet->header.return_code.error_code) {
        return reply_packet->header.return_code.error_code;
    }

    return parse_reply_block(server, buf + sizeof(*reply_packet),
                             size - sizeof(*reply_packet),
                             reply_packet->isdir,
                             ntohs(reply_packet->filebitmap),
                             ntohs(reply_packet->dirbitmap), e, name,
                             name_size) < 0 ? -1 : 0;
}

/*!
 * @brief Parse an FPGetFileDirParms reply into a record
 *
 * @param[in]  server  the server, for the dates
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the struct afp_dirent to fill
 * @returns 0, or non-zero for an error reply or a malformed one
 */
int afp_getfiledirparms_reply(struct afp_server *server, char *buf,
                              unsigned int size,
                              void *other)
{
    return params_reply(server, buf, size, other, NULL, 0);
}


/*!
 * @brief Write an FPGetFileDirParms request into a caller's frame
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         the directory pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    its AFP path from did
 * @param[out] frame       receives the request, DSI header first
 * @param[in]  size        bytes of frame
 * @returns the request's length, -EINVAL for a NULL pathname, or
 *          -ENAMETOOLONG when it would not fit size
 */
int afp_getfiledirparms_request(struct afp_volume *volume, unsigned int did,
                                unsigned int filebitmap,
                                unsigned int dirbitmap, const char *pathname,
                                char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t did;
        uint16_t file_bitmap;
        uint16_t directory_bitmap;
    }  __attribute__((__packed__)) * getfiledirparms;
    struct dsi_header hdr;
    char *path;
    size_t pathlen;
    size_t len;

    if (!pathname) {
        return -EINVAL;
    }

    pathlen = strlen(pathname);
    len = sizeof(*getfiledirparms) + sizeof_path_header(volume) + pathlen;

    if (len > size) {
        return -ENAMETOOLONG;
    }

    path = frame + (sizeof(*getfiledirparms));
    getfiledirparms = (void *) frame;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&getfiledirparms->dsi_header, &hdr, sizeof(struct dsi_header));
    getfiledirparms->command = afpGetFileDirParms;
    getfiledirparms->pad = 0;
    getfiledirparms->volid = htons(volume->volid);
    getfiledirparms->did = htonl(did);
    getfiledirparms->file_bitmap = htons(filebitmap);
    getfiledirparms->directory_bitmap = htons(dirbitmap);
    copy_path(volume, path, pathname, pathlen);
    unixpath_to_afppath(volume, path);
    return (int) len;
}

/*!
 * @brief Read one file's or directory's parameters with FPGetFileDirParms
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         its directory
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    AFP name of the object in did
 * @param[out] e           receives them
 * @returns the server's AFP result, -EINVAL without a pathname, -ENAMETOOLONG
 *          for a frame past AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_getfiledirparms(struct afp_volume *volume, unsigned int did,
                        unsigned int filebitmap, unsigned int dirbitmap, const char *pathname,
                        struct afp_dirent *e)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                          pathname, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpGetFileDirParms, e);
}

/* Where a reply that names its object goes */
struct named_reply {
    struct afp_dirent *e;
    char *name;
    size_t size;
};

/*!
 * @brief Parse an FPGetFileDirParms reply into a record, keeping the name
 *
 * @param[in]  server  the server, for the dates
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the struct named_reply to fill
 * @returns 0, or non-zero for an error reply or a malformed one
 */
static int named_params_reply(struct afp_server *server, char *buf,
                              unsigned int size, void *other)
{
    struct named_reply *out = other;
    return params_reply(server, buf, size, out->e, out->name, out->size);
}

/*!
 * @brief Read one object's parameters and name with FPGetFileDirParms
 *
 * An object named by its number as the directory ID with an empty path, the
 * macOS client's form, answers with its parent and name where asked.
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         its directory, or its own number
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    AFP name of the object in did, or ""
 * @param[out] e           receives them
 * @param[out] name        receives the name where a bitmap asks for it
 * @param[in]  size        bytes of name
 * @returns the server's AFP result, -EINVAL without a pathname, -ENAMETOOLONG
 *          for a frame past AFP_FRAME_MAX, or the send's error
 */
int afp_getfiledirparms_named(struct afp_volume *volume, unsigned int did,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              const char *pathname, struct afp_dirent *e,
                              char *name, size_t size)
{
    char frame[AFP_FRAME_MAX];
    struct named_reply out = { e, name, size };
    int len = afp_getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                          pathname, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send_with_reply(volume->server, frame, len,
                                    afpGetFileDirParms, &out,
                                    named_params_reply, NULL);
}

/*!
 * @brief Parse an FPGetForkParms or FPResolveID reply into a record and a name
 *
 * @param[in]  server     the server, for the dates
 * @param[in]  buf        the reply
 * @param[in]  size       its length
 * @param[out] e          the record to fill
 * @param[out] name       receives the name, or NULL
 * @param[in]  name_size  bytes of name
 * @returns 0, or non-zero for an error reply or a malformed one
 */
int afp_file_params_reply(struct afp_server *server, char *buf,
                          unsigned int size, struct afp_dirent *e, char *name,
                          size_t name_size)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t bitmap;
    }  __attribute__((__packed__)) * reply_packet = (void *) buf;

    if (size < sizeof(*reply_packet)) {
        return -1;
    }

    if (reply_packet->header.return_code.error_code) {
        return reply_packet->header.return_code.error_code;
    }

    return parse_reply_block(server, buf + sizeof(*reply_packet),
                             size - sizeof(*reply_packet), 0,
                             ntohs(reply_packet->bitmap), 0, e, name,
                             name_size) < 0 ? -1 : 0;
}

/*!
 * @brief Parse an FPResolveID reply into a record, keeping the name
 *
 * @param[in]  server  the server, for the dates
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the struct named_reply to fill
 * @returns 0, or non-zero for an error reply or a malformed one
 */
static int resolveid_reply(struct afp_server *server, char *buf,
                           unsigned int size, void *other)
{
    struct named_reply *out = other;
    return afp_file_params_reply(server, buf, size, out->e, out->name,
                                 out->size);
}

/*!
 * @brief Read a file's parameters by its File ID with FPResolveID
 *
 * @param[in]  volume      volume of the file
 * @param[in]  fileid      its File ID, the node ID
 * @param[in]  filebitmap  parameters to read
 * @param[out] e           receives them
 * @param[out] name        receives its name where filebitmap asks for one
 * @param[in]  size        bytes of name
 * @returns the server's AFP result, or the send's error
 */
int afp_resolveid(struct afp_volume *volume, unsigned int fileid,
                  unsigned int filebitmap, struct afp_dirent *e, char *name,
                  size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t fileid;
        uint16_t bitmap;
    }  __attribute__((__packed__)) request;
    struct dsi_header hdr;
    struct named_reply out = { e, name, size };
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpResolveID;
    request.pad = 0;
    request.volid = htons(volume->volid);
    request.fileid = htonl(fileid);
    request.bitmap = htons((uint16_t) filebitmap);
    return afpc_dsi_send_with_reply(volume->server, (char *) &request,
                                    (int) sizeof(request), afpResolveID,
                                    &out, resolveid_reply, NULL);
}

/*!
 * @brief Write an FPCreateFile request into a caller's frame
 *
 * @param[in]  volume    volume of the file
 * @param[in]  flag      kFPSoftCreate, or kFPHardCreate to replace a file there
 * @param[in]  did       its directory
 * @param[in]  pathname  AFP name of the file in did
 * @param[out] frame     receives the request, DSI header first
 * @param[in]  size      bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_createfile_request(struct afp_volume *volume, unsigned char flag,
                           unsigned int did, const char *pathname,
                           char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t volid;
        uint32_t did;
    }  __attribute__((__packed__)) * request_packet;
    char *path;
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(pathname);

    if (len > size) {
        return -ENAMETOOLONG;
    }

    path = frame + (sizeof(*request_packet));
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCreateFile;
    request_packet->flag = flag;
    request_packet->volid = htons(volume->volid);
    request_packet->did = htonl(did);
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    return (int) len;
}

/*!
 * @brief Create a file with FPCreateFile
 *
 * @param[in] volume    volume of the file
 * @param[in] flag      kFPSoftCreate, or kFPHardCreate to replace a file there
 * @param[in] did       its directory
 * @param[in] pathname  AFP name of the file in did
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_createfile(struct afp_volume * volume, unsigned char flag,
                   unsigned int did,
                   const char *pathname)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_createfile_request(volume, flag, did, pathname, frame,
                                     sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpCreateFile, NULL);
}

/*!
 * @brief Write a DSIWrite header at the start of a write's parameters
 *
 * @param[in]     server  the fork's server
 * @param[in,out] packet  room for the header, then the command's parameters
 * @param[in]     size    bytes of packet
 */
static void write_header(struct afp_server *server, char *packet, size_t size)
{
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSIWrite);
    /* The data begin where the command's parameters end. */
    hdr.return_code.data_offset = htonl((uint32_t)(size - sizeof(hdr)));
    memcpy(packet, &hdr, sizeof(hdr));
}

/*!
 * @brief Write to an open fork with FPWrite, the AFP 2 write
 *
 * @param[in]  volume    the fork's volume
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the
 *                       fork's end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[in]  data      the data
 * @param[out] written   receives the offset past the last byte written, or
 *                       NULL
 * @returns the server's AFP result, or afpc_dsi_send_data()'s error when the
 *          request fails
 */
int afp_write(struct afp_volume * volume, unsigned short forkid,
              unsigned char flag, uint32_t offset, uint32_t reqcount,
              char *data, uint32_t *written)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t forkid;
        uint32_t offset;
        uint32_t reqcount;
    }  __attribute__((__packed__)) request_packet;
    write_header(volume->server, (char *) &request_packet,
                 sizeof(request_packet));
    request_packet.command = afpWrite;
    request_packet.flag = flag;
    request_packet.forkid = htons(forkid);
    request_packet.offset = htonl(offset);
    request_packet.reqcount = htonl(reqcount);
    return afpc_dsi_send_data(volume->server, (char *) &request_packet,
                              sizeof(request_packet), data, reqcount, afpWrite,
                              written);
}


/*!
 * @brief Take the offset an FPWrite reply carries
 *
 * @param[in]  server  unused
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the uint32_t that receives the offset past the last
 *                     byte written, 0 for an error reply, or NULL
 * @returns 0
 */
int afp_write_reply(struct afp_server *server _U_,
                    char *buf, unsigned int size,
                    void *other)
{
    uint32_t *written = other;
    const struct dsi_header *header = (const void *) buf;
    uint32_t wire_written = 0;

    if (!written) {
        return 0;
    }

    if (size < sizeof(struct dsi_header)
            || header->return_code.error_code != 0
            || size < sizeof(struct dsi_header) + sizeof(wire_written)) {
        *written = 0;
    } else {
        memcpy(&wire_written, buf + size - sizeof(wire_written),
               sizeof(wire_written));
        *written = ntohl(wire_written);
    }

    return 0;
}

/*!
 * @brief Write an FPWriteExt request into a caller's frame, ahead of its data
 *
 * @param[in]  server    server of the fork's session
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the
 *                       fork's end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[out] frame     receives the request, AFP_FRAME_MAX long
 * @returns the request's length
 */
int afp_writeext_request(struct afp_server *server, unsigned short forkid,
                         unsigned char flag, uint64_t offset,
                         uint64_t reqcount, char *frame)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t forkid;
        uint64_t offset;
        uint64_t reqcount;
    }  __attribute__((__packed__)) *request_packet = (void *) frame;
    write_header(server, frame, sizeof(*request_packet));
    request_packet->command = afpWriteExt;
    request_packet->flag = flag;
    request_packet->forkid = htons(forkid);
    request_packet->offset = hton64(offset);
    request_packet->reqcount = hton64(reqcount);
    return (int) sizeof(*request_packet);
}

/*!
 * @brief Write to an open fork with FPWriteExt, the AFP 3 write
 *
 * @param[in]  volume    the fork's volume
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the
 *                       fork's end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[in]  data      the data
 * @param[out] written   receives the offset past the last byte written, or
 *                       NULL
 * @returns the server's AFP result, or afpc_dsi_send_data()'s error when the
 *          request fails
 */
int afp_writeext(struct afp_volume * volume, unsigned short forkid,
                 unsigned char flag, uint64_t offset, uint64_t reqcount,
                 char *data, uint64_t *written)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_writeext_request(volume->server, forkid, flag, offset,
                                   reqcount, frame);
    return afpc_dsi_send_data(volume->server, frame, len, data,
                              (size_t) reqcount, afpWriteExt, written);
}


/*!
 * @brief Take the offset an FPWriteExt reply carries
 *
 * @param[in]  server  unused
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the uint64_t that receives the offset past the last
 *                     byte written, 0 for an error reply, or NULL
 * @returns 0
 */
int afp_writeext_reply(struct afp_server *server _U_,
                       char *buf, unsigned int size,
                       void *other)
{
    uint64_t *written = other;
    const struct dsi_header *header = (const void *) buf;
    uint64_t wire_written = 0;

    if (!written) {
        return 0;
    }

    if (size < sizeof(struct dsi_header)
            || header->return_code.error_code != 0
            || size < sizeof(struct dsi_header) + sizeof(wire_written)) {
        *written = 0;
    } else {
        memcpy(&wire_written, buf + size - sizeof(wire_written),
               sizeof(wire_written));
        *written = ntoh64(wire_written);
    }

    return 0;
}
