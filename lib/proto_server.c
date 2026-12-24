/*
 *  proto_server.c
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
 * @brief AFP server parameter, message, and sleep requests, and their replies
 *
 * Part of the protocol layer (afp_*): primitives, one call per AFP command.
 * Lane: session.
 * Northbound: the session layer and the low level.
 * Southbound: the DSI layer.
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "codepage.h"
#include "compat.h"
#include "did.h"
#include "dsi.h"
#include "dsi_protocol.h"
#include "forklist.h"
#include "utils.h"

/*!
 * @brief Whether a server's dates are its local time, as AFP 2's are
 *
 * @param[in] server  the server, or NULL
 * @returns 1 when they are
 */
static int server_uses_local_time(const struct afp_server *server)
{
    return server && server->using_version
           && server->using_version->av_number < 30;
}

/*!
 * @brief A time the server's clock has passed: a sample's server time plus
 *        the monotonic time since its arrival, less 1 s per 1,000 s since
 *
 * The sample trails the server's clock, counting whole seconds and arriving
 * after its reply left; the margin allows each clock 500 ppm of drift.
 *
 * @param[in] s       the server, whose clock the monotonic time is read by
 * @param[in] sample  its time_sample, loaded by the caller
 * @returns sixteenths of a second since 1970, or INT64_MIN for no sample
 */
int64_t afp_server_time_passed(const struct afp_server *s, uint64_t sample)
{
    uint32_t now16;
    int64_t age16;

    if (sample == 0) {
        return INT64_MIN;
    }

    now16 = (uint32_t)(s->monotonic() / AFP_SIXTEENTH_NS);
    /* The low half counts sixteenths modulo 2^32; a reading in the sixteenth
     * the arrival was rounded up to has no age yet. */
    age16 = (int32_t)(now16 - (uint32_t) sample);

    if (age16 < 0) {
        age16 = 0;
    }

    return (int64_t)(sample >> 32) * AFP_SIXTEENTHS + age16
           - (age16 + 999) / 1000;
}

/*!
 * @brief Convert an AFP date to a time
 *
 * @param[in] server  the server, whose AFP 2 dates are its local time, or
 *                    NULL
 * @param[in] date    the date in network order
 * @returns the time
 */
time_t afp_date_to_unix(const struct afp_server *server, uint32_t date)
{
    uint32_t wire_seconds = ntohl(date);
    int64_t seconds = wire_seconds;

    /* AFP defines this field as a signed long.  Do the sign extension before
     * applying the 2000 epoch; 0x80000000 is the protocol's unset-date
     * sentinel, not a date in 2068. */
    if (wire_seconds & UINT32_C(0x80000000)) {
        seconds -= INT64_C(0x100000000);
    }

    seconds += AD_DATE_DELTA;

    if (server_uses_local_time(server)) {
        seconds -= server->time_offset;
    }

    return (time_t)seconds;
}

/*!
 * @brief Convert a time to an AFP date
 *
 * A time past what AFP's signed 32 bits from 2000 hold takes the nearest
 * date they hold but 0x80000000, the unset date.
 *
 * @param[in] server  the server, whose AFP 2 dates are its local time, or
 *                    NULL
 * @param[in] date    the time
 * @returns the date in network order
 */
uint32_t afp_date_from_unix(const struct afp_server *server, time_t date)
{
    int64_t seconds = (int64_t)date;

    /* A time this far out is past AFP's dates either way, and the sums
     * below cannot overflow. */
    if (seconds > INT64_C(1) << 32) {
        seconds = INT64_C(1) << 32;
    } else if (seconds < -(INT64_C(1) << 32)) {
        seconds = -(INT64_C(1) << 32);
    }

    seconds -= AD_DATE_DELTA;

    if (server_uses_local_time(server)) {
        seconds += server->time_offset;
    }

    if (seconds > INT32_MAX) {
        seconds = INT32_MAX;
    } else if (seconds <= INT32_MIN) {
        seconds = INT32_MIN + 1;
    }

    return htonl((uint32_t)seconds);
}

/*!
 * @brief Ask a server for its time and volumes with FPGetSrvrParms
 *
 * @param[in,out] server  the server, which afp_getsrvrparms_reply() fills
 * @returns the server's AFP result, or afpc_dsi_send()'s error when the
 *          request fails
 */
int afp_getsrvrparms(struct afp_server *server)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
    }  __attribute__((__packed__)) afp_getsrvrparms_request;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&afp_getsrvrparms_request.dsi_header, &hdr, sizeof(struct dsi_header));
    afp_getsrvrparms_request.command = afpGetSrvrParms;
    return afpc_dsi_send(server, (char *) &afp_getsrvrparms_request,
                         sizeof(afp_getsrvrparms_request), afpGetSrvrParms,
                         NULL);
}


/*!
 * @brief Parse an FPGetSrvrParms reply into the server's time and volumes
 *
 * The volumes change under the list lock, which walkers of every server's
 * volumes hold; a list with a volume attached or mounted is in use and stays.
 *
 * @param[in,out] server  server of the session, which receives the volumes
 * @param[in]     msg     the reply, DSI header first
 * @param[in]     size    bytes of msg
 * @param[in]     ignore  unused
 * @returns 0, or -1 for a reply cut short or a volume list not allocated
 */
int afp_getsrvrparms_reply(struct afp_server *server, char *msg,
                           unsigned int size, void *ignore _U_)
{
    const struct {
        struct dsi_header header __attribute__((__packed__));
        uint32_t time __attribute__((__packed__));
        uint8_t numvolumes;
    }  __attribute__((__packed__)) *afp_getsrvparm_reply = (void *) msg;
    const char *p;
    const char *msg_end;
    struct afp_volume * newvolumes;
    struct afp_volume * oldvolumes;
    unsigned char oldcount;
    size_t header_size = sizeof(struct dsi_header) + sizeof(uint32_t) + sizeof(
                             uint8_t);

    if (size < header_size) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getsrvparm_reply response too short (%u bytes)", size);
        return -1;
    }

    server->connect_time = afp_date_to_unix(NULL, afp_getsrvparm_reply->time);

    if (server_uses_local_time(server)) {
        /* AFP 2.x dates use the server's local clock.  Express subsequent
         * dates on the client's Unix time base, using the server time sampled
         * in this reply. */
        server->time_offset = server->connect_time - time(NULL);
        server->connect_time -= server->time_offset;
    }

    /* The server's time, kept beside the monotonic clock at its arrival */
    if (afp_getsrvparm_reply->time != 0) {
        uint64_t arrived = server->monotonic();
        uint64_t sample = (uint64_t)(uint32_t) server->connect_time << 32
                          | (uint32_t)((arrived + AFP_SIXTEENTH_NS - 1)
                                       / AFP_SIXTEENTH_NS);
        __atomic_store_n(&server->time_sample, sample, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&server->time_sample, 0, __ATOMIC_RELEASE);
    }

    if (something_is_attached(server, NULL) || something_is_mounted(server)) {
        return 0;
    }

    newvolumes = calloc(afp_getsrvparm_reply->numvolumes,
                        sizeof(struct afp_volume));

    if (newvolumes == NULL && afp_getsrvparm_reply->numvolumes > 0) {
        return -1;
    }

    p = msg + header_size;
    msg_end = msg + size;

    for (int i = 0; i < afp_getsrvparm_reply->numvolumes; i++) {
        /* A volume is its flags, its name's length and its name. */
        if (msg_end - p < 2 || msg_end - p - 2 < (unsigned char) p[1]) {
            afp_free_volumes(newvolumes, (unsigned int) i);
            return -1;
        }

        struct afp_volume * vol;

        vol = &newvolumes[i];
        vol->flags = *p;
        vol->server = server;
        dir_cache_init(vol);
        pthread_mutex_init(&vol->open_forks_mutex, NULL);
        pthread_mutex_init(&vol->startup_mutex, NULL);
        pthread_cond_init(&vol->startup_condition_cond, NULL);
        afp_open_lock_init(&vol->open_lock);
        p++;
        p += copy_from_pascal(vol->volume_name, p,
                              sizeof(vol->volume_name)) + 1;

        /* Here's the logic; until we call openvol, we should
         * first use the AFP version to figure out what the
         * format of the volume name is.  In openvol, we use
         * the volume attributes bit (since we have it then).
         */

        if (server->using_version->av_number < 30)
            convert_mac_roman_to_utf8(vol->volume_name,
                                      strnlen(vol->volume_name, sizeof(vol->volume_name)),
                                      vol->volume_name_printable,
                                      AFP_VOLUME_NAME_UTF8_LEN);
        else
            convert_utf8dec_to_utf8pre(vol->volume_name,
                                       strnlen(vol->volume_name, sizeof(vol->volume_name)),
                                       vol->volume_name_printable,
                                       AFP_VOLUME_NAME_UTF8_LEN);
    }

    afp_lock_server_list();
    oldvolumes = server->volumes;
    oldcount = server->num_volumes;
    server->num_volumes = afp_getsrvparm_reply->numvolumes;
    server->volumes = newvolumes;
    afp_unlock_server_list();
    afp_free_volumes(oldvolumes, oldcount);
    return 0;
}


/*!
 * @brief Copy the message an FPGetSrvrMsg reply carries
 *
 * @param[in]  server  unused
 * @param[in]  buf     the reply
 * @param[in]  size    its length
 * @param[out] other   receives AFP_LOGINMESG_LEN bytes of message, or NULL
 * @returns 0, or -1 for a reply cut short or a message that runs past it
 */
int afp_getsrvrmsg_reply(struct afp_server *server _U_,
                         char *buf, unsigned int size, void *other)
{
    struct afp_getsrvrmsg_reply_packet {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint16_t messagetype;
        uint16_t messagebitmap;
    }  __attribute__((__packed__)) * afp_getsrvrmsg_reply = (void *) buf;
    char *mesg = other;
    char *src;
    size_t rest;
    size_t width;
    size_t length;
    uint16_t length16;

    if (size < sizeof(struct afp_getsrvrmsg_reply_packet)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "getsrvrmsg response too short (%u bytes)", size);
        return -1;
    }

    if (mesg == NULL) {
        return 0;
    }

    src = buf + sizeof(struct afp_getsrvrmsg_reply_packet);
    rest = size - sizeof(struct afp_getsrvrmsg_reply_packet);
    width = (ntohs(afp_getsrvrmsg_reply->messagebitmap)
             & AFP_GETSRVRMSG_UTF8) ? 2 : 1;

    if (rest < width) {
        return -1;
    }

    if (width == 2) {
        memcpy(&length16, src, sizeof(length16));
        length = ntohs(length16);
    } else {
        length = (unsigned char) src[0];
    }

    if (length > rest - width) {
        return -1;
    }

    if (width == 2) {
        copy_from_pascal_two(mesg, src, AFP_LOGINMESG_LEN);
    } else {
        copy_from_pascal(mesg, src, AFP_LOGINMESG_LEN);
    }

    return 0;
}

/*!
 * @brief Ask a server for its login or server message with FPGetSrvrMsg
 *
 * @param[in]  server       the server
 * @param[in]  messagetype  AFPMESG_LOGIN or AFPMESG_SERVER
 * @param[in]  utf8         1 to ask for the message in UTF-8
 * @param[out] mesg         receives AFP_LOGINMESG_LEN bytes, or NULL
 * @returns the server's AFP result, or afpc_dsi_send()'s error when the
 *          request fails
 */
int afp_getsrvrmsg(struct afp_server *server, unsigned short messagetype,
                   unsigned char utf8, char *mesg)
{
    int rc;
    struct afp_getsrvrmsg_request_packet {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint16_t messagetype __attribute__((__packed__));
        uint16_t messagebitmap __attribute__((__packed__));
    }  __attribute__((__packed__)) afp_getsrvrmsg_request;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&afp_getsrvrmsg_request.dsi_header, &hdr, sizeof(struct dsi_header));
    afp_getsrvrmsg_request.command = afpGetSrvrMsg;
    afp_getsrvrmsg_request.pad = 0;
    afp_getsrvrmsg_request.messagetype = htons(messagetype);
    afp_getsrvrmsg_request.messagebitmap =
        htons(AFP_GETSRVRMSG_GETMSG | (utf8 ? AFP_GETSRVRMSG_UTF8 : 0));
    /* Get the message, and yes, we support UTF8 */
    rc = afpc_dsi_send(server, (char *) &afp_getsrvrmsg_request,
                       sizeof(afp_getsrvrmsg_request), afpGetSrvrMsg,
                       (void *) mesg);
    return rc;
}

/*!
 * @brief Tell a server the session is going to sleep, with FPZzzzz
 *
 * @param[in] server  the server
 * @returns the server's AFP result, or afpc_dsi_send()'s error when the
 *          request fails
 */
int afp_zzzzz(struct afp_server *server)
{
    struct {
        struct dsi_header dsi_header __attribute__((__packed__));
        uint8_t command;
        uint8_t pad;
        uint32_t reserved;
    }  __attribute__((__packed__)) request;
    struct dsi_header hdr;
    afpc_dsi_setup_header(server, &hdr, DSI_DSICommand);
    memcpy(&request.dsi_header, &hdr, sizeof(struct dsi_header));
    request.command = afpZzzzz;
    request.pad = 0;
    request.reserved = 0;
    return afpc_dsi_send(server, (char *) &request, sizeof(request), afpZzzzz,
                         NULL);
}
