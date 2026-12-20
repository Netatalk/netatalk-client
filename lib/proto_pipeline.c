/*
 *  proto_pipeline.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The pipelined operations: AFP command sequences sent ahead of replies
 *
 * Part of the protocol layer (afp_*): pipelined operations.
 * Lanes: data, metadata, directory.
 * Northbound: the low and mid levels, the open-fork list and the benchmark.
 * Southbound: the DSI layer's call interface.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "afp_replies.h"

/*!
 * @brief Wait for a call's reply
 *
 * Only for a call whose ask returned 0 and that was not given up.
 *
 * @param[in,out] call  the call
 * @returns afpc_dsi_call_wait()'s result
 */
int afp_call_wait(struct afp_call *call)
{
    return afpc_dsi_call_wait(call->server, &call->dsi);
}

/*!
 * @brief Give a call up: its reply fills none of the caller's storage
 *
 * It returns once the call is done or out of its slot; the slot stays until
 * the server is done with the request.
 *
 * @param[in,out] call  the call, whose ask returned 0
 */
void afp_call_give_up(struct afp_call *call)
{
    afpc_dsi_call_give_up(call->server, &call->dsi);
}

/*!
 * @brief Why a call's ask was refused
 *
 * @param[in] call  the call, whose ask returned other than 0
 * @returns DSI_REFUSED_RECONNECT_FAILED or DSI_REFUSED_NONE
 */
int afp_call_refusal(const struct afp_call *call)
{
    return call->dsi.refusal;
}

/*!
 * @brief Arm a post on a call, or queue it for a call that is done
 *
 * @param[in,out] post  the post
 * @param[in,out] call  the call, whose ask returned 0
 */
void afp_post_arm(struct dsi_post *post, struct afp_call *call)
{
    afpc_dsi_post_arm(call->server, post, &call->dsi);
}

/*!
 * @brief Arm a finish on a call, run by the thread that ends the call
 *
 * The finish, run at once for a call that is done, owns the call's storage
 * and reads its result with afp_call_wait(), which does not block.
 *
 * @param[in,out] call    the call, whose ask returned 0
 * @param[in]     finish  the owner's work at the call's end
 * @param[in]     owner   its argument
 * @returns 0 once armed or run, or -EAGAIN for a connection that is not
 *          connected, whose call the caller waits for
 */
int afp_call_arm_finish(struct afp_call *call, void (*finish)(void *owner),
                        void *owner)
{
    return afpc_dsi_call_arm_finish(call->server, &call->dsi, finish, owner);
}

/*!
 * @brief Disarm an entry's post, and take the results of its calls done
 *
 * @param[in,out] post     the entry's post
 * @param[in,out] calls    the entry's calls on their way, all to one server
 * @param[in]     count    calls in calls, 1 to 64
 * @param[out]    results  receives results[i], calls[i]'s result, where done
 * @returns bit i set where calls[i] is done
 */
uint64_t afp_calls_done(struct dsi_post *post, struct afp_call *const *calls,
                        unsigned int count, int *results)
{
    struct dsi_call *records[64];

    for (unsigned int i = 0; i < count; i++) {
        records[i] = &calls[i]->dsi;
    }

    return afpc_dsi_calls_done(calls[0]->server, post, records, count,
                               results);
}

/*!
 * @brief Send a request as a call, waiting for a place in the ring
 *
 * @param[in]     server  the server
 * @param[in,out] call    the call, the caller's to wait, test or give up
 *                        once sent
 * @param[in,out] out     the request
 * @returns 0 once sent, AFP_NEVER_LEFT, or -EINVAL
 */
static int ask(struct afp_server *server, struct afp_call *call,
               struct dsi_outgoing *out)
{
    out->wait = afpc_dsi_command_wait(out->command);
    call->server = server;
    return afpc_dsi_call_send(server, &call->dsi, out);
}

/*!
 * @brief Ask a window's place of a fork's bytes with FPReadExt
 *
 * @param[in]     server   the fork's server
 * @param[in]     forkid   the fork's number
 * @param[in]     session  the session that gave it
 * @param[in]     offset   the place's first byte
 * @param[in]     count    the bytes it asks, at most rx's maxsize
 * @param[in]     gate     the window's gate, which refuses the ask once closed
 * @param[in]     flags    DSI_SEND_NO_RECONNECT, with DSI_SEND_ASK_AHEAD for
 *                         an ask ahead
 * @param[out]    call     the call, the caller's to wait, test or give up
 *                         once sent
 * @param[in,out] rx       the place's stream buffer, with no data
 * @returns 0 once sent, AFP_NEVER_LEFT, or -EINVAL
 */
int afp_readext_ask(struct afp_server *server, unsigned short forkid,
                    unsigned int session, uint64_t offset, uint64_t count,
                    const unsigned char *gate, unsigned char flags,
                    struct afp_call *call, struct afp_rx_buffer *rx)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_readext_request(server, afpc_dsi_fork(server, session,
                                                        forkid),
                                  offset, count, frame);
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpReadExt,
        .other = rx,
        .stream_buffer = rx,
        .flags = flags,
        .gate = gate,
    };
    return ask(server, call, &out);
}

/*!
 * @brief Write a fork's bytes behind with FPWriteExt
 *
 * @param[in]  server   the fork's server
 * @param[in]  forkid   the fork's number
 * @param[in]  session  the session that gave it
 * @param[in]  offset   where the bytes go
 * @param[in]  count    how many
 * @param[in]  data     the bytes, the caller's again once the call returns
 * @param[out] call     the call, the caller's to wait or test once sent
 * @param[out] reply    receives the fork offset past the last byte written
 * @returns 0 once sent, AFP_NEVER_LEFT, or -EINVAL
 */
int afp_writeext_ask(struct afp_server *server, unsigned short forkid,
                     unsigned int session, uint64_t offset, uint64_t count,
                     const char *data, struct afp_call *call, uint64_t *reply)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_writeext_request(server, afpc_dsi_fork(server, session,
                                                         forkid),
                                   0, offset, count, frame);
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .data = data,
        .data_len = (size_t) count,
        .command = afpWriteExt,
        .other = reply,
    };
    return ask(server, call, &out);
}

/*!
 * @brief Ask for an object's parameters with FPGetFileDirParms
 *
 * Waits for a place in the ring when none is free.
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         the directory pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathname    its AFP path from did
 * @param[out] call        the call, the caller's to wait, test or give up
 *                         once sent
 * @param[out] e           receives the parameters with the reply
 * @returns 0 once sent, AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX
 */
int afp_getfiledirparms_ask(struct afp_volume *volume, unsigned int did,
                            unsigned int filebitmap, unsigned int dirbitmap,
                            const char *pathname, struct afp_call *call,
                            struct afp_dirent *e)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                          pathname, frame, sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpGetFileDirParms,
        .other = e,
    };

    if (len < 0) {
        return len;
    }

    return ask(volume->server, call, &out);
}

/*!
 * @brief Ask for an object's extended attributes' names with FPListExtAttrs
 *
 * @param[in]     volume    the object's volume
 * @param[in]     dirid     the directory the path starts from
 * @param[in]     pathname  the object's path
 * @param[out]    call      the call, the caller's to wait, test or give up
 *                          once sent
 * @param[in,out] info      the reply's room, maxsize bytes, which receives
 *                          the names
 * @returns 0 once sent, AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG
 */
int afp_listextattr_ask(struct afp_volume *volume, unsigned int dirid,
                        const char *pathname, struct afp_call *call,
                        struct afp_extattr_info *info)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_listextattr_request(volume, dirid, 0, pathname,
                                      info->maxsize, frame, sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpListExtAttrs,
        .other = info,
    };

    if (len < 0) {
        return len;
    }

    return ask(volume->server, call, &out);
}

/*!
 * @brief Ask for an extended attribute with FPGetExtAttr
 *
 * @param[in]     volume     the object's volume
 * @param[in]     dirid      the directory the path starts from
 * @param[in]     replysize  the reply's room, 0 to ask the value's length
 * @param[in]     pathname   the object's path
 * @param[in]     namelen    bytes of name
 * @param[in]     name       the attribute's name
 * @param[out]    call       the call, the caller's to wait, test or give up
 *                           once sent
 * @param[in,out] info       the reply's room, which receives the value
 * @returns 0 once sent, AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG
 */
int afp_getextattr_ask(struct afp_volume *volume, unsigned int dirid,
                       unsigned int replysize, const char *pathname,
                       unsigned short namelen, const char *name,
                       struct afp_call *call, struct afp_extattr_info *info)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_getextattr_request(volume, dirid, 0, replysize, pathname,
                                     namelen, name, frame, sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpGetExtAttr,
        .other = info,
    };

    if (len < 0) {
        return len;
    }

    return ask(volume->server, call, &out);
}

/*!
 * @brief Ask for an open fork's file parameters with FPGetForkParms
 *
 * The caller ties the send to the fork's session (afpc_dsi_fork()).
 *
 * @param[in]  server  server of the fork's session
 * @param[in]  forkid  the open fork
 * @param[in]  bitmap  file parameters to read, a fork length only of the
 *                     fork's own kind
 * @param[out] call    the call, the caller's to wait, test or give up once
 *                     sent
 * @param[out] e       receives the parameters with the reply
 * @returns 0 once sent, AFP_NEVER_LEFT, or -EINVAL
 */
int afp_getforkparms_ask(struct afp_server *server, unsigned short forkid,
                         unsigned short bitmap, struct afp_call *call,
                         struct afp_dirent *e)
{
    char frame[AFP_FORKPARMS_REQUEST];
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = AFP_FORKPARMS_REQUEST,
        .command = afpGetForkParms,
        .other = e,
        .reply_handler = afp_getforkparms_reply,
    };
    afp_getforkparms_request(server, forkid, bitmap, frame);
    return ask(server, call, &out);
}

/*!
 * @brief Ask for a volume's parameters with FPGetVolParms
 *
 * @param[in]  volume  the volume
 * @param[in]  bitmap  the volume parameters to read
 * @param[out] call    the call, the caller's to wait, test or give up once
 *                     sent
 * @param[out] r       the record, which the reply fills
 * @returns 0 once sent, AFP_NEVER_LEFT, or -EINVAL
 */
int afp_getvolparms_ask(struct afp_volume *volume, unsigned short bitmap,
                        struct afp_call *call, struct afp_volparms *r)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_getvolparms_request(volume, bitmap, frame, sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpGetVolParms,
        .other = r,
    };

    if (len < 0) {
        return len;
    }

    memset(&r->stat, 0, sizeof(r->stat));
    r->volume = volume;
    return ask(volume->server, call, &out);
}

/*!
 * @brief Read several objects' parameters with FPGetFileDirParms together
 *
 * An ask that fails ends the asks: each later one on a dropped connection
 * would start a reconnect of its own.
 *
 * @param[in]  volume      volume of the objects
 * @param[in]  dids        the directory each pathname starts in
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[in]  pathnames   each object's AFP path from its directory
 * @param[in]  count       how many objects, 1 to AFP_LOOKUPS_TOGETHER
 * @param[out] entries     receives the parameters of each object whose
 *                         result is 0
 * @param[out] results     receives each lookup's result: its wait's result
 *                         for one sent, else the failed ask's
 */
void afp_getfiledirparms_all(struct afp_volume *volume,
                             const unsigned int *dids,
                             unsigned int filebitmap, unsigned int dirbitmap,
                             const char *const *pathnames,
                             unsigned int count, struct afp_dirent *entries,
                             int *results)
{
    struct afp_call calls[AFP_LOOKUPS_TOGETHER];
    unsigned int sent;

    for (sent = 0; sent < count; sent++) {
        results[sent] = afp_getfiledirparms_ask(volume, dids[sent],
                                                filebitmap, dirbitmap,
                                                pathnames[sent], &calls[sent],
                                                &entries[sent]);

        if (results[sent] != 0) {
            break;
        }
    }

    for (unsigned int i = sent + 1; i < count; i++) {
        results[i] = results[sent];
    }

    for (unsigned int i = 0; i < sent; i++) {
        results[i] = afp_call_wait(&calls[i]);
    }
}

/*!
 * @brief Send requests in order, each later one only behind one that left
 *
 * Only the first may name a fork: a fork's tie goes to the first send.
 *
 * @param[in]     server   the server
 * @param[in,out] out      the requests, in their order
 * @param[in]     len      their frames' lengths, or a builder's negative
 *                         errno, which sends none
 * @param[in]     count    how many, 1 to AFP_ASKS_TOGETHER
 * @param[out]    calls    receives the call of each request that left
 * @param[out]    results  receives each other request's result: its ask's or
 *                         the failed one's, or the first failed builder's errno
 * @returns how many left, the first ones, each the caller's to wait for
 */
static unsigned int ask_each(struct afp_server *server,
                             struct dsi_outgoing *out, const int *len,
                             unsigned int count, struct afp_call *calls,
                             int *results)
{
    unsigned int sent;

    for (unsigned int i = 0; i < count; i++) {
        if (len[i] < 0) {
            for (unsigned int j = 0; j < count; j++) {
                results[j] = len[i];
            }

            return 0;
        }

        out[i].head_len = (size_t) len[i];
    }

    for (sent = 0; sent < count; sent++) {
        if (sent > 0) {
            out[sent].flags |= DSI_SEND_NO_RECONNECT;
        }

        if (sent == 1) {
            afpc_point(AFPC_POINT_PAIR_SECOND, server);
        }

        results[sent] = ask(server, &calls[sent], &out[sent]);

        if (results[sent] != 0) {
            break;
        }
    }

    for (unsigned int i = sent + 1; i < count; i++) {
        results[i] = results[sent];
    }

    return sent;
}

/*!
 * @brief Wait for the calls of requests sent in order, the last first
 *
 * Each is answered before the next: the thread sleeps once.
 *
 * @param[in,out] calls    the calls, each sent and not given up
 * @param[in]     sent     how many, the first ones of calls
 * @param[out]    results  receives each one's afp_call_wait() result
 */
void afp_calls_wait(struct afp_call *calls, unsigned int sent, int *results)
{
    while (sent > 0) {
        sent--;
        results[sent] = afp_call_wait(&calls[sent]);
    }
}

/*!
 * @brief Send requests in order and wait for all, as ask_each() sends them
 *
 * @param[in]     server   the server
 * @param[in,out] out      the requests, in their order
 * @param[in]     len      their frames' lengths, or a builder's errno
 * @param[in]     count    how many, 1 to AFP_ASKS_TOGETHER
 * @param[out]    results  receives each result: its wait's for one sent, else
 *                         as ask_each() gives it
 */
static void ask_together(struct afp_server *server, struct dsi_outgoing *out,
                         const int *len, unsigned int count, int *results)
{
    struct afp_call calls[AFP_ASKS_TOGETHER];
    afp_calls_wait(calls, ask_each(server, out, len, count, calls, results),
                   results);
}

/*!
 * @brief Open a data or resource fork with FPOpenFork, as a call
 *
 * @param[in]     volume      volume of the file
 * @param[in]     forktype    1 for the resource fork, 0 for the data fork
 * @param[in]     dirid       directory of the file
 * @param[in]     accessmode  the open's AFP_OPENFORK_* bits
 * @param[in]     bitmap      file parameters the reply reads into fp
 * @param[in]     filename    AFP name of the file in dirid
 * @param[out]    call        the call, the caller's to wait once sent
 * @param[in,out] fp          receives the fork number and those parameters
 *                            with the reply
 * @returns 0 once sent, AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX
 */
int afp_openfork_ask(struct afp_volume *volume, unsigned char forktype,
                     unsigned int dirid, unsigned short accessmode,
                     unsigned short bitmap, const char *filename,
                     struct afp_call *call, struct afp_file_info *fp)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_openfork_request(volume, forktype, dirid, accessmode,
                                   bitmap, filename, frame, sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpOpenFork,
        .other = fp,
    };

    if (len < 0) {
        return len;
    }

    return ask(volume->server, call, &out);
}

/*!
 * @brief Delete a file or an empty directory with FPDelete, as a call
 *
 * @param[in]  volume    volume of the object
 * @param[in]  dirid     its directory
 * @param[in]  pathname  AFP name of the object in dirid
 * @param[out] call      the call, the caller's to wait once sent
 * @returns 0 once sent, AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG for a
 *          frame past AFP_FRAME_MAX
 */
int afp_delete_ask(struct afp_volume *volume, unsigned int dirid,
                   const char *pathname, struct afp_call *call)
{
    char frame[AFP_FRAME_MAX];
    int len = afp_delete_request(volume, dirid, pathname, frame,
                                 sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpDelete,
    };

    if (len < 0) {
        return len;
    }

    return ask(volume->server, call, &out);
}

/*!
 * @brief Move objects with FPMoveAndRename and read names behind them
 *
 * For a server that runs a session's requests in order: each move finds the
 * names the ones before it left, and each read what the moves left.
 *
 * @param[in]  volume   volume of the objects
 * @param[in]  moves    the moves, in their order
 * @param[in]  count    how many
 * @param[in]  reads    the names to read behind the moves, or NULL; each
 *                      record receives a node ID, a kind, a file's attributes
 * @param[in]  nreads   how many, with the moves at most AFP_ASKS_TOGETHER
 * @param[out] results  receives each move's result, then each read's, as
 *                      ask_together() gives them
 */
void afp_moves_read(struct afp_volume *volume, const struct afp_move *moves,
                    unsigned int count, const struct afp_read *reads,
                    unsigned int nreads, int *results)
{
    char frames[AFP_ASKS_TOGETHER][AFP_FRAME_MAX];
    struct dsi_outgoing out[AFP_ASKS_TOGETHER];
    int len[AFP_ASKS_TOGETHER];
    unsigned int n = count;
    memset(out, 0, sizeof(out));

    for (unsigned int i = 0; i < count; i++) {
        out[i].head = frames[i];
        out[i].command = afpMoveAndRename;
        len[i] = afp_moveandrename_request(volume, moves[i].from_did,
                                           moves[i].to_did,
                                           moves[i].from_name, NULL,
                                           moves[i].to_name, frames[i],
                                           sizeof(frames[i]));
    }

    for (unsigned int i = 0; i < nreads; i++, n++) {
        out[n].head = frames[n];
        out[n].command = afpGetFileDirParms;
        out[n].other = reads[i].e;
        len[n] = afp_getfiledirparms_request(volume, reads[i].did,
                                             kFPNodeIDBit | kFPAttributeBit,
                                             kFPNodeIDBit, reads[i].name,
                                             frames[n], sizeof(frames[n]));
    }

    ask_together(volume->server, out, len, n, results);
}

/*!
 * @brief Send a request again after a connection's end left it unanswered
 *
 * A send that met a new session goes again, built anew: a frame names its
 * session's volume and directory IDs.
 *
 * @param[in] volume  the request's volume
 * @param[in] send    builds and sends the request, answering its result
 * @param[in] arg     send's argument
 * @returns send's result, or AFP_NEVER_LEFT where a reconnect failed
 */
int afp_send_again(struct afp_volume *volume,
                   int (*send)(struct afp_volume *volume, void *arg),
                   void *arg)
{
    struct afp_server *server = volume->server;
    int rc = AFP_NEVER_LEFT;

    for (int tries = 0; tries < 3; tries++) {
        unsigned int session;

        if (afp_server_reconnects_elsewhere(server)
                && afp_server_await_reconnect(server,
                                              AFP_AWAIT_BESIDE_RECONNECT)
                == AFP_OUTCOME_FAILED) {
            return AFP_NEVER_LEFT;
        }

        session = afp_server_session_generation(server);
        /* Tied to the session its frame names: the send waits out an end and
         * its reconnect, and leaves into no new session. */
        afpc_dsi_fork(server, session, 0);
        rc = send(volume, arg);

        if (rc != AFP_NEVER_LEFT
                || (afp_server_session_generation(server) == session
                    && !afp_server_reconnects_elsewhere(server))) {
            break;
        }
    }

    return rc;
}

/*!
 * @brief Create a file and open a fork of it behind the create, as two calls
 *
 * For a server that runs a session's requests in order: the open finds the
 * file the create made or left.
 *
 * @param[in]     volume      volume of the file
 * @param[in]     did         its directory
 * @param[in]     basename    its AFP name in did
 * @param[in]     forktype    1 for the resource fork, 0 for the data fork
 * @param[in]     accessmode  the open's AFP_OPENFORK_* bits
 * @param[in]     bitmap      file parameters the open reads into fp
 * @param[in,out] fp          receives the fork number and those parameters
 * @param[out]    calls       receives the call of each request that left
 * @param[out]    results     receives each other request's result, as
 *                            ask_each() gives them
 * @returns how many left, the caller's to wait for with afp_calls_wait()
 */
unsigned int afp_createfile_open_ask(struct afp_volume *volume,
                                     unsigned int did, const char *basename,
                                     unsigned char forktype,
                                     unsigned short accessmode,
                                     unsigned short bitmap,
                                     struct afp_file_info *fp,
                                     struct afp_call calls[2],
                                     int results[2])
{
    char create_frame[AFP_FRAME_MAX];
    char open_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = create_frame, .command = afpCreateFile },
        { .head = open_frame, .command = afpOpenFork, .other = fp },
    };
    int len[2];
    len[0] = afp_createfile_request(volume, kFPSoftCreate, did, basename,
                                    create_frame, sizeof(create_frame));
    len[1] = afp_openfork_request(volume, forktype, did, accessmode, bitmap,
                                  basename, open_frame, sizeof(open_frame));
    return ask_each(volume->server, out, len, 2, calls, results);
}

/*!
 * @brief Set an object's parameters and read the object behind the set
 *
 * For a server that runs a session's requests in order: the read shows what
 * the set left.
 *
 * @param[in]  volume      volume of the object
 * @param[in]  did         its directory
 * @param[in]  pathname    its AFP name in did
 * @param[in]  bitmap      the parameters to set
 * @param[in]  set         their values
 * @param[in]  filebitmap  parameters to read for a file
 * @param[in]  dirbitmap   parameters to read for a directory
 * @param[out] e           receives the parameters read
 * @param[out] results     receives the set's result, then the read's, as
 *                         ask_together() gives them
 */
void afp_setfiledirparms_read(struct afp_volume *volume, unsigned int did,
                              const char *pathname, unsigned short bitmap,
                              const struct afp_dirent *set,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              struct afp_dirent *e, int results[2])
{
    char set_frame[AFP_FRAME_MAX];
    char read_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = set_frame, .command = afpSetFileDirParms },
        { .head = read_frame, .command = afpGetFileDirParms, .other = e },
    };
    int len[2];
    len[0] = afp_setparams_request(volume, afpSetFileDirParms, did, pathname,
                                   bitmap, set, set_frame, sizeof(set_frame));
    len[1] = afp_getfiledirparms_request(volume, did, filebitmap, dirbitmap,
                                         pathname, read_frame,
                                         sizeof(read_frame));
    ask_together(volume->server, out, len, 2, results);
}

/*!
 * @brief Close a fork, delete its file, and copy another onto the name, each
 *        behind the one before
 *
 * For a server that runs a session's requests in order: the delete finds the
 * file closed, and the copy the name free.
 *
 * @param[in]  volume   volume of both files
 * @param[in]  forkid   the fork closed, tied by afpc_dsi_fork()
 * @param[in]  srcdid   directory of the source
 * @param[in]  srcname  AFP name of the source in srcdid
 * @param[in]  dstdid   directory of the file deleted and of the copy
 * @param[in]  dstname  AFP name of both in dstdid
 * @param[out] results  receives the close's result, the delete's, then the
 *                      copy's, as ask_together() gives them
 */
void afp_close_delete_copy(struct afp_volume *volume, unsigned short forkid,
                           unsigned int srcdid, const char *srcname,
                           unsigned int dstdid, const char *dstname,
                           int results[3])
{
    char close_frame[AFP_FRAME_MAX];
    char delete_frame[AFP_FRAME_MAX];
    char copy_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[3] = {
        { .head = close_frame, .command = afpCloseFork },
        { .head = delete_frame, .command = afpDelete },
        { .head = copy_frame, .command = afpCopyFile },
    };
    int len[3];
    len[0] = afp_fork_request(volume->server, afpCloseFork, forkid,
                              close_frame);
    len[1] = afp_delete_request(volume, dstdid, dstname, delete_frame,
                                sizeof(delete_frame));
    len[2] = afp_copyfile_request(volume, srcdid, srcname, dstdid, dstname,
                                  copy_frame, sizeof(copy_frame));
    ask_together(volume->server, out, len, 3, results);
}

/*!
 * @brief Copy a file with FPCopyFile, and swap the copy into another behind it
 *
 * For a server that runs a session's requests in order: the exchange finds
 * the copy, and the other file keeps its node ID over the copy's contents.
 *
 * @param[in]  volume   volume of the files
 * @param[in]  srcdid   directory of the source
 * @param[in]  srcname  AFP name of the source in srcdid
 * @param[in]  dstdid   directory of the copy and of the other file
 * @param[in]  tmpname  AFP name the copy takes in dstdid
 * @param[in]  dstname  AFP name of the other file in dstdid, an empty one
 * @param[out] results  receives the copy's result, then the exchange's, as
 *                      ask_together() gives them
 */
void afp_copy_exchange(struct afp_volume *volume, unsigned int srcdid,
                       const char *srcname, unsigned int dstdid,
                       const char *tmpname, const char *dstname,
                       int results[2])
{
    char copy_frame[AFP_FRAME_MAX];
    char exchange_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = copy_frame, .command = afpCopyFile },
        { .head = exchange_frame, .command = afpExchangeFiles },
    };
    int len[2];
    len[0] = afp_copyfile_request(volume, srcdid, srcname, dstdid, tmpname,
                                  copy_frame, sizeof(copy_frame));
    /* The empty file goes first: afpd renames the first over a file of its
     * own, and ext4 writes out a file renamed over another at once. */
    len[1] = afp_exchangefiles_request(volume, dstdid, dstdid, dstname,
                                       tmpname, exchange_frame,
                                       sizeof(exchange_frame));
    ask_together(volume->server, out, len, 2, results);
}

/*!
 * @brief Close a fork with FPCloseFork and delete a file behind it
 *
 * @param[in]  volume   volume of the file
 * @param[in]  forkid   the fork's number
 * @param[in]  session  the session that gave it
 * @param[in]  did      the file's directory
 * @param[in]  name     its AFP name in did
 * @param[out] results  receives the close's result, then the delete's, as
 *                      ask_together() gives them
 */
void afp_closefork_delete(struct afp_volume *volume, unsigned short forkid,
                          unsigned int session, unsigned int did,
                          const char *name, int results[2])
{
    char close_frame[AFP_FRAME_MAX];
    char delete_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = close_frame, .command = afpCloseFork },
        { .head = delete_frame, .command = afpDelete },
    };
    int len[2];
    len[1] = afp_delete_request(volume, did, name, delete_frame,
                                sizeof(delete_frame));
    len[0] = afp_fork_request(volume->server, afpCloseFork,
                              afpc_dsi_fork(volume->server, session, forkid),
                              close_frame);
    ask_together(volume->server, out, len, 2, results);
}

/*!
 * @brief Set a file's parameters and open its data fork behind the set
 *
 * For a server that runs a session's requests in order: the open finds the
 * file as the set left it.
 *
 * @param[in]     volume      volume of the file
 * @param[in]     did         its directory
 * @param[in]     basename    its AFP name in did
 * @param[in]     bitmap      the parameters to set
 * @param[in]     set         their values
 * @param[in]     accessmode  the open's AFP_OPENFORK_* bits
 * @param[in]     openbitmap  file parameters the open reads into fp
 * @param[in,out] fp          receives the fork number and those parameters
 * @param[out]    results     receives the set's result, then the open's, as
 *                            ask_together() gives them
 */
void afp_setfiledirparms_open(struct afp_volume *volume, unsigned int did,
                              const char *basename, unsigned short bitmap,
                              const struct afp_dirent *set,
                              unsigned short accessmode,
                              unsigned short openbitmap,
                              struct afp_file_info *fp, int results[2])
{
    char set_frame[AFP_FRAME_MAX];
    char open_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = set_frame, .command = afpSetFileDirParms },
        { .head = open_frame, .command = afpOpenFork, .other = fp },
    };
    int len[2];
    len[0] = afp_setparams_request(volume, afpSetFileDirParms, did, basename,
                                   bitmap, set, set_frame, sizeof(set_frame));
    len[1] = afp_openfork_request(volume, 0, did, accessmode, openbitmap,
                                  basename, open_frame, sizeof(open_frame));
    ask_together(volume->server, out, len, 2, results);
}

/*!
 * @brief List a directory's first page and read the directory behind it
 *
 * The read goes second: afpd counts a directory's entries as it lists them.
 *
 * @param[in]     volume        volume of the directory
 * @param[in]     dirid         parent of the directory
 * @param[in]     filebitmap    parameters to read for each file
 * @param[in]     dirbitmap     parameters to read for each directory
 * @param[in]     folderbitmap  parameters to read for the directory itself,
 *                              its count among them
 * @param[in]     pathname      AFP name of the directory in dirid
 * @param[in,out] l             the listing the page's entries join
 * @param[out]    folder        receives the directory's parameters, or is
 *                              zeroed without a reply
 * @param[out]    entries       receives the entries the directory counts,
 *                              AFP's 65 535 at most, or 0 without a count
 * @returns the page's result, as afp_enumerateext2() gives it
 */
int afp_enumerateext2_counted(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              unsigned int folderbitmap,
                              const char *pathname, struct afp_listing *l,
                              struct afp_dirent *folder,
                              unsigned int *entries)
{
    char frame[AFP_FRAME_MAX];
    struct afp_call page, count;
    int len = afp_enumerateext2_request(volume, dirid, filebitmap, dirbitmap,
                                        INT16_MAX, 1, pathname, frame,
                                        sizeof(frame));
    struct dsi_outgoing out = {
        .head = frame,
        .head_len = (size_t) len,
        .command = afpEnumerateExt2,
        .other = l,
    };
    int asked;
    int rc;
    *entries = 0;
    memset(folder, 0, sizeof(*folder));

    if (len < 0) {
        return len;
    }

    rc = ask(volume->server, &page, &out);

    if (rc != 0) {
        return rc;
    }

    asked = afp_getfiledirparms_ask(volume, dirid, 0, folderbitmap, pathname,
                                    &count, folder);
    rc = afp_call_wait(&page);

    if (asked != 0 || afp_call_wait(&count) != 0) {
        memset(folder, 0, sizeof(*folder));
    } else if (folder->valid & kFPOffspringCountBit) {
        *entries = folder->offspring;
    }

    return rc;
}

/*! @brief A directory's pages asked for ahead of their replies, at a stride */
struct afp_listing_queue {
    struct afp_volume *volume;
    unsigned int dirid;         /*!< parent of the directory */
    unsigned int filebitmap;    /*!< parameters to read for each file */
    unsigned int dirbitmap;     /*!< parameters to read for each directory */
    unsigned short reqcount;    /*!< the entries each page asks for */
    unsigned long startindex;   /*!< index of the first page's first entry */
    const char *pathname;       /*!< AFP name of the directory in dirid */
    unsigned long asked;        /*!< pages asked for */
    unsigned long taken;        /*!< pages the caller took */
    /*! the calls of the pages asked for and not taken */
    struct afp_call calls[AFP_LISTING_PAGES];
    /*! the entries of those pages */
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
 * A full ring waits for a place.
 *
 * @param[in,out] q  the queue
 * @returns 0 once sent, -EAGAIN with AFP_LISTING_PAGES pages not taken,
 *          AFP_NEVER_LEFT, -EINVAL, or -ENAMETOOLONG past AFP_FRAME_MAX
 */
int afp_enumerateext2_ask(struct afp_listing_queue *q)
{
    unsigned int slot = (unsigned int)(q->asked % AFP_LISTING_PAGES);
    char frame[AFP_FRAME_MAX];
    struct dsi_outgoing out = {
        .head = frame,
        .command = afpEnumerateExt2,
        .other = &q->pages[slot],
    };
    int len;
    int rc;

    if (q->asked - q->taken == AFP_LISTING_PAGES) {
        return -EAGAIN;
    }

    len = afp_enumerateext2_request(q->volume, q->dirid, q->filebitmap,
                                    q->dirbitmap, q->reqcount,
                                    q->startindex + q->asked * q->reqcount,
                                    q->pathname, frame, sizeof(frame));

    if (len < 0) {
        return len;
    }

    out.head_len = (size_t) len;
    memset(&q->pages[slot], 0, sizeof(q->pages[slot]));
    rc = ask(q->volume->server, &q->calls[slot], &out);
    q->asked += rc == 0;
    return rc;
}

/*!
 * @brief Take the oldest page a queue asked for and the caller has not taken
 *
 * @param[in,out] q     the queue, with a page asked for and not taken
 * @param[out]    page  receives the page's entries, which the caller frees
 * @returns the page's result: the server's AFP result, kFPObjectNotFound
 *          past the last entry, or the wait's
 */
int afp_enumerateext2_take(struct afp_listing_queue *q,
                           struct afp_listing *page)
{
    unsigned int slot = (unsigned int)(q->taken % AFP_LISTING_PAGES);
    int rc = afp_call_wait(&q->calls[slot]);
    q->taken++;
    *page = q->pages[slot];
    return rc;
}

/*!
 * @brief End a queue, giving up the pages asked for and not taken
 *
 * A page's reply may fill its entries until its call is given up.
 *
 * @param[in,out] q  the queue, which it frees
 */
void afp_enumerateext2_end(struct afp_listing_queue *q)
{
    for (; q->taken < q->asked; q->taken++) {
        unsigned int slot = (unsigned int)(q->taken % AFP_LISTING_PAGES);
        afp_call_give_up(&q->calls[slot]);
        afp_listing_free(&q->pages[slot]);
    }

    free(q);
}
