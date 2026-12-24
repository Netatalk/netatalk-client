/*
 *  proto_fork.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025-2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief AFP fork requests and the parsing of their replies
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
 * @brief Set an open fork's length with FPSetForkParms
 *
 * With an extended length bit in bitmap, the request carries a 64-bit
 * length. Otherwise it carries the low 32 bits.
 *
 * @param[in] volume  volume of the fork
 * @param[in] forkid  the open fork
 * @param[in] bitmap  the fork's length bit
 * @param[in] len     the new length
 * @returns the server's AFP result, or afpc_dsi_send()'s error when the
 *          request fails
 */
int afp_setforkparms(struct afp_volume * volume,
                     unsigned short forkid, unsigned short bitmap, uint64_t len)
{
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);

    if (bitmap & (kFPExtDataForkLenBit | kFPExtRsrcForkLenBit)) {
        /* Extended 64-bit version */
        struct {
            struct dsi_header dsi_header __attribute__((__packed__));
            uint8_t command;
            uint8_t pad;
            uint16_t forkid;
            uint16_t bitmap;
            uint64_t newlen64;
        }  __attribute__((__packed__)) request64;
        _Static_assert(sizeof(request64) == sizeof(struct dsi_header) + 14,
                       "invalid 64-bit FPSetForkParms request layout");
        memcpy(&request64.dsi_header, &hdr, sizeof(struct dsi_header));
        request64.command = afpSetForkParms;
        request64.pad = 0;
        request64.forkid = htons(forkid);
        request64.bitmap = htons(bitmap);
        request64.newlen64 = hton64(len);
        return afpc_dsi_send(volume->server, (char *) &request64,
                             sizeof(request64), afpSetForkParms, NULL);
    } else {
        /* Legacy 32-bit version */
        struct {
            struct dsi_header dsi_header __attribute__((__packed__));
            uint8_t command;
            uint8_t pad;
            uint16_t forkid;
            uint16_t bitmap;
            uint32_t newlen;
        }  __attribute__((__packed__)) request32;
        _Static_assert(sizeof(request32) == sizeof(struct dsi_header) + 10,
                       "invalid 32-bit FPSetForkParms request layout");
        memcpy(&request32.dsi_header, &hdr, sizeof(struct dsi_header));
        request32.command = afpSetForkParms;
        request32.pad = 0;
        request32.forkid = htons(forkid);
        request32.bitmap = htons(bitmap);
        request32.newlen = htonl((uint32_t) len);
        return afpc_dsi_send(volume->server, (char *) &request32,
                             sizeof(request32), afpSetForkParms, NULL);
    }
}

/*!
 * @brief Write a fork command whose only parameter is the fork into a
 *        caller's frame
 *
 * @param[in]  server   server of the fork's session
 * @param[in]  command  FPCloseFork, FPFlushFork, or FPSyncFork
 * @param[in]  forkid   the open fork
 * @param[out] frame    receives the request, AFP_FRAME_MAX long
 * @returns the request's length
 */
int afp_fork_request(struct afp_server *server, unsigned char command,
                     unsigned short forkid, char *frame)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t forkid;
    }  __attribute__((__packed__)) *request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = command;
    request_packet->pad = 0;
    request_packet->forkid = htons(forkid);
    return (int) sizeof(*request_packet);
}

/*!
 * @brief Send a fork command whose only parameter is the fork
 *
 * @param[in] server   server of the fork's session
 * @param[in] command  FPCloseFork, FPFlushFork, or FPSyncFork
 * @param[in] forkid   the open fork
 * @param[in] flags    the send's DSI_SEND_* flags
 * @returns the server's AFP result, AFP_NEVER_LEFT, -EINVAL, -EIO or ETIMEDOUT
 */
static int afp_fork_command(struct afp_server *server, unsigned char command,
                            unsigned short forkid, unsigned char flags)
{
    char frame[AFP_FRAME_MAX];
    struct dsi_call call;
    struct dsi_outgoing out = {
        .head = frame,
        .command = command,
        .wait = afpc_dsi_command_wait(command),
        .flags = flags,
    };
    int rc;
    out.head_len = (size_t) afp_fork_request(server, command, forkid, frame);
    rc = afpc_dsi_call_send(server, &call, &out);
    return rc != 0 ? rc : afpc_dsi_call_wait(server, &call);
}

/*!
 * @brief Close an open fork with FPCloseFork
 *
 * @param[in] server  server of the fork's session
 * @param[in] forkid  the open fork
 * @param[in] flags   the send's DSI_SEND_* flags
 * @returns the server's AFP result, or the send's error
 */
int afp_closefork(struct afp_server *server, unsigned short forkid,
                  unsigned char flags)
{
    return afp_fork_command(server, afpCloseFork, forkid, flags);
}

/*!
 * @brief Parse an FPGetForkParms reply into a record
 *
 * @param[in]  server  the server, for the dates
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   the struct afp_dirent to fill
 * @returns 0, or non-zero for an error reply or a malformed one
 */
int afp_getforkparms_reply(struct afp_server *server, char *buf,
                           unsigned int size, void *other)
{
    return afp_file_params_reply(server, buf, size, other, NULL, 0);
}

/*!
 * @brief Read an open fork's file parameters with FPGetForkParms
 *
 * The caller ties the send to the fork's session (afpc_dsi_fork()).
 *
 * @param[in]  server  server of the fork's session
 * @param[in]  forkid  the open fork
 * @param[in]  bitmap  file parameters to read, a fork length only of the
 *                     fork's own kind
 * @param[out] e       receives them
 * @returns the server's AFP result, or the send's error
 */
int afp_getforkparms(struct afp_server *server, unsigned short forkid,
                     unsigned short bitmap, struct afp_dirent *e)
{
    char frame[AFP_FORKPARMS_REQUEST];
    afp_getforkparms_request(server, forkid, bitmap, frame);
    return afpc_dsi_send_with_reply(server, frame, AFP_FORKPARMS_REQUEST,
                                    afpGetForkParms, e,
                                    afp_getforkparms_reply, NULL);
}

/*!
 * @brief Build an FPGetForkParms request in a caller's frame
 *
 * @param[in]  server  server of the fork's session
 * @param[in]  forkid  the open fork
 * @param[in]  bitmap  file parameters to read
 * @param[out] frame   receives the request, AFP_FORKPARMS_REQUEST bytes
 */
void afp_getforkparms_request(struct afp_server *server, unsigned short forkid,
                              unsigned short bitmap, char *frame)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t forkid;
        uint16_t bitmap;
    }  __attribute__((__packed__)) request;
    struct dsi_header hdr;
    _Static_assert(sizeof(request) == AFP_FORKPARMS_REQUEST,
                   "FPGetForkParms request");
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpGetForkParms;
    request.pad = 0;
    request.forkid = htons(forkid);
    request.bitmap = htons(bitmap);
    memcpy(frame, &request, sizeof(request));
}


/*!
 * @brief Flush an open fork with FPFlushFork
 *
 * afpd answers with success whatever its fsync(2) of the fork returns. The
 * reply follows that fsync(2), however long.
 *
 * @param[in] volume  volume of the fork
 * @param[in] forkid  the open fork
 * @param[in] flags   the send's DSI_SEND_* flags
 * @returns the server's AFP result, or the send's error
 */
int afp_flushfork(struct afp_volume *volume, unsigned short forkid,
                  unsigned char flags)
{
    return afp_fork_command(volume->server, afpFlushFork, forkid, flags);
}

/*!
 * @brief Flush an open fork with FPSyncFork
 *
 * afpd reports a failed fsync(2) of the fork in the result. The reply
 * follows that fsync(2), however long.
 *
 * @param[in] volume  volume of the fork
 * @param[in] forkid  the open fork
 * @param[in] flags   the send's DSI_SEND_* flags
 * @returns the server's AFP result, or the send's error
 */
int afp_syncfork(struct afp_volume *volume, unsigned short forkid,
                 unsigned char flags)
{
    return afp_fork_command(volume->server, afpSyncFork, forkid, flags);
}

/*!
 * @brief Parse an FPOpenFork reply into the open fork's record
 *
 * afpd's deny-mode refusal carries fork 0 and the file's parameters. A new
 * session is counted before its first reply, after the old one's last.
 *
 * @param[in]     server  server of the session
 * @param[in]     buf     the reply, DSI header first
 * @param[in]     size    bytes of buf
 * @param[in,out] x       the fork's struct afp_file_info
 * @returns 0, or -1 for a reply too short for the fork number
 */
int afp_openfork_reply(struct afp_server *server,
                       char *buf, unsigned int size, void *x)
{
    struct afp_file_info *fp = (struct afp_file_info *)x;
    struct afp_dirent params;
    unsigned short bitmap;
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint16_t bitmap;
        uint16_t forkid;
    } __attribute__((__packed__)) reply;
    /* Copy the buffer into our properly structured reply */
    memcpy(&reply, buf, sizeof(reply));
    reply.header.return_code.error_code =
        (int) ntohl((uint32_t) reply.header.return_code.error_code);

    if ((reply.header.return_code.error_code == kFPNoErr) ||
            (reply.header.return_code.error_code == kFPDenyConflict)) {
        if (size < sizeof(reply)) {
            log_for_client(NULL, AFPFSD, LOG_ERR,
                           "openfork response is too short (%u bytes)", size);
            return -1;
        }

        /* A server copy reopens a listed record, which other threads read. */
        __atomic_store_n(&fp->forkid, ntohs(reply.forkid), __ATOMIC_RELAXED);
        __atomic_store_n(&fp->session, afp_server_session_generation(server),
                         __ATOMIC_RELAXED);
        bitmap = ntohs(reply.bitmap);

        if (bitmap && parse_reply_block(server, buf + sizeof(reply),
                                        size - sizeof(reply), 0, bitmap, 0,
                                        &params, NULL, 0) == 0) {
            if (bitmap & kFPNodeIDBit) {
                __atomic_store_n(&fp->cnid, params.cnid, __ATOMIC_RELAXED);
            }

            if (bitmap & kFPExtDataForkLenBit) {
                __atomic_store_n(&fp->size, params.size, __ATOMIC_RELAXED);
            }

            /* Only an open before its record is listed asks the date. */
            if ((params.valid & (kFPModDateBit | kFPExtDataForkLenBit))
                    == (kFPModDateBit | kFPExtDataForkLenBit)) {
                fp->stamp.mod_ns = params.mod_ns;
                fp->stamp.size = params.size;
                fp->stamped = 1;
                fp->open_stamp = fp->stamp;
            }
        }
    }

    return 0;
}

/*!
 * @brief Write an FPOpenFork request into a caller's frame
 *
 * @param[in]  volume      volume of the file
 * @param[in]  forktype    1 for the resource fork, 0 for the data fork
 * @param[in]  dirid       directory of the file
 * @param[in]  accessmode  the AFP_OPENFORK_* bits
 * @param[in]  bitmap      file parameters the reply carries
 * @param[in]  filename    AFP name of the file in dirid
 * @param[out] frame       receives the request, DSI header first
 * @param[in]  size        bytes of frame
 * @returns the request's length, or -ENAMETOOLONG when it would not fit size
 */
int afp_openfork_request(struct afp_volume *volume, unsigned char forktype,
                         unsigned int dirid, unsigned short accessmode,
                         unsigned short bitmap, const char *filename,
                         char *frame, size_t size)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t forktype;
        uint16_t volid;
        uint32_t dirid;
        uint16_t bitmap;
        uint16_t accessmode;
    }  __attribute__((__packed__)) * request_packet;
    char *pathptr;
    struct afp_server * server = volume->server;
    unsigned int len = sizeof(*request_packet) +
                       sizeof_path_header(volume) + strlen(filename);

    if (len > size) {
        return -ENAMETOOLONG;
    }

    pathptr = frame + sizeof(*request_packet);
    request_packet = (void *) frame;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request_packet->dsi_header, &hdr, sizeof(struct dsi_header));
    request_packet->command = afpOpenFork;
    request_packet->forktype = forktype ? AFP_FORKTYPE_RESOURCE :
                               AFP_FORKTYPE_DATA;
    request_packet->bitmap = htons(bitmap);
    request_packet->volid = htons(volume->volid);
    request_packet->dirid = htonl(dirid);
    request_packet->accessmode = htons(accessmode);
    copy_path(volume, pathptr, filename, strlen(filename));
    unixpath_to_afppath(volume, pathptr);
    return (int) len;
}

/*!
 * @brief Open a data or resource fork with FPOpenFork
 *
 * @param[in]     volume      volume of the file
 * @param[in]     forktype    1 for the resource fork, 0 for the data fork
 * @param[in]     dirid       directory of the file
 * @param[in]     accessmode  AFP_OPENFORK_ALLOWREAD, AFP_OPENFORK_ALLOWWRITE
 *                            and AFP_OPENFORK_DENYWRITE bits
 * @param[in]     bitmap      file parameters to read into fp, the node ID or
 *                            the data fork length
 * @param[in]     filename    AFP name of the file in dirid
 * @param[in,out] fp          receives the fork number and those parameters
 * @returns the server's AFP result, -ENAMETOOLONG for a frame past
 *          AFP_FRAME_MAX, or afpc_dsi_send()'s error
 */
int afp_openfork(struct afp_volume * volume,
                 unsigned char forktype,
                 unsigned int dirid,
                 unsigned short accessmode,
                 unsigned short bitmap,
                 const char *filename,
                 struct afp_file_info * fp)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_openfork_request(volume, forktype, dirid, accessmode,
                                   bitmap, filename, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    return afpc_dsi_send(volume->server, frame, len, afpOpenFork, (void *) fp);
}

/*!
 * @brief Lock or unlock a byte range of an open fork with FPByteRangeLock
 *
 * @param[in]  volume            volume of the fork
 * @param[in]  flag              ByteRangeLock_Lock or ByteRangeLock_Unlock
 * @param[in]  forkid            the open fork
 * @param[in]  offset            start of the range
 * @param[in]  len               bytes of the range
 * @param[out] generated_offset  receives 0, which its one caller ignores: the
 *                               parser reads 8 bytes of start; the reply has 4
 * @returns the server's AFP result, or afpc_dsi_send()'s error
 */
int afp_byterangelock(struct afp_volume * volume,
                      unsigned char flag,
                      unsigned short forkid,
                      uint32_t offset,
                      uint32_t len, uint32_t *generated_offset)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t forkid;
        uint32_t offset;
        uint32_t len;
    }  __attribute__((__packed__)) request;
    int rc;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpByteRangeLock;
    request.flag = flag;
    request.forkid = htons(forkid);
    request.offset = htonl(offset);
    request.len = htonl(len);
    rc = afpc_dsi_send(volume->server, (char *) &request, sizeof(request),
                       afpByteRangeLock, (void *) generated_offset);
    return rc;
}

int afp_byterangelock_reply(struct afp_server *server _U_,
                            char *buf, unsigned int size, void *x)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint64_t offset;
    }  __attribute__((__packed__)) * reply = (void *) buf;
    uint32_t *offset = x;
    *offset = 0;

    if (size >= sizeof(*reply)) {
        *offset = ntohl(reply->offset);
    }

    return reply->header.return_code.error_code;
}

/*!
 * @brief Lock or unlock a byte range of an open fork with FPByteRangeLockExt
 *
 * @param[in]  volume            volume of the fork
 * @param[in]  flag              ByteRangeLock_Lock or ByteRangeLock_Unlock
 * @param[in]  forkid            the open fork
 * @param[in]  offset            start of the range
 * @param[in]  len               bytes of the range
 * @param[out] generated_offset  receives the range's start from the reply,
 *                               or 0 for a reply without one
 * @returns the server's AFP result, or afpc_dsi_send()'s error
 */
int afp_byterangelockext(struct afp_volume * volume,
                         unsigned char flag,
                         unsigned short forkid,
                         uint64_t offset,
                         uint64_t len, uint64_t *generated_offset)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t flag;
        uint16_t forkid;
        uint64_t offset;
        uint64_t len;
    }  __attribute__((__packed__)) request;
    int rc;
    struct dsi_header hdr;
    afpc_dsi_setup_header(volume->server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpByteRangeLockExt;
    request.flag = flag;
    request.forkid = htons(forkid);
    request.offset = hton64(offset);
    request.len = hton64(len);
    rc = afpc_dsi_send(volume->server, (char *) &request, sizeof(request),
                       afpByteRangeLockExt, (void *) generated_offset);
    return rc;
}

int afp_byterangelockext_reply(struct afp_server _U_
                               *server, char *buf, unsigned int size, void *x)
{
    struct {
        struct dsi_header header __attribute__((__packed__));
        uint64_t offset;
    }  __attribute__((__packed__)) * reply = (void *) buf;
    uint64_t *offset = x;
    *offset = 0;

    if (size >= sizeof(*reply)) {
        *offset = ntoh64(reply->offset);
    }

    return reply->header.return_code.error_code;
}
