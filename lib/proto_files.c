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
 * Part of the protocol layer (afp_*): one call per AFP command, or per a few
 * sent together.
 * Lanes: data, metadata.
 * Northbound: the low and mid levels.
 * Southbound: the DSI layer.
 */

#include <errno.h>
#include <stdlib.h>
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
 * @brief Send the first of two requests that go together
 *
 * Beside its thread's other requests it may find no place: it then goes
 * waited for, which takes none, and the second stays with the caller.
 *
 * @param[in]     server   the server
 * @param[in,out] request  its place on the queue
 * @param[in]     msg      the request, which this call frees, or NULL for one
 *                         that could not be built
 * @param[in]     len      its length
 * @param[in]     command  its AFP command
 * @param[out]    results  receive its result, and -EAGAIN for the second
 * @returns 1 when the second may follow, 0 when results[0] is final
 */
static int send_first(struct afp_server *server, struct dsi_request *request,
                      char *msg, unsigned int len, unsigned char command,
                      int *results)
{
    int queued;
    results[1] = -EAGAIN;

    if (msg == NULL) {
        results[0] = -ENOMEM;
        return 0;
    }

    results[0] = afpc_dsi_send_async(server, request, msg, (int) len,
                                     DSI_DEFAULT_TIMEOUT, command, NULL, NULL);
    queued = results[0] == 0;

    if (results[0] == -EAGAIN) {
        results[0] = afpc_dsi_send(server, msg, (int) len, DSI_DEFAULT_TIMEOUT,
                                   command, NULL);
    }

    free(msg);
    return queued;
}

/*!
 * @brief Build a request that sets parameters of a file or a directory
 *
 * The parameters follow the path in the order of their bits.
 *
 * @param[in]  volume    volume of the object
 * @param[in]  command   afpSetFileDirParms or afpSetDirParms
 * @param[in]  dirid     its directory
 * @param[in]  pathname  its AFP name in dirid
 * @param[in]  bitmap    the parameters to set: kFPAttributeBit, the
 *                       creation and modification dates, kFPFinderInfoBit,
 *                       the owner, the group and kFPUnixPrivsBit
 * @param[in]  e         their values; kFPOwnerIDBit and kFPGroupIDBit,
 *                       which a directory alone has, take unixprivs' uid
 *                       and gid
 * @param[out] len       receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *set_params_request(struct afp_volume *volume, uint8_t command,
                                unsigned int dirid, const char *pathname,
                                unsigned short bitmap,
                                const struct afp_dirent *e, unsigned int *len)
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
    size_t room = sizeof(*request_packet) + sizeof_path_header(volume)
                  + strlen(pathname) + 200 + 1;
    char *msg, *pathptr, *p;

    if ((msg = malloc(room)) == NULL) {
        return NULL;
    }

    pathptr = msg + sizeof(*request_packet);
    p = pathptr + sizeof_path_header(volume) + strlen(pathname);

    /* The parameters start on an even byte. */
    if (((uintptr_t) p) & 0x1) {
        p++;
    }

    memset(msg, 0, room);
    request_packet = (void *) msg;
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

    *len = (unsigned int)(p - msg);
    return msg;
}

/*!
 * @brief Set parameters of a file or a directory with one AFP command
 *
 * @param[in] volume    volume of the object
 * @param[in] command   afpSetFileDirParms or afpSetDirParms
 * @param[in] dirid     its directory
 * @param[in] pathname  its AFP name in dirid
 * @param[in] bitmap    the parameters to set, as set_params_request() takes
 *                      them
 * @param[in] e         their values
 * @returns the server's answer, ETIMEDOUT for a request without one, or a
 *          negative errno for one that failed otherwise, sent or not
 */
static int set_params(struct afp_volume * volume, uint8_t command,
                      unsigned int dirid, const char *pathname,
                      unsigned short bitmap, const struct afp_dirent *e)
{
    unsigned int len;
    char *msg = set_params_request(volume, command, dirid, pathname, bitmap,
                                   e, &len);
    int ret;

    if (msg == NULL) {
        return -ENOMEM;
    }

    ret = afpc_dsi_send(volume->server, msg, (int) len, DSI_DEFAULT_TIMEOUT,
                        command, NULL);
    free(msg);
    return ret;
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
 * @brief Set an object's parameters with FPSetFileDirParms and read them
 *        back with FPGetFileDirParms, the read sent before the set's answer
 *
 * @param[in]  volume      volume of the object
 * @param[in]  dirid       its directory
 * @param[in]  pathname    its AFP name in dirid
 * @param[in]  bitmap      the parameters to set
 * @param[in]  set         their values
 * @param[in]  filebitmap  the parameters to read for a file
 * @param[in]  dirbitmap   the parameters to read for a directory
 * @param[out] e           receives the parameters read
 * @param[out] results     receives the set's result and the read's, -EAGAIN
 *                         for a read not sent
 */
void afp_setfiledirparms_read(struct afp_volume *volume, unsigned int dirid,
                              const char *pathname, unsigned short bitmap,
                              const struct afp_dirent *set,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              struct afp_dirent *e, int *results)
{
    struct dsi_request requests[2];
    unsigned int sent = 1;
    unsigned int len = 0;
    char *msg = set_params_request(volume, afpSetFileDirParms, dirid,
                                   pathname, bitmap, set, &len);

    if (!send_first(volume->server, &requests[0], msg, len,
                    afpSetFileDirParms, results)) {
        return;
    }

    results[1] = afp_getfiledirparms_ask(volume, dirid, filebitmap, dirbitmap,
                                         pathname, &requests[1], e);
    sent += results[1] == 0;
    afpc_dsi_wait_all(volume->server, requests, sent, results);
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
 * @brief Build an FPDelete request
 *
 * @param[in]  volume    volume of the object
 * @param[in]  dirid     its directory
 * @param[in]  pathname  AFP name of the object in dirid
 * @param[out] len       receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *delete_request(struct afp_volume *volume, unsigned int dirid,
                            const char *pathname, unsigned int *len)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t volid;
        uint32_t dirid;
    }  __attribute__((__packed__)) *request_packet;
    struct dsi_header hdr;
    char *pathptr, *msg;
    *len = (unsigned int)(sizeof(*request_packet) + sizeof_path_header(volume)
                          + strlen(pathname));

    if ((msg = malloc(*len)) == NULL) {
        return NULL;
    }

    pathptr = msg + sizeof(*request_packet);
    request_packet = (void *) msg;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpDelete;
    request_packet->pad = 0;
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    copy_path(volume, pathptr, pathname, strlen(pathname));
    unixpath_to_afppath(volume, pathptr);
    return msg;
}

/*!
 * @brief Delete a file or an empty directory with FPDelete
 *
 * @param[in] volume    volume of the object
 * @param[in] dirid     its directory
 * @param[in] pathname  AFP name of the object in dirid
 * @returns the server's AFP result, afpc_dsi_send()'s error when the
 *          request fails, or -1 without memory for the request
 */
int afp_delete(struct afp_volume * volume,
               unsigned int dirid, char *pathname)
{
    unsigned int len;
    char *msg = delete_request(volume, dirid, pathname, &len);
    int ret;

    if (msg == NULL) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Out of memory in afp_delete");
        return -1;
    }

    ret = afpc_dsi_send(volume->server, msg, (int) len, DSI_DEFAULT_TIMEOUT,
                        afpDelete, NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Build an FPCopyFile request
 *
 * @param[in]  volume   volume of both files
 * @param[in]  srcdid   directory of the source
 * @param[in]  srcname  AFP name of the source in srcdid
 * @param[in]  dstdid   directory of the copy
 * @param[in]  dstname  AFP name of the copy in dstdid
 * @param[out] len      receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *copyfile_request(struct afp_volume *volume, unsigned int srcdid,
                              const char *srcname, unsigned int dstdid,
                              const char *dstname, unsigned int *len)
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
    unsigned int header_len = sizeof_path_header(volume);
    struct dsi_header hdr;
    char *pathptr, *msg;
    *len = (unsigned int)(sizeof(*request_packet) + 3 * header_len
                          + strlen(srcname) + strlen(dstname));

    if ((msg = malloc(*len)) == NULL) {
        return NULL;
    }

    request_packet = (void *) msg;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCopyFile;
    request_packet->pad = 0;
    request_packet->srcvolid = htons(volume->volid);
    request_packet->srcdid = htonl(srcdid);
    request_packet->dstvolid = htons(volume->volid);
    request_packet->dstdid = htonl(dstdid);
    /* The request carries the source path, then the destination directory as
     * an empty path under dstdid, then the new name. */
    pathptr = msg + sizeof(*request_packet);
    copy_path(volume, pathptr, srcname, strlen(srcname));
    unixpath_to_afppath(volume, pathptr);
    pathptr += header_len + strlen(srcname);
    copy_path(volume, pathptr, "", 0);
    pathptr += header_len;
    copy_path(volume, pathptr, dstname, strlen(dstname));
    unixpath_to_afppath(volume, pathptr);
    return msg;
}

/*!
 * @brief Copy a file on the server with FPCopyFile
 *
 * The server copies the file with its resource fork and extended attributes
 * to a new file of the same volume. Its reply follows the copy of the data.
 *
 * @param[in] volume   volume of both files
 * @param[in] srcdid   directory of the source
 * @param[in] srcname  AFP name of the source in srcdid
 * @param[in] dstdid   directory of the copy
 * @param[in] dstname  AFP name of the copy in dstdid, which must not exist
 * @param[in] wait     the request's own wait in seconds
 * @returns the server's AFP result, afpc_dsi_send()'s error when the request
 *          fails, or -1 when it cannot be built
 */
int afp_copyfile(struct afp_volume * volume,
                 unsigned int srcdid, char *srcname,
                 unsigned int dstdid, char *dstname, int wait)
{
    unsigned int len;
    char *msg = copyfile_request(volume, srcdid, srcname, dstdid, dstname,
                                 &len);
    int ret;

    if (msg == NULL) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "Out of memory in afp_copyfile");
        return -1;
    }

    ret = afpc_dsi_send(volume->server, msg, (int) len, wait, afpCopyFile,
                        NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Replace a file with a server copy of another and open the copy:
 *        FPDelete, FPCopyFile and FPOpenFork, each sent before the answer of
 *        the one before
 *
 * The server takes them in order, and after one fails those behind it fail
 * on their own: a copy onto a name still taken, an open of a name with no
 * file. One the replay cache has no place for goes once those before it are
 * answered, and so does the one after it.
 *
 * @param[in]     volume      volume of both files
 * @param[in]     srcdid      directory of the source
 * @param[in]     srcname     AFP name of the source in srcdid
 * @param[in]     dstdid      directory of the file replaced
 * @param[in]     dstname     its AFP name in dstdid
 * @param[in]     wait        the copy's wait in seconds
 * @param[in]     accessmode  the open's AFP_OPENFORK_* bits
 * @param[in]     forkbitmap  the parameters the open's reply carries into fp
 * @param[in,out] fp          receives the fork number with the open's reply
 * @param[out]    results     receives the delete's, the copy's and the open's
 *                            results
 */
void afp_copyfile_open(struct afp_volume *volume, unsigned int srcdid,
                       char *srcname, unsigned int dstdid, char *dstname,
                       int wait, unsigned short accessmode,
                       unsigned short forkbitmap, struct afp_file_info *fp,
                       int *results)
{
    struct dsi_request requests[3];
    unsigned int sent = 1;
    unsigned int len = 0;
    char *msg = delete_request(volume, dstdid, dstname, &len);
    results[2] = -EAGAIN;

    if (send_first(volume->server, &requests[0], msg, len, afpDelete,
                   results)) {
        msg = copyfile_request(volume, srcdid, srcname, dstdid, dstname, &len);
        results[1] = msg == NULL ? -ENOMEM
                     : afpc_dsi_send_async(volume->server, &requests[1], msg,
                                           (int) len, wait, afpCopyFile, NULL,
                                           NULL);
        free(msg);

        if (results[1] == 0) {
            sent++;
            results[2] = afp_openfork_ask(volume, 0, dstdid, accessmode,
                                          forkbitmap, dstname, &requests[2],
                                          fp);
            sent += results[2] == 0;
        }

        afpc_dsi_wait_all(volume->server, requests, sent, results);
    }

    if (results[1] == -EAGAIN && !afpc_dsi_unanswered(results[0])) {
        results[1] = afp_copyfile(volume, srcdid, srcname, dstdid, dstname,
                                  wait);
    }

    if (results[2] == -EAGAIN && !afpc_dsi_unanswered(results[1])) {
        results[2] = afp_openfork(volume, 0, dstdid, accessmode, forkbitmap,
                                  dstname, fp);
    }
}


/*!
 * @brief Read from an open fork with FPRead, the AFP 2 read
 *
 * The request's own wait grows with count, at AFP_DATA_BYTES_PER_SECOND.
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
                       sizeof(readext_packet),
                       afpc_dsi_transfer_wait(volume->server, count,
                                              AFP_DATA_BYTES_PER_SECOND),
                       afpRead, (void *) rx);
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
 * @brief Send FPReadExt, and wait for its reply unless the caller waits apart
 *
 * @param[in]     volume   volume of the fork
 * @param[out]    request  storage for a request waited for apart, or NULL
 * @param[in]     forkid   the open fork
 * @param[in]     offset   byte offset to read from
 * @param[in]     count    bytes to read
 * @param[in,out] rx       receives the data and its length
 * @returns the server's AFP result or the send's error; for a request waited
 *          for apart, 0 once it is sent
 */
static int readext(struct afp_volume *volume, struct dsi_request *request,
                   unsigned short forkid, uint64_t offset, uint64_t count,
                   struct afp_rx_buffer *rx)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t forkrefnum;
        uint64_t offset;
        uint64_t reqcount;
    }  __attribute__((__packed__)) readext_packet;
    struct dsi_header hdr;
    int wait = afpc_dsi_transfer_wait(volume->server, count,
                                      AFP_DATA_BYTES_PER_SECOND);
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&readext_packet.dsi_header, &hdr, sizeof(struct dsi_header));
    readext_packet.command = afpReadExt;
    readext_packet.pad = 0x0;
    readext_packet.forkrefnum = htons(forkid);
    readext_packet.offset = hton64(offset);
    readext_packet.reqcount = hton64(count);

    if (request) {
        return afpc_dsi_send_async(volume->server, request,
                                   (char *) &readext_packet,
                                   sizeof(readext_packet), wait, afpReadExt,
                                   rx, NULL);
    }

    return afpc_dsi_send(volume->server, (char *) &readext_packet,
                         sizeof(readext_packet), wait, afpReadExt, rx);
}

/*!
 * @brief Read from an open fork with FPReadExt, the AFP 3 read
 *
 * The request's own wait grows with count, at AFP_DATA_BYTES_PER_SECOND.
 *
 * @param[in]     volume  volume of the fork
 * @param[in]     forkid  the open fork
 * @param[in]     offset  byte offset to read from
 * @param[in]     count   bytes to read
 * @param[in,out] rx      receives the data and its length
 * @returns the AFP result, kFPEOFErr at the end, or afpc_dsi_send()'s error
 */
int afp_readext(struct afp_volume * volume, unsigned short forkid,
                uint64_t offset,
                uint64_t count,
                struct afp_rx_buffer * rx)
{
    return readext(volume, NULL, forkid, offset, count, rx);
}

/*!
 * @brief Send FPReadExt, whose reply the caller waits for apart
 *
 * @param[in]     volume   volume of the fork
 * @param[out]    request  storage for the request until afpc_dsi_wait() or
 *                         afpc_dsi_abandon() returns
 * @param[in]     forkid   the open fork
 * @param[in]     offset   byte offset to read from
 * @param[in]     count    bytes to read
 * @param[in,out] rx       receives the data and its length; the request's until
 *                         afpc_dsi_wait() or afpc_dsi_abandon() returns
 * @returns 0 once the request is sent, or afpc_dsi_send_async()'s error
 */
int afp_readext_async(struct afp_volume *volume, struct dsi_request *request,
                      unsigned short forkid, uint64_t offset, uint64_t count,
                      struct afp_rx_buffer *rx)
{
    return readext(volume, request, forkid, offset, count, rx);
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
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t filebitmap;
        uint16_t dirbitmap;
        uint8_t isdir;
        uint8_t pad;
    }  __attribute__((__packed__)) * reply_packet = (void *) buf;
    struct afp_dirent *e = other;

    if (size < sizeof(*reply_packet)) {
        return -1;
    }

    if (reply_packet->header.return_code.error_code) {
        return reply_packet->header.return_code.error_code;
    }

    if (parse_reply_block(server,
                          buf + (sizeof(*reply_packet)),
                          size - sizeof(*reply_packet),
                          reply_packet->isdir,
                          ntohs(reply_packet->filebitmap),
                          ntohs(reply_packet->dirbitmap),
                          e, NULL, 0) < 0) {
        return -1;
    }

    return 0;
}


/*!
 * @brief Build an FPGetFileDirParms request
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         the directory pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    its AFP path from did
 * @param[out] len         receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *getfiledirparms_request(struct afp_volume *volume,
                                     unsigned int did,
                                     unsigned int filebitmap,
                                     unsigned int dirbitmap,
                                     const char *pathname, unsigned int *len)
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
    size_t pathlen = strlen(pathname);
    char *path, *msg;
    *len = (unsigned int)(sizeof(*getfiledirparms) + sizeof_path_header(volume)
                          + pathlen);

    if ((msg = malloc(*len)) == NULL) {
        return NULL;
    }

    path = msg + (sizeof(*getfiledirparms));
    getfiledirparms = (void *) msg;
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
    return msg;
}

/*!
 * @brief Read an object's parameters with FPGetFileDirParms
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         the directory pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    its AFP path from did
 * @param[out] e           receives them
 * @returns the server's AFP result, -EINVAL without a pathname, -ENOMEM, or
 *          afpc_dsi_send()'s error
 */
int afp_getfiledirparms(struct afp_volume *volume, unsigned int did,
                        unsigned int filebitmap, unsigned int dirbitmap,
                        const char *pathname, struct afp_dirent *e)
{
    unsigned int len;
    char *msg;
    int ret;

    if (!pathname) {
        return -EINVAL;
    }

    if ((msg = getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                       pathname, &len)) == NULL) {
        return -ENOMEM;
    }

    ret = afpc_dsi_send(volume->server, msg, (int) len, DSI_DEFAULT_TIMEOUT,
                        afpGetFileDirParms, e);
    free(msg);
    return ret;
}

/*!
 * @brief Ask for an object's parameters with FPGetFileDirParms
 *
 * @param[in]     volume      volume of the object
 * @param[in]     did         the directory pathname starts in
 * @param[in]     filebitmap  parameters to read for a file
 * @param[in]     dirbitmap   parameters to read for a directory
 * @param[in]     pathname    its AFP path from did
 * @param[in,out] request     the request, which afpc_dsi_wait() takes off
 *                            the queue
 * @param[out]    e           receives the parameters with the reply
 * @returns 0, -ENOMEM, or afpc_dsi_send_async()'s error: -EAGAIN while the
 *          replay cache has no place for it
 */
int afp_getfiledirparms_ask(struct afp_volume *volume, unsigned int did,
                            unsigned int filebitmap, unsigned int dirbitmap,
                            const char *pathname, struct dsi_request *request,
                            struct afp_dirent *e)
{
    unsigned int len;
    char *msg = getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                        pathname, &len);
    int rc;

    if (msg == NULL) {
        return -ENOMEM;
    }

    rc = afpc_dsi_send_async(volume->server, request, msg, (int) len,
                             DSI_DEFAULT_TIMEOUT, afpGetFileDirParms, e,
                             NULL);
    free(msg);
    return rc;
}

/*!
 * @brief Read several objects' parameters with FPGetFileDirParms together
 *
 * @param[in]  volume      volume of the objects
 * @param[in]  dids        the directory each pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathnames   each object's AFP path from its directory
 * @param[in]  count       how many objects, AFP_LOOKUPS_TOGETHER at most
 * @param[out] entries     receives the parameters of each object whose
 *                         result is 0
 * @param[out] results     receives each asked request's result; one not
 *                         built or written fails those after it too
 * @returns how many requests were asked: count, or those sent before one the
 *          replay cache had no place for; the first is always asked
 */
unsigned int afp_getfiledirparms_all(struct afp_volume *volume,
                                     const unsigned int *dids,
                                     unsigned int filebitmap,
                                     unsigned int dirbitmap,
                                     const char *const *pathnames,
                                     unsigned int count,
                                     struct afp_dirent *entries, int *results)
{
    struct dsi_request requests[AFP_LOOKUPS_TOGETHER];
    unsigned int sent;

    for (sent = 0; sent < count; sent++) {
        results[sent] = afp_getfiledirparms_ask(volume, dids[sent],
                                                filebitmap, dirbitmap,
                                                pathnames[sent],
                                                &requests[sent],
                                                &entries[sent]);

        /* Beside its thread's other requests the first may find no place:
         * it goes waited for, which takes none. */
        if (sent == 0 && results[0] == -EAGAIN) {
            results[0] = afp_getfiledirparms(volume, dids[0], filebitmap,
                                             dirbitmap, pathnames[0],
                                             &entries[0]);
            return 1;
        }

        if (results[sent] != 0) {
            break;
        }
    }

    if (sent < count && results[sent] == -EAGAIN) {
        count = sent;
    }

    for (unsigned int i = sent + 1; i < count; i++) {
        results[i] = results[sent];
    }

    afpc_dsi_wait_all(volume->server, requests, sent, results);
    return count;
}

/*!
 * @brief Build an FPCreateFile request
 *
 * @param[in]  volume    volume of the file
 * @param[in]  flag      kFPSoftCreate, or kFPHardCreate to replace a file
 *                       there
 * @param[in]  did       its directory
 * @param[in]  pathname  AFP name of the file in did
 * @param[out] len       receives the request's length
 * @returns the request, which the caller frees, or NULL when it cannot be
 *          allocated
 */
static char *createfile_request(struct afp_volume *volume, unsigned char flag,
                                unsigned int did, const char *pathname,
                                unsigned int *len)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t volid;
        uint32_t did;
    }  __attribute__((__packed__)) * request_packet;
    char *path, *msg;
    struct dsi_header hdr;
    *len = (unsigned int)(sizeof(*request_packet) + sizeof_path_header(volume)
                          + strlen(pathname));

    if ((msg = malloc(*len)) == NULL) {
        return NULL;
    }

    path = msg + (sizeof(*request_packet));
    request_packet = (void *) msg;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpCreateFile;
    request_packet->flag = flag;
    request_packet->volid = htons(volume->volid);
    request_packet->did = htonl(did);
    copy_path(volume, path, pathname, strlen(pathname));
    unixpath_to_afppath(volume, path);
    return msg;
}

/*!
 * @brief Create a file with FPCreateFile
 *
 * @param[in] volume    volume of the file
 * @param[in] flag      kFPSoftCreate, or kFPHardCreate to replace a file there
 * @param[in] did       its directory
 * @param[in] pathname  AFP name of the file in did
 * @returns the server's AFP result, afpc_dsi_send()'s error when the
 *          request fails, or -1 without memory for the request
 */
int afp_createfile(struct afp_volume * volume, unsigned char flag,
                   unsigned int did,
                   char *pathname)
{
    unsigned int len;
    char *msg = createfile_request(volume, flag, did, pathname, &len);
    int ret;

    if (msg == NULL) {
        return -1;
    }

    ret = afpc_dsi_send(volume->server, msg, (int) len, DSI_DEFAULT_TIMEOUT,
                        afpCreateFile, NULL);
    free(msg);
    return ret;
}

/*!
 * @brief Send a soft create of a file and the open of its data fork, the
 *        open before the create's answer
 *
 * @param[in]     volume      volume of the file
 * @param[in]     did         its directory
 * @param[in]     pathname    AFP name of the file in did
 * @param[in]     accessmode  the open's AFP_OPENFORK_* bits
 * @param[in]     forkbitmap  the parameters the open's reply carries into fp
 * @param[in,out] fp          receives the fork number with the open's reply
 * @param[out]    results     receives the create's result and the open's,
 *                            -EAGAIN for an open not sent
 */
void afp_createfile_open(struct afp_volume *volume, unsigned int did,
                         const char *pathname, unsigned short accessmode,
                         unsigned short forkbitmap, struct afp_file_info *fp,
                         int *results)
{
    struct dsi_request requests[2];
    unsigned int sent = 1;
    unsigned int len = 0;
    char *msg = createfile_request(volume, kFPSoftCreate, did, pathname,
                                   &len);

    if (!send_first(volume->server, &requests[0], msg, len, afpCreateFile,
                    results)) {
        return;
    }

    results[1] = afp_openfork_ask(volume, 0, did, accessmode, forkbitmap,
                                  pathname, &requests[1], fp);
    sent += results[1] == 0;
    afpc_dsi_wait_all(volume->server, requests, sent, results);
}

/*!
 * @brief Frame a write's parameters and send them with its data
 *
 * @param[in]     server    the fork's server
 * @param[out]    request   storage for a request waited for apart, or NULL
 * @param[in,out] packet    room for the DSI header, which the call fills
 *                          in, then the command's parameters
 * @param[in]     size      bytes of packet
 * @param[in]     data      the data
 * @param[in]     reqcount  bytes of data
 * @param[in]     command   afpWrite or afpWriteExt
 * @param[out]    written   receives the offset past the last byte written,
 *                          or NULL
 * @param[in]     notice    what the request tells once it ends, or NULL
 * @returns the server's AFP result or the send's error; for a request waited
 *          for apart, 0 once it is written
 */
static int send_write(struct afp_server *server, struct dsi_request *request,
                      char *packet, int size, const char *data,
                      uint64_t reqcount, unsigned char command, void *written,
                      const struct dsi_notice *notice)
{
    struct dsi_header hdr;
    int wait = afpc_dsi_transfer_wait(server, reqcount,
                                      AFP_DATA_BYTES_PER_SECOND);
    afpc_dsi_setup_header(server, &hdr, DSI_DSIWrite);
    /* The data begin where the command's parameters end. */
    hdr.return_code.data_offset = htonl((uint32_t)(size - (int) sizeof(hdr)));
    memcpy(packet, &hdr, sizeof(hdr));

    if (request) {
        return afpc_dsi_send_data_async(server, request, packet, size, data,
                                        (size_t) reqcount, wait, command,
                                        written, notice);
    }

    return afpc_dsi_send_data(server, packet, size, data, (size_t) reqcount,
                              wait, command, written);
}

/*!
 * @brief Write to an open fork with FPWrite, the AFP 2 write
 *
 * The request's own wait grows with reqcount, at AFP_DATA_BYTES_PER_SECOND.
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
    request_packet.command = afpWrite;
    request_packet.flag = flag;
    request_packet.forkid = htons(forkid);
    request_packet.offset = htonl(offset);
    request_packet.reqcount = htonl(reqcount);
    return send_write(volume->server, NULL, (char *) &request_packet,
                      sizeof(request_packet), data, reqcount, afpWrite,
                      written, NULL);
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
 * @brief Send FPWriteExt with its data, and wait unless the caller waits apart
 *
 * @param[in]  volume    the fork's volume
 * @param[out] request   storage for a request waited for apart, or NULL
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[in]  data      the data
 * @param[out] written   receives the offset past the last byte written, or NULL
 * @param[in]  notice    what the request tells once it ends, or NULL
 * @returns the server's AFP result or the send's error; for a request waited
 *          for apart, 0 once it is written
 */
static int writeext(struct afp_volume * volume, struct dsi_request *request,
                    unsigned short forkid, unsigned char flag, uint64_t offset,
                    uint64_t reqcount, const char *data, uint64_t *written,
                    const struct dsi_notice *notice)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t forkid;
        uint64_t offset;
        uint64_t reqcount;
    }  __attribute__((__packed__)) request_packet;
    request_packet.command = afpWriteExt;
    request_packet.flag = flag;
    request_packet.forkid = htons(forkid);
    request_packet.offset = hton64(offset);
    request_packet.reqcount = hton64(reqcount);
    return send_write(volume->server, request, (char *) &request_packet,
                      sizeof(request_packet), data, reqcount, afpWriteExt,
                      written, notice);
}

/*!
 * @brief Write to an open fork with FPWriteExt, the AFP 3 write
 *
 * The request's own wait grows with reqcount, at AFP_DATA_BYTES_PER_SECOND.
 *
 * @param[in]  volume    the fork's volume
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[in]  data      the data
 * @param[out] written   receives the offset past the last byte written, or NULL
 * @returns the server's AFP result, or afpc_dsi_send_data()'s error
 */
int afp_writeext(struct afp_volume * volume, unsigned short forkid,
                 unsigned char flag, uint64_t offset, uint64_t reqcount,
                 const char *data, uint64_t *written)
{
    return writeext(volume, NULL, forkid, flag, offset, reqcount, data,
                    written, NULL);
}

/*!
 * @brief Send FPWriteExt with its data, whose reply the caller waits for apart
 *
 * @param[in]  volume    the fork's volume
 * @param[out] request   storage for the request until afpc_dsi_wait() or
 *                       afpc_dsi_abandon() returns
 * @param[in]  forkid    the open fork
 * @param[in]  flag      0, or AFP_WRITE_FROM_END for an offset from the end
 * @param[in]  offset    where the data go
 * @param[in]  reqcount  bytes of data
 * @param[in]  data      the data, the caller's again once the call returns
 * @param[out] written   receives the fork offset at the write's end from a
 *                       reply, 0 from an error reply; as it was without one
 * @param[in]  notice    what the request tells once it ends, or NULL
 * @returns 0 once written, or afpc_dsi_send_data_async()'s error
 */
int afp_writeext_async(struct afp_volume * volume,
                       struct dsi_request *request, unsigned short forkid,
                       unsigned char flag, uint64_t offset, uint64_t reqcount,
                       const char *data, uint64_t *written,
                       const struct dsi_notice *notice)
{
    return writeext(volume, request, forkid, flag, offset, reqcount, data,
                    written, notice);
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
