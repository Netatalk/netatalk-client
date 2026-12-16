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
 * Northbound: the low and mid levels and the benchmark.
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
 * @returns DSI_REFUSED_RECONNECT_FAILED where a reconnect it began or met
 *          failed, else DSI_REFUSED_NONE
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
 * @brief Disarm an entry's post and take the results of its calls that are
 *        done
 *
 * @param[in,out] post     the entry's post
 * @param[in,out] calls    the entry's calls on their way, each asked of one
 *                         server
 * @param[in]     count    calls in calls, 1 to 64
 * @param[out]    results  receives results[i], afp_call_wait()'s answer for
 *                         calls[i], where done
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
 * @param[in,out] call    the call, which receives its server and is the
 *                        caller's to wait, test or give up once sent
 * @param[in,out] out     the request, which receives its command's wait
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
 * The reply's bytes go into rx, whose hook gives its buffer at the reply's
 * first pass; the slot refuses the ask once the window's gate is closed.
 *
 * @param[in]     server   the fork's server
 * @param[in]     forkid   the fork's number
 * @param[in]     session  the session that gave it
 * @param[in]     offset   the place's first byte
 * @param[in]     count    the bytes it asks, at most rx's maxsize
 * @param[in]     gate     the window's gate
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
 * @brief Write a fork's bytes behind with FPWriteExt, from the caller's bytes
 *
 * The frame is written before the call returns, so the bytes are the
 * caller's again; the reply's offset goes to reply.
 *
 * @param[in]  server   the fork's server
 * @param[in]  forkid   the fork's number
 * @param[in]  session  the session that gave it
 * @param[in]  offset   where the bytes go
 * @param[in]  count    how many
 * @param[in]  data     the bytes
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
 * @brief Send two requests in order and wait for both, the last first
 *
 * Neither request names a fork, whose tie would go to the first send; the
 * second goes only behind a first that left, and starts no reconnect.
 *
 * @param[in]     server   the server
 * @param[in,out] out      the two requests, in their order; each receives its
 *                         length and wait, the second its no-reconnect flag
 * @param[in]     len      the two frames' lengths, or a builder's negative
 *                         errno, which sends neither
 * @param[out]    results  receives each result: its wait's for one sent, else
 *                         its ask's or the first's, or the builder's errno
 */
static void ask_pair(struct afp_server *server, struct dsi_outgoing out[2],
                     const int len[2], int results[2])
{
    struct afp_call calls[2];
    unsigned int sent = 0;

    if (len[0] < 0 || len[1] < 0) {
        results[0] = results[1] = len[0] < 0 ? len[0] : len[1];
        return;
    }

    out[0].head_len = (size_t) len[0];
    out[1].head_len = (size_t) len[1];
    results[0] = ask(server, &calls[0], &out[0]);
    results[1] = results[0];

    if (results[0] == 0) {
        afpc_point(AFPC_POINT_PAIR_SECOND, server);
        out[1].flags |= DSI_SEND_NO_RECONNECT;
        results[1] = ask(server, &calls[1], &out[1]);
        sent = results[1] == 0 ? 2 : 1;
    }

    /* The first is answered before the last, so the thread sleeps once. */
    while (sent > 0) {
        sent--;
        results[sent] = afp_call_wait(&calls[sent]);
    }
}

/*!
 * @brief Create a file with a soft FPCreateFile and open a fork of it behind
 *        the create with FPOpenFork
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
 * @param[out]    results     receives the create's result, then the open's,
 *                            as ask_pair() gives them
 */
void afp_createfile_open(struct afp_volume *volume, unsigned int did,
                         const char *basename, unsigned char forktype,
                         unsigned short accessmode, unsigned short bitmap,
                         struct afp_file_info *fp, int results[2])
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
    ask_pair(volume->server, out, len, results);
}

/*!
 * @brief Set an object's parameters with FPSetFileDirParms and read the
 *        object behind the set with FPGetFileDirParms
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
 *                         ask_pair() gives them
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
    ask_pair(volume->server, out, len, results);
}

/*!
 * @brief Delete a file with FPDelete and copy another onto its name behind
 *        the delete with FPCopyFile
 *
 * For a server that runs a session's requests in order: the copy finds the
 * name the delete freed.
 *
 * @param[in]  volume   volume of both files
 * @param[in]  srcdid   directory of the source
 * @param[in]  srcname  AFP name of the source in srcdid
 * @param[in]  dstdid   directory of the file deleted and of the copy
 * @param[in]  dstname  AFP name of both in dstdid
 * @param[out] results  receives the delete's result, then the copy's, as
 *                      ask_pair() gives them
 */
void afp_delete_copy(struct afp_volume *volume, unsigned int srcdid,
                     const char *srcname, unsigned int dstdid,
                     const char *dstname, int results[2])
{
    char delete_frame[AFP_FRAME_MAX];
    char copy_frame[AFP_FRAME_MAX];
    struct dsi_outgoing out[2] = {
        { .head = delete_frame, .command = afpDelete },
        { .head = copy_frame, .command = afpCopyFile },
    };
    int len[2];
    len[0] = afp_delete_request(volume, dstdid, dstname, delete_frame,
                                sizeof(delete_frame));
    len[1] = afp_copyfile_request(volume, srcdid, srcname, dstdid, dstname,
                                  copy_frame, sizeof(copy_frame));
    ask_pair(volume->server, out, len, results);
}

/*!
 * @brief Set a file's parameters with FPSetFileDirParms and open its data
 *        fork behind the set with FPOpenFork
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
 *                            ask_pair() gives them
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
    ask_pair(volume->server, out, len, results);
}

/*!
 * @brief List a directory's first page and ask for its count behind it
 *
 * The count's FPGetFileDirParms goes behind the page's FPEnumerateExt2:
 * afpd counts a directory's entries as it lists them.
 *
 * @param[in]     volume      volume of the directory
 * @param[in]     dirid       parent of the directory
 * @param[in]     filebitmap  parameters to read for each file
 * @param[in]     dirbitmap   parameters to read for each directory
 * @param[in]     pathname    AFP name of the directory in dirid
 * @param[in,out] l           the listing the page's entries join
 * @param[out]    entries     receives the entries the directory counts,
 *                            AFP's 65 535 at most, or 0 without a count
 * @returns the page's result, as afp_enumerateext2() gives it
 */
int afp_enumerateext2_counted(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              const char *pathname, struct afp_listing *l,
                              unsigned int *entries)
{
    char frame[AFP_FRAME_MAX];
    struct afp_call page, count;
    struct afp_dirent counted;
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

    if (len < 0) {
        return len;
    }

    rc = ask(volume->server, &page, &out);

    if (rc != 0) {
        return rc;
    }

    asked = afp_getfiledirparms_ask(volume, dirid, 0, kFPOffspringCountBit,
                                    pathname, &count, &counted);
    rc = afp_call_wait(&page);

    if (asked == 0 && afp_call_wait(&count) == 0
            && (counted.valid & kFPOffspringCountBit)) {
        *entries = counted.offspring;
    }

    return rc;
}

/*! @brief A directory's pages asked for ahead of their replies, at a stride */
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
