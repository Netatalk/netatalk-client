/*
    afp_fake_server.c: the server end of an AFP session for the unit tests

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

/*!
 * @file
 * @brief The fake AFP server's thread, which answers from the test's knobs
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "afp_fake_server.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "lib/forklist.h"
#include "lib/midlevel.h"
#include "lib/uam_registry.h"
#include "lib/utils.h"

/* The largest request read; a larger one ends the server. */
#define AFP_FAKE_SERVER_MAX_REQUEST 65536U
/* A reply goes out in pieces no socket's buffer is smaller than. */
#define AFP_FAKE_SERVER_PIECE 4096U
/* A write of one quantum and its command fit the largest request read. */
#define AFP_FAKE_SERVER_QUANTUM (AFP_FAKE_SERVER_MAX_REQUEST - 64U)
/* Waits go in poll() slices: OpenBSD 8.0's accept() and connect() can miss a
 * completed connection, and macOS's read() a socketpair peer's shutdown. */
#define AFP_FAKE_SERVER_SLICE_MS 50
#define AFP_FAKE_SERVER_CONNECT_WAIT_MS 5000

/*!
 * @brief Read len bytes from a stream that may deliver them in pieces
 *
 * Each piece is waited for in poll() slices, so no read() sleeps.
 *
 * @param[in]  fd   the descriptor
 * @param[out] buf  receives the bytes
 * @param[in]  len  bytes to read
 * @returns 0, or -1 when the stream ends or fails first
 */
static int read_full(int fd, void *buf, size_t len)
{
    size_t done = 0;

    while (done < len) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        ssize_t n;

        if (poll(&pfd, 1, AFP_FAKE_SERVER_SLICE_MS) <= 0) {
            continue;
        }

        n = read(fd, (char *) buf + done, len - done);

        if (n < 0 && errno == EINTR) {
            continue;
        }

        if (n <= 0) {
            return -1;
        }

        done += (size_t) n;
    }

    return 0;
}

/*!
 * @brief Write len bytes to a stream that may take them in pieces
 *
 * @param[in] fd   the descriptor
 * @param[in] buf  the bytes
 * @param[in] len  bytes to write
 * @returns 0, or -1 when a write fails
 */
static int write_full(int fd, const void *buf, size_t len)
{
    size_t done = 0;

    while (done < len) {
        ssize_t n = write(fd, (const char *) buf + done, len - done);

        if (n < 0 && errno == EINTR) {
            continue;
        }

        if (n <= 0) {
            return -1;
        }

        done += (size_t) n;
    }

    return 0;
}

/*!
 * @brief Whether the client's end holds back the bytes it has yet to give
 *
 * Below its mark a socket polls empty; FreeBSD 15's gives a read none either.
 *
 * @param[in] fake  the fake server
 * @param[in] fd    the client's descriptor
 * @param[in] left  the bytes written that the receiver has not read
 * @returns 1 when it holds them back, 0 otherwise
 */
static int held_back(const struct afp_fake_server *fake, int fd,
                     uint64_t left)
{
    struct pollfd pfd = { fd, POLLIN, 0 };
    int mark = fake->server->rx_lowat;
    return mark > 1 && left < (uint64_t) mark && poll(&pfd, 1, 0) == 0;
}

/*!
 * @brief Run the receiver to end, as the loop thread would, unless held back
 *
 * A frame's last piece reaches the receiver's mark and is always read.
 *
 * @param[in] fake  the fake server
 * @param[in] end   the client's stats.rx_bytes to reach
 * @returns 0, or -1 when the receiver fails or the client's descriptor is gone
 */
static int deliver(const struct afp_fake_server *fake, uint64_t end)
{
    while (fake->server->stats.rx_bytes < end) {
        uint64_t before = fake->server->stats.rx_bytes;
        int fd = __atomic_load_n(&fake->server->fd, __ATOMIC_ACQUIRE);

        if (fd < 0 || afpc_dsi_recv(fake->server) < 0) {
            return -1;
        }

        if (fake->server->stats.rx_bytes == before
                && held_back(fake, fd, end - before)) {
            return 0;
        }
    }

    return 0;
}

/*!
 * @brief Write a reply's bytes to the connection it answers
 *
 * The server's thread alone reads a socketpair's client end: a piece must fit
 * its buffer beside the bytes held back; a listener's client has its own loop.
 *
 * @param[in] fake  the fake server
 * @param[in] fd    the connection
 * @param[in] buf   the reply, DSI header first
 * @param[in] len   bytes of buf
 * @returns 0, or -1 when a write or the receiver fails
 */
static int send_reply(const struct afp_fake_server *fake, int fd,
                      const void *buf, size_t len)
{
    uint64_t end;

    if (fake->listener >= 0) {
        return write_full(fd, buf, len);
    }

    end = fake->server->stats.rx_bytes;

    for (size_t done = 0; done < len;) {
        size_t piece = len - done;

        if (piece > AFP_FAKE_SERVER_PIECE) {
            piece = AFP_FAKE_SERVER_PIECE;
        }

        end += piece;

        if (write_full(fd, (const char *) buf + done, piece) < 0
                || deliver(fake, end) < 0) {
            return -1;
        }

        done += piece;
    }

    return 0;
}

/*!
 * @brief Whether an AFP command names an open fork after its pad byte
 *
 * @param[in] command  the AFP command
 * @returns 1 for a fork's command, 0 for another
 */
static int names_a_fork(uint8_t command)
{
    switch (command) {
    case afpByteRangeLock:
    case afpCloseFork:
    case afpFlushFork:
    case afpGetForkParms:
    case afpRead:
    case afpSetForkParms:
    case afpWrite:
    case afpByteRangeLockExt:
    case afpReadExt:
    case afpWriteExt:
    case afpSyncFork:
        return 1;

    default:
        return 0;
    }
}

/*!
 * @brief Whether a command names a volume by its ID after its first two bytes
 *
 * @param[in] command  the AFP command
 * @returns 1 for one that does, else 0
 */
static int names_a_volume(uint8_t command)
{
    switch (command) {
    case afpCloseVol:
    case afpCopyFile:
    case afpCreateDir:
    case afpCreateFile:
    case afpDelete:
    case afpEnumerate:
    case afpEnumerateExt:
    case afpEnumerateExt2:
    case afpExchangeFiles:
    case afpFlush:
    case afpGetExtAttr:
    case afpGetFileDirParms:
    case afpGetVolParms:
    case afpListExtAttrs:
    case afpMoveAndRename:
    case afpOpenDir:
    case afpOpenFork:
    case afpRemoveExtAttr:
    case afpRename:
    case afpResolveID:
    case afpSetDirParms:
    case afpSetExtAttr:
    case afpSetFileDirParms:
    case afpSetFileParms:
    case afpSetVolParms:
        return 1;

    default:
        return 0;
    }
}

/*!
 * @brief Whether a read-only filesystem refuses a command
 *
 * afpd refuses a write open, a create, a delete and a directory's mode or
 * owner change there; the fake also refuses a length and a file's parameters.
 *
 * @param[in] command  the AFP command
 * @param[in] access   the access an FPOpenFork asks for
 * @returns 1 for a command refused, 0 for another
 */
static int refused_read_only(uint8_t command, uint16_t access)
{
    switch (command) {
    case afpOpenFork:
        return (access & AFP_OPENFORK_ALLOWWRITE) != 0;

    case afpCreateFile:
    case afpCreateDir:
    case afpDelete:
    case afpSetForkParms:
    case afpSetDirParms:
    case afpSetFileDirParms:
        return 1;

    default:
        return 0;
    }
}

/*!
 * @brief Append a 16-bit value in network order
 *
 * @param[out] p      where the value goes
 * @param[in]  value  the value
 * @returns the byte after the value
 */
static unsigned char *put16(unsigned char *p, uint16_t value)
{
    value = htons(value);
    memcpy(p, &value, sizeof(value));
    return p + 2;
}

/*!
 * @brief Append a 32-bit value in network order
 *
 * @param[out] p      where the value goes
 * @param[in]  value  the value
 * @returns the byte after the value
 */
static unsigned char *put32(unsigned char *p, uint32_t value)
{
    value = htonl(value);
    memcpy(p, &value, sizeof(value));
    return p + 4;
}

/*!
 * @brief Give the name of a file FPEnumerateExt2 lists
 *
 * @param[out] name  receives e and the file's number in five digits, then x
 *                   up to len bytes, and a NUL
 * @param[in]  file  the file, from 1 to 99999
 * @param[in]  len   the name's bytes, 6 to 100
 */
void afp_fake_server_listed_name(char name[101], uint32_t file, uint16_t len)
{
    char number[16];
    snprintf(number, sizeof(number), "e%05u", (unsigned int) file);
    memset(name, 'x', len);
    memcpy(name, number, 6);
    name[len] = '\0';
}

/*!
 * @brief Append a Pascal string, its length byte first
 *
 * @param[out] p     where the string goes
 * @param[in]  text  the string, 255 bytes at most
 * @returns the byte after the string
 */
static unsigned char *put_pascal(unsigned char *p, const char *text)
{
    size_t len = strlen(text);
    *p++ = (unsigned char) len;
    memcpy(p, text, len);
    return p + len;
}

/*!
 * @brief Build the block of an FPGetSrvrInfo reply
 *
 * Every server writes the signature's offset whatever kSrvrSig says, and
 * afpd writes the other three offsets and their fields whatever the flags.
 *
 * @param[in]  fake   the fake server
 * @param[out] block  receives the block, 512 bytes at most
 * @returns the length of the block
 */
static size_t status_block(const struct afp_fake_server *fake,
                           unsigned char *block)
{
    const char *machine = fake->machine_type ? fake->machine_type
                          : "Netatalk4.2.3";
    const char *name = fake->server_name ? fake->server_name : "fake";
    int netatalk = fake->afpd_offsets
                   || afp_identify_machine_type(machine)
                   == AFPC_SERVER_TYPE_NETATALK;
    unsigned char *p = put_pascal(block + 10, name);
    unsigned char *offsets;

    if ((p - block) & 1) {
        *p++ = 0;
    }

    offsets = p;
    p += 2;

    if (netatalk || (fake->status_flags & kSupportsTCP)) {
        p += 2;
    }

    if (netatalk || (fake->status_flags & kSupportsDirServices)) {
        p += 2;
    }

    if (netatalk || (fake->status_flags & kSupportsUTF8SrvrName)) {
        p += 2;
    }

    put16(block, fake->bad_status ? 0xffff : (uint16_t)(p - block));
    p = put_pascal(p, machine);
    put16(block + 2, (uint16_t)(p - block));
    {
        static const char *const default_versions[] = { "AFP3.4", NULL };
        const char *const *versions = fake->versions ? fake->versions
                                      : default_versions;
        unsigned char *count_pos = p++;
        unsigned char count = 0;

        for (; versions[count] != NULL; count++) {
            p = put_pascal(p, versions[count]);
        }

        *count_pos = count;
    }
    put16(block + 4, (uint16_t)(p - block));
    {
        static const char *const default_uams[] = {
            "No User Authent", "Cleartxt Passwrd", NULL
        };
        const char *const *uams = fake->uams ? fake->uams : default_uams;
        unsigned char *count_pos = p++;
        unsigned char count = 0;

        for (; uams[count] != NULL; count++) {
            p = put_pascal(p, uams[count]);
        }

        *count_pos = count;
    }
    put16(block + 6, 0);
    put16(block + 8, fake->status_flags);
    offsets = put16(offsets, (uint16_t)(p - block));
    memcpy(p, AFP_FAKE_SERVER_SIGNATURE, AFP_SIGNATURE_LEN);
    p += AFP_SIGNATURE_LEN;

    if (netatalk || (fake->status_flags & kSupportsTCP)) {
        offsets = put16(offsets, (uint16_t)(p - block));
        *p++ = 0;
    }

    if (netatalk || (fake->status_flags & kSupportsDirServices)) {
        offsets = put16(offsets, (uint16_t)(p - block));
        *p++ = 0;
    }

    if (netatalk || (fake->status_flags & kSupportsUTF8SrvrName)) {
        put16(offsets, (uint16_t)(p - block));
        p = put16(p, (uint16_t) strlen(name));
        memcpy(p, name, strlen(name));
        p += strlen(name);
    }

    return (size_t)(p - block);
}

/*!
 * @brief Record the command, length and first bytes of the first 64 requests
 *
 * @param[in,out] fake     the fake server
 * @param[in]     payload  the request's AFP bytes
 * @param[in]     length   the request's length
 */
static void record(struct afp_fake_server *fake, const unsigned char *payload,
                   uint32_t length)
{
    pthread_mutex_lock(&fake->lock);

    if (fake->ncommands < sizeof(fake->commands)) {
        size_t kept = length < sizeof(fake->requests[0])
                      ? length : sizeof(fake->requests[0]);
        memcpy(fake->requests[fake->ncommands], payload, kept);
        fake->lengths[fake->ncommands] = length;
        fake->commands[fake->ncommands++] = payload[0];
    }

    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Give the node ID of the file a request names
 *
 * @param[in] fake     the fake server
 * @param[in] payload  the request's AFP bytes, its path's type at byte 12
 * @param[in] length   the length of payload
 * @returns params_cnid, plus a number from the name with cnid_by_name
 */
static uint32_t named_cnid(const struct afp_fake_server *fake,
                           const unsigned char *payload, uint32_t length)
{
    /* The name follows a hint and a length of two bytes, or a length of one. */
    const uint32_t at = length > 12 && payload[12] == kFPUTF8Name ? 19U : 14U;
    uint32_t named = 0;

    if (!fake->cnid_by_name || fake->params_cnid == 0 || length <= at) {
        return fake->params_cnid;
    }

    for (uint32_t i = at; i < length; i++) {
        named = named * 31U + (payload[i] | 0x20U);
    }

    return fake->params_cnid + 1U + named % 999983U;
}

/*!
 * @brief The node ID an open fork's number holds, with forks numbered
 *
 * @param[in,out] fake    the fake server
 * @param[in]     number  the fork's number
 * @returns the node ID, or 0 for a number no open fork holds
 */
static uint32_t numbered_fork(struct afp_fake_server *fake, uint16_t number)
{
    const unsigned int i = (unsigned int) number - AFP_FAKE_SERVER_FORK;
    uint32_t cnid = 0;
    pthread_mutex_lock(&fake->lock);

    if (number >= AFP_FAKE_SERVER_FORK
            && i < sizeof(fake->fork_cnids) / sizeof(fake->fork_cnids[0])) {
        cnid = fake->fork_cnids[i];
    }

    pthread_mutex_unlock(&fake->lock);
    return cnid;
}

/*!
 * @brief Give an open fork the lowest free number, with forks numbered
 *
 * @param[in,out] fake  the fake server
 * @param[in]     cnid  the opened file's node ID
 * @returns the number, or AFP_FAKE_SERVER_FORK + 8 where none is free
 */
static uint16_t number_fork(struct afp_fake_server *fake, uint32_t cnid)
{
    const unsigned int n = sizeof(fake->fork_cnids)
                           / sizeof(fake->fork_cnids[0]);
    unsigned int i = 0;
    pthread_mutex_lock(&fake->lock);

    while (i < n && fake->fork_cnids[i] != 0) {
        i++;
    }

    if (i < n) {
        fake->fork_cnids[i] = cnid;
    }

    pthread_mutex_unlock(&fake->lock);
    return (uint16_t)(AFP_FAKE_SERVER_FORK + i);
}

/*!
 * @brief Free a closed fork's number, with forks numbered
 *
 * @param[in,out] fake    the fake server
 * @param[in]     number  the fork's number
 */
static void unnumber_fork(struct afp_fake_server *fake, uint16_t number)
{
    const unsigned int i = (unsigned int) number - AFP_FAKE_SERVER_FORK;
    pthread_mutex_lock(&fake->lock);

    if (number >= AFP_FAKE_SERVER_FORK
            && i < sizeof(fake->fork_cnids) / sizeof(fake->fork_cnids[0])) {
        fake->fork_cnids[i] = 0;
    }

    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Read the name a request's path carries
 *
 * @param[in]  payload  the request's AFP bytes
 * @param[in]  length   the length of payload
 * @param[in]  at       the path's type byte
 * @param[out] name     receives the name, its first 31 bytes, NUL-ended
 * @returns the byte after the path, or 0 for a path past the request
 */
static uint32_t path_name(const unsigned char *payload, uint32_t length,
                          uint32_t at, char name[32])
{
    uint32_t len;
    uint32_t from;

    /* A UTF-8 path's hint and two-byte length, or a length of one byte */
    if (at + 2U > length) {
        return 0;
    }

    if (payload[at] == kFPUTF8Name) {
        if (at + 7U > length) {
            return 0;
        }

        len = ((uint32_t) payload[at + 5U] << 8) | payload[at + 6U];
        from = at + 7U;
    } else {
        len = payload[at + 1U];
        from = at + 2U;
    }

    if (from + len > length) {
        return 0;
    }

    memcpy(name, payload + from, len < 31U ? len : 31U);
    name[len < 31U ? len : 31U] = '\0';
    return from + len;
}

/*!
 * @brief The table's object at a folder and name
 *
 * @param[in] fake  the fake server
 * @param[in] did   the folder
 * @param[in] name  the name
 * @returns the object, or NULL for none
 */
struct afp_fake_object *afp_fake_server_object(struct afp_fake_server *fake,
                                               uint32_t did,
                                               const char *name)
{
    for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS; i++) {
        struct afp_fake_object *o = &fake->objects[i];

        if (o->did != 0 && o->did == did
                && (fake->table_folds_case ? strcasecmp(o->name, name)
                    : strcmp(o->name, name)) == 0) {
            return o;
        }
    }

    return NULL;
}

/*!
 * @brief Find, move, delete or add the table's object a request names
 *
 * @param[in,out] fake     the fake server, its lock held
 * @param[in]     payload  the request's AFP bytes
 * @param[in]     length   the length of payload
 * @param[out]    found    receives the object a request finds
 * @returns the request's AFP result as afpd's would be
 */
static int32_t apply_table(struct afp_fake_server *fake,
                           const unsigned char *payload, uint32_t length,
                           struct afp_fake_object **found)
{
    char name[32];
    char folder[32];
    char new_name[32];
    struct afp_fake_object *o;
    uint32_t did;
    uint32_t dst_did;
    uint32_t at;

    /* FPResolveID: the file its File ID names, which no folder's answers */
    if (payload[0] == afpResolveID && length >= 8) {
        memcpy(&did, payload + 4, sizeof(did));
        did = ntohl(did);

        for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS; i++) {
            if (fake->objects[i].did && !fake->objects[i].isdir
                    && fake->objects[i].cnid == did) {
                *found = &fake->objects[i];
                return kFPNoErr;
            }
        }

        return kFPIDNotFound;
    }

    if (length < 12) {
        return kFPNoErr;
    }

    memcpy(&did, payload + 4, sizeof(did));
    did = ntohl(did);

    switch (payload[0]) {
    case afpGetFileDirParms:
    case afpOpenFork:
        if (path_name(payload, length, 12, name) == 0) {
            return kFPParamErr;
        }

        o = afp_fake_server_object(fake, did, name);

        /* An object by its own ID with an empty name: a folder, or a file
         * for FPGetFileDirParms as Netatalk main, unless refused. */
        for (unsigned int i = 0; !o && name[0] == '\0'
                && i < AFP_FAKE_SERVER_OBJECTS; i++) {
            if (!fake->objects[i].did || fake->objects[i].cnid != did) {
                continue;
            }

            if (!fake->objects[i].isdir && (payload[0] != afpGetFileDirParms
                                            || fake->file_number_refusal)) {
                return payload[0] == afpGetFileDirParms
                       ? fake->file_number_refusal : kFPObjectNotFound;
            }

            o = &fake->objects[i];
        }

        if (!o) {
            return kFPObjectNotFound;
        }

        *found = o;
        return payload[0] == afpOpenFork && o->isdir ? kFPObjectTypeErr
               : kFPNoErr;

    case afpDelete:
        if (path_name(payload, length, 8, name) == 0) {
            return kFPParamErr;
        }

        o = afp_fake_server_object(fake, did, name);

        if (!o) {
            return kFPObjectNotFound;
        }

        o->did = 0;
        return kFPNoErr;

    case afpCreateFile:
        if (path_name(payload, length, 8, name) == 0) {
            return kFPParamErr;
        }

        if (afp_fake_server_object(fake, did, name)) {
            return (payload[1] & kFPHardCreate) ? kFPNoErr : kFPObjectExists;
        }

        for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS; i++) {
            if (fake->objects[i].did == 0) {
                o = &fake->objects[i];
                o->did = did;
                snprintf(o->name, sizeof(o->name), "%s", name);
                o->cnid = fake->next_cnid ? fake->next_cnid : 900U;
                fake->next_cnid = o->cnid + 1U;
                o->isdir = 0;
                o->data = 0;
                return kFPNoErr;
            }
        }

        return kFPDiskFull;

    case afpMoveAndRename:
        memcpy(&dst_did, payload + 8, sizeof(dst_did));
        dst_did = ntohl(dst_did);
        at = path_name(payload, length, 12, name);
        at = at ? path_name(payload, length, at, folder) : 0;
        at = at ? path_name(payload, length, at, new_name) : 0;

        if (at == 0) {
            return kFPParamErr;
        }

        o = afp_fake_server_object(fake, did, name);

        if (!o) {
            return kFPObjectNotFound;
        }

        /* As afpd's move, which tests rename-inhibit alone */
        if (o->attributes & kFPRenameInhibitBit) {
            return kFPObjectLocked;
        }

        if (folder[0] != '\0') {
            const struct afp_fake_object *into =
                afp_fake_server_object(fake, dst_did, folder);

            if (!into || !into->isdir) {
                return kFPObjectNotFound;
            }

            dst_did = into->cnid;
        }

        if (new_name[0] == '\0') {
            snprintf(new_name, sizeof(new_name), "%s", name);
        }

        /* A volume that folds case takes another case of its own name. */
        if (afp_fake_server_object(fake, dst_did, new_name) != NULL
                && (afp_fake_server_object(fake, dst_did, new_name) != o
                    || !fake->table_folds_case)) {
            return kFPObjectExists;
        }

        o->did = dst_did;
        snprintf(o->name, sizeof(o->name), "%s", new_name);
        return kFPNoErr;

    case afpCopyFile: {
        struct afp_fake_object *copy = NULL;

        if (length < 14) {
            return kFPParamErr;
        }

        memcpy(&dst_did, payload + 10, sizeof(dst_did));
        dst_did = ntohl(dst_did);
        at = path_name(payload, length, 14, name);
        at = at ? path_name(payload, length, at, folder) : 0;
        at = at ? path_name(payload, length, at, new_name) : 0;

        if (at == 0) {
            return kFPParamErr;
        }

        o = afp_fake_server_object(fake, did, name);

        if (!o) {
            return kFPObjectNotFound;
        }

        if (afp_fake_server_object(fake, dst_did, new_name)) {
            return kFPObjectExists;
        }

        for (unsigned int i = 0; i < AFP_FAKE_SERVER_OBJECTS && !copy; i++) {
            if (fake->objects[i].did == 0) {
                copy = &fake->objects[i];
            }
        }

        if (!copy) {
            return kFPDiskFull;
        }

        copy->did = dst_did;
        snprintf(copy->name, sizeof(copy->name), "%s", new_name);
        copy->cnid = fake->next_cnid ? fake->next_cnid : 900U;
        fake->next_cnid = copy->cnid + 1U;
        copy->isdir = 0;

        if (fake->copy_taken) {
            copy->data = fake->copy_taken;
            fake->copy_taken = 0;
            return kFPObjectExists;
        }

        copy->data = o->data;
        return kFPNoErr;
    }

    case afpExchangeFiles: {
        struct afp_fake_object *other;
        uint32_t data;
        memcpy(&dst_did, payload + 8, sizeof(dst_did));
        dst_did = ntohl(dst_did);
        at = path_name(payload, length, 12, name);
        at = at ? path_name(payload, length, at, new_name) : 0;

        if (at == 0) {
            return kFPParamErr;
        }

        o = afp_fake_server_object(fake, did, name);
        other = afp_fake_server_object(fake, dst_did, new_name);

        if (!o || !other) {
            return kFPObjectNotFound;
        }

        /* Each name keeps its node ID over the other's contents. */
        data = o->data;
        o->data = other->data;
        other->data = data;
        return kFPNoErr;
    }

    default:
        return kFPNoErr;
    }
}

/*!
 * @brief Answer a request by its AFP command
 *
 * @param[in,out] fake     the fake server, which counts the forks it opens
 * @param[in]     fd       the connection to answer on
 * @param[in]     request  the request's DSI header
 * @param[in]     payload  the request's AFP bytes
 * @param[in]     length   the length of payload
 * @returns 0, or -1 to end the connection
 */
static int answer(struct afp_fake_server *fake, int fd,
                  const struct dsi_header *request,
                  const unsigned char *payload, uint32_t length)
{
    struct dsi_header header;
    unsigned char data[256];
    unsigned char *listing = NULL;
    unsigned char *bytes = NULL;
    const void *body = data;
    uint32_t body_len = 0;
    int ret;
    int32_t result = kFPNoErr;
    uint64_t offset;
    uint64_t count;
    uint16_t value;
    uint16_t access = 0;
    uint16_t bitmap = 0;
    int refused = 0;
    int32_t listed_refusal = kFPNoErr;
    int32_t table_result = kFPNoErr;
    uint16_t fork_number;
    int other_volume = 0;
    struct afp_fake_object *found = NULL;
    uint32_t found_cnid = 0;
    uint32_t found_data = 0;
    uint32_t found_did = 0;
    uint16_t found_attributes = 0;
    char found_name[32] = "";
    int found_dir = 0;
    /* A file the table's FPGetFileDirParms found by its own number */
    int found_by_number = 0;
    int dropped;
    int cut = 0;
    int counts;
    unsigned int nth = payload[0] == afpReadExt ? fake->reads_seen++ : 0;

    if (payload[0] == afpOpenFork && length >= 12) {
        memcpy(&value, payload + 10, sizeof(value));
        access = ntohs(value);
    }

    if ((payload[0] == afpGetFileDirParms || payload[0] == afpSetFileDirParms
            || payload[0] == afpSetDirParms || payload[0] == afpResolveID)
            && length >= 10) {
        memcpy(&value, payload + 8, sizeof(value));
        bitmap = ntohs(value);
    }

    if (payload[0] == afpGetForkParms && length >= 6) {
        memcpy(&value, payload + 4, sizeof(value));
        bitmap = ntohs(value);
    }

    /* A request for the offspring count in a directory's bitmap with no
     * file's gets the listed directory's count alone. */
    counts = payload[0] == afpGetFileDirParms && fake->listing_entries
             && length >= 12 && bitmap == 0
             && (payload[10] & (kFPOffspringCountBit >> 8));

    if ((payload[0] == afpSetFileDirParms || payload[0] == afpSetDirParms)
            && length >= 10) {
        uint32_t id;
        fake->set_bitmap = bitmap;
        fake->set_bitmaps |= bitmap;

        /* The privileges are the highest bit's, so they end the request, as
         * a directory's owner or group does. */
        if ((bitmap & kFPUnixPrivsBit) && length >= 26) {
            memcpy(&id, payload + length - 16, sizeof(id));
            fake->set_uid = ntohl(id);
            memcpy(&id, payload + length - 12, sizeof(id));
            fake->set_gid = ntohl(id);
        } else if ((bitmap & (kFPOwnerIDBit | kFPGroupIDBit)) && length >= 14) {
            memcpy(&id, payload + length - 4, sizeof(id));

            if (!(bitmap & kFPGroupIDBit)) {
                fake->set_uid = ntohl(id);
            } else {
                fake->set_gid = ntohl(id);

                if ((bitmap & kFPOwnerIDBit) && length >= 18) {
                    memcpy(&id, payload + length - 8, sizeof(id));
                    fake->set_uid = ntohl(id);
                }
            }
        }
    }

    if (names_a_fork(payload[0]) && length >= 4) {
        memcpy(&value, payload + 2, sizeof(value));
    } else {
        value = 0;
    }

    fork_number = ntohs(value);

    if (fake->volume_ids_by_session && names_a_volume(payload[0])
            && length >= 4) {
        uint16_t vid;
        const uint16_t open = __atomic_load_n(&fake->volume_id,
                                              __ATOMIC_ACQUIRE);
        memcpy(&vid, payload + 2, sizeof(vid));
        other_volume = ntohs(vid) != (open ? open : 1);
    }

    pthread_mutex_lock(&fake->lock);

    /* A test may change the refusal while a session runs. */
    if (payload[0] == __atomic_load_n(&fake->refuse, __ATOMIC_ACQUIRE)) {
        refused = fake->refuse_skip == 0
                  || fake->refuse_seen == fake->refuse_skip;
        fake->refuse_seen++;
    }

    for (unsigned int i = 0; i < AFP_FAKE_SERVER_REFUSALS; i++) {
        if (fake->refusals[i].command == payload[0]
                && fake->refusals[i].seen++ == fake->refusals[i].nth) {
            listed_refusal = fake->refusals[i].code;
        }
    }

    /* A refused request leaves the table as it was. */
    if (fake->table && !refused && listed_refusal == kFPNoErr && !other_volume
            && !(fake->read_only && refused_read_only(payload[0], access))) {
        table_result = apply_table(fake, payload, length, &found);
    }

    if (found) {
        uint32_t asked;
        memcpy(&asked, payload + 4, sizeof(asked));
        found_cnid = found->cnid;
        found_data = found->data;
        found_did = found->did;
        found_attributes = found->attributes;
        snprintf(found_name, sizeof(found_name), "%s", found->name);
        found_dir = found->isdir;
        found_by_number = payload[0] == afpGetFileDirParms && !found_dir
                          && ntohl(asked) == found_cnid;
    }

    dropped = fake->drop && payload[0] == fake->drop
              && fake->drop_seen++ == fake->drop_nth;
    pthread_mutex_unlock(&fake->lock);

    if (refused && fake->refuse_cuts && payload[0] == afpSetForkParms
            && length >= 14 && payload[4] == (kFPExtDataForkLenBit >> 8)
            && payload[5] == (kFPExtDataForkLenBit & 0xff)) {
        memcpy(&offset, payload + 6, sizeof(offset));
        fake->data_length = (uint32_t) ntoh64(offset);
    }

    if (names_a_fork(payload[0])
            && (fake->forks_numbered ? numbered_fork(fake, fork_number) == 0
                : __atomic_load_n(&fake->forks_open, __ATOMIC_RELAXED) == 0
                || fork_number != AFP_FAKE_SERVER_FORK)) {
        /* afpd refuses a fork it never opened, or has closed. */
        result = kFPParamErr;
    } else if (other_volume) {
        /* afpd refuses a volume ID its session did not open. */
        result = kFPParamErr;
    } else if (listed_refusal != kFPNoErr) {
        result = listed_refusal;
    } else if (refused
               || (fake->refuse_privs && payload[0] == afpSetFileDirParms
                   && (bitmap & kFPUnixPrivsBit))) {
        result = fake->refusal ? fake->refusal : kFPAccessDenied;
    } else if (table_result != kFPNoErr) {
        result = table_result;
    } else if (fake->refuse_unlock && payload[0] == afpByteRangeLockExt
               && length >= 2 && (payload[1] & ByteRangeLock_Unlock)) {
        result = kFPRangeNotLocked;
    } else if (fake->read_only && refused_read_only(payload[0], access)) {
        result = kFPVolLocked;
    } else if (payload[0] == afpOpenFork && fake->deny_conflicts
               && (access & AFP_OPENFORK_DENYWRITE)
               && __atomic_load_n(&fake->forks_open, __ATOMIC_RELAXED) > 0) {
        /* afpd refuses a deny-write open of a file open for writing. */
        result = kFPDenyConflict;
    } else if (payload[0] == afpCreateFile && fake->name_taken && length >= 2
               && !(payload[1] & kFPHardCreate)) {
        /* A soft create refuses a name taken; afpd's hard create empties
         * the file the name holds. */
        result = kFPObjectExists;
    } else if (counts) {
        if (fake->listing_counted == 0) {
            result = kFPObjectNotFound;
        } else {
            value = htons(kFPOffspringCountBit);
            memset(data, 0, 6);
            memcpy(data + 2, &value, sizeof(value));
            data[4] = 0x80;
            value = htons(fake->listing_counted);
            memcpy(data + 6, &value, sizeof(value));
            body_len = 8;
        }
    } else if (((payload[0] == afpGetFileDirParms && length >= 12)
                || (payload[0] == afpResolveID && length >= 10)
                || (payload[0] == afpGetForkParms && length >= 6))
               && fake->file_params) {
        /* An object the session owns, of mode 0644 or 0755 unless params_mode
         * says, with the time, a file's fork lengths and the privileges. */
        const int by_name = payload[0] == afpGetFileDirParms;
        /* FPResolveID and FPGetForkParms answer a file after one bitmap. */
        const uint32_t block_at = by_name ? 6U : 2U;
        const int is_dir = by_name
                           && (found ? found_dir
                               : fake->params_dir
                               || (fake->params_answers < 16U
                                   && (fake->params_dirs
                                       >> fake->params_answers) & 1U));
        /* A file the table found by its File ID or its own number answers
         * its folder and name. */
        const int resolved = found && (payload[0] == afpResolveID
                                       || found_by_number);
        const uint16_t named_bits = fake->params_parent || resolved
                                    ? kFPParentDirIDBit | kFPUTF8NameBit : 0;
        uint32_t name_at = 0;
        /* A table's object with no contents has empty forks. */
        const int is_empty = found ? found_data == 0
                             : fake->params_answers < 16U
                             && (fake->params_empty >> fake->params_answers)
                             & 1U;
        uint32_t mode = is_dir ? 040755 : 0100644;
        uint32_t privs[4];
        uint32_t cnid = fake->params_cnid;
        const uint32_t fork_cnid = payload[0] == afpGetForkParms
                                   && fake->forks_numbered
                                   ? numbered_fork(fake, fork_number) : 0;
        const uint16_t cnid_bit = fake->params_cnid || found || fork_cnid
                                  ? kFPNodeIDBit : 0;
        uint32_t directory = 0;
        const uint32_t data_length = is_empty ? 0 : fake->data_length;
        const uint32_t resource_length = is_empty ? 0 : fake->resource_length;
        const uint32_t data_length32 = htonl(data_length);
        const uint32_t resource_length32 = htonl(resource_length);
        const uint64_t data_length64 = hton64(fake->answered_length && !is_empty
                                              ? fake->answered_length
                                              : (uint64_t) data_length);
        const uint64_t resource_length64 = hton64((uint64_t) resource_length);

        if (fake->params_mode) {
            mode = fake->params_mode;
        }

        if (fake->echo_ids
                && (fake->set_bitmaps & (kFPUnixPrivsBit | kFPOwnerIDBit))) {
            privs[0] = htonl(fake->set_uid);
        } else {
            privs[0] = htonl(1000);
        }

        if (fake->echo_ids
                && (fake->set_bitmaps & (kFPUnixPrivsBit | kFPGroupIDBit))) {
            privs[1] = htonl(fake->set_gid);
        } else {
            privs[1] = htonl(1000);
        }

        privs[2] = htonl(mode);
        privs[3] = htonl(fake->params_access ? fake->params_access
                         : kUserIsOwner);
        fake->params_answers++;

        /* FPGetForkParms names a fork, with no directory. */
        if (payload[0] != afpGetForkParms) {
            memcpy(&directory, payload + 4, sizeof(directory));
        }

        /* The table's node ID, the name's, the File ID asked, or an open's */
        if (found) {
            cnid = found_cnid;
        } else if (by_name) {
            cnid = named_cnid(fake, payload, length);

            if (fake->params_chain && ntohl(directory) != AFP_ROOT_DID) {
                cnid = ntohl(directory) + 1U;
            }
        } else if (payload[0] == afpResolveID && fake->params_cnid) {
            cnid = ntohl(directory);
        } else if (fork_cnid) {
            cnid = fork_cnid;
        } else if (fake->opened_cnid) {
            cnid = fake->opened_cnid;
        }

        if (fake->params_answers == fake->params_moved) {
            cnid += 100U;
        }

        cnid = htonl(cnid);

        if (is_dir) {
            memcpy(&value, payload + 10, sizeof(value));
            bitmap = ntohs(value) & (kFPModDateBit | cnid_bit
                                     | kFPUnixPrivsBit | named_bits);
        } else {
            bitmap &= kFPAttributeBit | kFPModDateBit | cnid_bit
                      | kFPDataForkLenBit | kFPRsrcForkLenBit
                      | kFPExtDataForkLenBit | kFPExtRsrcForkLenBit
                      | kFPUnixPrivsBit | named_bits;
        }

        if (fake->params_answers == fake->params_no_id) {
            bitmap &= (uint16_t) ~kFPNodeIDBit;
        }

        value = htons(bitmap);
        memset(data, 0, block_at);
        memcpy(data + (is_dir ? 2 : 0), &value, sizeof(value));

        if (by_name) {
            data[4] = is_dir ? 0x80 : 0;
        }

        body_len = block_at;

        /* The table's file's attributes; any other file has none. */
        if (bitmap & kFPAttributeBit) {
            value = htons(found_attributes);
            memcpy(data + body_len, &value, sizeof(value));
            body_len += sizeof(value);
        }

        if (bitmap & kFPParentDirIDBit) {
            const uint32_t parent = htonl(resolved ? found_did
                                          : fake->params_parent);
            memcpy(data + body_len, &parent, sizeof(parent));
            body_len += sizeof(parent);
        }

        if (bitmap & kFPModDateBit) {
            uint32_t date = fake->params_date;

            if (fake->params_later
                    && fake->params_answers >= fake->params_later) {
                date = htonl(ntohl(date) + 1U);
            }

            memcpy(data + body_len, &date, sizeof(date));
            body_len += sizeof(date);
        }

        if (bitmap & kFPNodeIDBit) {
            memcpy(data + body_len, &cnid, sizeof(cnid));
            body_len += sizeof(cnid);
        }

        if (bitmap & kFPDataForkLenBit) {
            memcpy(data + body_len, &data_length32, sizeof(data_length32));
            body_len += sizeof(data_length32);
        }

        if (bitmap & kFPRsrcForkLenBit) {
            memcpy(data + body_len, &resource_length32,
                   sizeof(resource_length32));
            body_len += sizeof(resource_length32);
        }

        if (bitmap & kFPExtDataForkLenBit) {
            memcpy(data + body_len, &data_length64, sizeof(data_length64));
            body_len += sizeof(data_length64);
        }

        /* The name's offset, filled once the block's end is known, then
         * the text encoding hint. */
        if (bitmap & kFPUTF8NameBit) {
            name_at = body_len;
            memset(data + body_len, 0, 6);
            body_len += 6;
        }

        if (bitmap & kFPExtRsrcForkLenBit) {
            memcpy(data + body_len, &resource_length64,
                   sizeof(resource_length64));
            body_len += sizeof(resource_length64);
        }

        if (bitmap & kFPUnixPrivsBit) {
            memcpy(data + body_len, privs, sizeof(privs));
            body_len += sizeof(privs);
        }

        if (name_at) {
            const char *name = resolved ? found_name
                               : fake->params_name ? fake->params_name
                               : "file";
            const uint16_t len = (uint16_t) strlen(name);
            const uint16_t at = htons((uint16_t)(body_len - block_at));
            const uint32_t hint = htonl(0x08000103);
            const uint16_t len16 = htons(len);
            memcpy(data + name_at, &at, sizeof(at));
            memcpy(data + body_len, &hint, sizeof(hint));
            memcpy(data + body_len + 4, &len16, sizeof(len16));
            memcpy(data + body_len + 6, name, len);
            body_len += 6U + len;
        }
    } else if ((payload[0] == afpEnumerateExt2
                || payload[0] == afpEnumerateExt) && fake->listing_entries
               && length >= (payload[0] == afpEnumerateExt2 ? 22U : 18U)) {
        /* The files e00001 on, in replies of listing_page short names'
         * bytes; a request is placed as afpd up to 4.6.1 places it. */
        const uint32_t names = fake->listing_entries
                               + (fake->listing_unlisted != 0);
        const uint32_t budget = 6U + fake->listing_page * 30U;
        const uint32_t path = payload[0] == afpEnumerateExt2 ? 22U : 18U;
        /* An empty UTF-8 path names the directory of the request's ID. */
        const uint32_t listed = length >= path + 7U && payload[path + 5U] == 0
                                && payload[path + 6U] == 0
                                ? AFP_ROOT_DID : AFP_FAKE_SERVER_LISTED_DID;
        const uint16_t file_bitmap = kFPParentDirIDBit | kFPNodeIDBit
                                     | kFPUTF8NameBit
                                     | (fake->listing_lengths
                                        ? kFPModDateBit | kFPExtDataForkLenBit
                                        : 0);
        /* The bytes of a file's entry ahead of its name */
        const uint32_t fixed = fake->listing_lengths ? 36U : 24U;
        uint16_t reqcount;
        uint32_t start;
        uint64_t at;
        memcpy(&reqcount, payload + 12, sizeof(reqcount));
        reqcount = ntohs(reqcount);

        if (payload[0] == afpEnumerateExt2) {
            memcpy(&start, payload + 14, sizeof(start));
            start = ntohl(start);
        } else {
            uint16_t index;
            memcpy(&index, payload + 14, sizeof(index));
            start = ntohs(index);
        }

        if (start == 1 || fake->listing_next == 0) {
            fake->listing_first = 1U + (fake->listing_reads++
                                        ? fake->listing_gone : 0U);
            fake->listing_next = 1;
            fake->listing_at = fake->listing_first;
        }

        at = start < fake->listing_next
             ? (uint64_t) fake->listing_first + start - 1U
             : (uint64_t) fake->listing_at + (start - fake->listing_next);

        if (start == 0 || at > names) {
            result = kFPObjectNotFound;
            fake->listing_next = 0;
        } else {
            uint32_t used = 6;
            uint16_t n = 0;
            unsigned char *p;

            if ((listing = malloc(budget)) == NULL) {
                return -1;
            }

            p = put16(listing, file_bitmap);
            p = put16(p, file_bitmap);
            p = put16(p, 0);

            for (; n < reqcount + fake->listing_over && at <= names; at++) {
                const uint32_t file = (uint32_t) at
                                      - (fake->listing_unlisted
                                         && at > fake->listing_unlisted);
                const uint32_t named = file == fake->listing_same ? 1U : file;
                const uint16_t len = fake->listing_long
                                     && named >= fake->listing_long ? 100 : 6;
                const uint16_t size = file == fake->listing_fat
                                      ? 1200 : (uint16_t)(fixed + len);
                char name[101];

                if (at == fake->listing_unlisted) {
                    continue;
                }

                if (used + size > budget) {
                    break;
                }

                afp_fake_server_listed_name(name, named, len);
                p = put16(p, size);
                *p++ = 0;
                *p++ = 0;
                p = put32(p, listed);

                if (fake->listing_lengths) {
                    memcpy(p, &fake->params_date, 4);
                    p += 4;
                }

                p = put32(p, 1000U + (file == fake->listing_twin ? 1U : file));

                if (fake->listing_lengths) {
                    p = put32(p, 0);
                    p = put32(p, fake->data_length);
                }

                p = put16(p, (uint16_t)(fixed - 10U));
                p = put32(p, 0);
                p = put32(p, 0x08000103);
                p = put16(p, len);
                memcpy(p, name, len);
                memset(p + len, 0, size - fixed - len);
                p += size - fixed;
                used += size;
                n++;
            }

            if (n == 0) {
                result = kFPObjectNotFound;
                fake->listing_next = 0;
            } else {
                put16(listing + 4, n);
                fake->listing_next = start + n;
                fake->listing_at = (uint32_t) at;
                body = listing;
                body_len = (uint32_t)(p - listing);
            }
        }
    } else if (payload[0] == afpAddComment && length >= 15) {
        /* The comment's length and bytes follow the UTF-8 path, from an even
         * byte. */
        size_t at;
        memcpy(&value, payload + 13, sizeof(value));
        at = 15U + ntohs(value);
        at += at & 1U;

        if (at < length) {
            size_t len = payload[at];
            size_t keep = fake->whole_comment ? sizeof(fake->comment) : 199U;

            if (len > length - at - 1U) {
                len = length - at - 1U;
            }

            if (len > keep) {
                len = keep;
            }

            memcpy(fake->comment, payload + at + 1U, len);
            fake->comment_len = (uint8_t) len;
        }
    } else if (payload[0] == afpGetComment) {
        if (fake->comment_len == 0) {
            result = kFPItemNotFound;
        } else {
            data[0] = fake->whole_comment || fake->comment_len < 128
                      ? fake->comment_len : 128;
            memcpy(data + 1, fake->comment, data[0]);
            body_len = 1U + data[0];
        }
    } else if (payload[0] == afpGetExtAttr && fake->xattr_value) {
        /* No bitmap, then the value's length and the value. */
        const uint32_t vlen = (uint32_t) strlen(fake->xattr_value);
        const uint32_t wire_len = htonl(vlen);
        memset(data, 0, 2);
        memcpy(data + 2, &wire_len, sizeof(wire_len));
        memcpy(data + 6, fake->xattr_value, vlen);
        body_len = 6U + vlen;
    } else if (payload[0] == afpListExtAttrs && fake->xattr_value) {
        /* No bitmap, then the names' length and the names. */
        static const char names[] = "k";
        const uint32_t wire_len = htonl(sizeof(names));
        memset(data, 0, 2);
        memcpy(data + 2, &wire_len, sizeof(wire_len));
        memcpy(data + 6, names, sizeof(names));
        body_len = 6U + sizeof(names);
    } else if (payload[0] == afpGetVolParms && length >= 6) {
        /* The byte counts and the block size it asks, in the bits' order. */
        unsigned char *p;
        uint64_t wire;
        uint16_t asked;
        memcpy(&asked, payload + 4, sizeof(asked));
        asked = ntohs(asked) & (kFPVolExtBytesFreeBit | kFPVolExtBytesTotalBit
                                | kFPVolBlockSizeBit);
        p = put16(data, asked);

        if (asked & kFPVolExtBytesFreeBit) {
            wire = hton64(fake->volume_free);
            memcpy(p, &wire, sizeof(wire));
            p += sizeof(wire);
        }

        if (asked & kFPVolExtBytesTotalBit) {
            wire = hton64(fake->volume_total);
            memcpy(p, &wire, sizeof(wire));
            p += sizeof(wire);
        }

        if (asked & kFPVolBlockSizeBit) {
            p = put32(p, fake->volume_block ? fake->volume_block : 4096);
        }

        body_len = (uint32_t)(p - data);
    } else if (payload[0] == afpCreateDir) {
        /* The new directory's ID */
        const uint32_t did = htonl(17);
        memcpy(data, &did, sizeof(did));
        body_len = sizeof(did);
    } else if (payload[0] == afpOpenFork) {
        const uint32_t opened = (found ? found_cnid
                                 : named_cnid(fake, payload, length))
                                + (fake->open_answers + 1U
                                   == fake->open_moved ? 100U : 0U);
        uint16_t asked = 0;

        if (length >= 10) {
            memcpy(&value, payload + 8, sizeof(value));
            asked = ntohs(value) & (kFPModDateBit | kFPNodeIDBit
                                    | kFPExtDataForkLenBit);
        }

        if (fake->open_no_date) {
            asked &= (uint16_t) ~kFPModDateBit;
        }

        if (fake->open_no_length) {
            asked &= (uint16_t) ~kFPExtDataForkLenBit;
        }

        value = htons(asked);
        memcpy(data, &value, sizeof(value));
        value = htons(fake->forks_numbered ? number_fork(fake, opened)
                      : AFP_FAKE_SERVER_FORK);
        memcpy(data + 2, &value, sizeof(value));
        body_len = 4;

        if (asked & kFPModDateBit) {
            memcpy(data + body_len, &fake->params_date,
                   sizeof(fake->params_date));
            body_len += sizeof(fake->params_date);
        }

        if (asked & kFPNodeIDBit) {
            const uint32_t cnid = htonl(opened);
            memcpy(data + body_len, &cnid, sizeof(cnid));
            body_len += sizeof(cnid);
            fake->opened_cnid = opened;
        }

        fake->open_answers++;

        if (asked & kFPExtDataForkLenBit) {
            const uint64_t fork_len = hton64(found && found_data == 0 ? 0U
                                             : fake->answered_length
                                             ? fake->answered_length
                                             : (uint64_t) fake->data_length);
            memcpy(data + body_len, &fork_len, sizeof(fork_len));
            body_len += sizeof(fork_len);
        }

        __atomic_add_fetch(&fake->forks_open, 1, __ATOMIC_RELAXED);
    } else if (payload[0] == afpCloseFork) {
        __atomic_sub_fetch(&fake->forks_open, 1, __ATOMIC_RELAXED);

        if (fake->forks_numbered) {
            unnumber_fork(fake, fork_number);
        }
    } else if (payload[0] == afpSetForkParms && length >= 14
               && payload[4] == (kFPExtDataForkLenBit >> 8)
               && payload[5] == (kFPExtDataForkLenBit & 0xff)) {
        memcpy(&offset, payload + 6, sizeof(offset));
        fake->data_length = (uint32_t) ntoh64(offset);
    } else if ((payload[0] == afpReadExt || payload[0] == afpWriteExt)
               && length >= 20) {
        memcpy(&offset, payload + 4, sizeof(offset));
        memcpy(&count, payload + 12, sizeof(count));
        offset = ntoh64(offset);
        count = ntoh64(count);

        if (payload[0] == afpWriteExt) {
            /* The end of the write; an append's counts from the fork's end,
             * which a write past it moves. */
            if (payload[1] & AFP_WRITE_FROM_END) {
                offset += fake->data_length;
            }

            /* A volume that fills inside a write: afpd up to 4.6.1 answers
             * the bytes it wrote and no error. */
            count = count > fake->write_short ? count - fake->write_short : 0;

            if (offset + count > fake->data_length) {
                fake->data_length = (uint32_t)(offset + count);
            }

            if (fake->written && offset + count <= fake->written_room
                    && count <= length - 20) {
                memcpy(fake->written + offset, payload + 20, (size_t) count);
            }

            offset = hton64(offset + count);
            memcpy(data, &offset, sizeof(offset));
            body_len = 8;
        } else if (fake->read_file) {
            static const char zeros[65536];

            if (offset > fake->data_length) {
                offset = fake->data_length;
            }

            if (count > sizeof(zeros) && !fake->read_pattern) {
                count = sizeof(zeros);
            }

            if (count > fake->data_length - offset) {
                count = fake->data_length - offset;
                result = kFPEOFErr;
            }

            if (fake->read_short && nth == fake->read_short_skip
                    && result == kFPNoErr && count > fake->read_short) {
                count -= fake->read_short;
            }

            if (fake->read_empty && nth == fake->read_empty_skip
                    && result == kFPNoErr) {
                count = 0;
            }

            body = zeros;
            body_len = (uint32_t) count;

            if (fake->read_written && fake->written
                    && offset + count <= fake->written_room) {
                body = fake->written + offset;
            } else if (fake->read_pattern && count > 0) {
                if ((bytes = malloc(count)) == NULL) {
                    return -1;
                }

                for (uint64_t i = 0; i < count; i++) {
                    bytes[i] = afp_fake_server_byte(offset + i);
                }

                body = bytes;
            }
        } else {
            /* A link's target, which afpd reads whole: a read that asks
             * for some of it but less than the rest is refused, and one
             * that asks for more returns the rest with kFPEOFErr. */
            size_t size = fake->read_data ? strlen(fake->read_data) : 0;

            if (offset > size) {
                offset = size;
            }

            if (count != 0 && count < size - offset) {
                count = 0;
                result = kFPParamErr;
            } else if (count > size - offset) {
                count = size - offset;
                result = kFPEOFErr;
            }

            if (fake->read_data) {
                body = fake->read_data + offset;
            }

            body_len = (uint32_t) count;
        }
    } else if (payload[0] == afpGetSrvrParms) {
        /* The server's time and its volumes, each its flags and its name. */
        unsigned char *p = data + sizeof(fake->server_time);
        memcpy(data, &fake->server_time, sizeof(fake->server_time));
        *p++ = fake->second_volume ? 2 : 1;
        *p++ = 0;
        p = put_pascal(p, "vol");

        if (fake->second_volume) {
            *p++ = 0;
            p = put_pascal(p, "vol2");
        }

        body_len = (uint32_t)(p - data);
    } else if (payload[0] == afpGetSrvrMsg) {
        /* The message's type and bitmap, then an empty message. */
        unsigned char *p = put16(put16(data, 0), 0);
        *p++ = 0;
        body_len = (uint32_t)(p - data);
    } else if (payload[0] == afpOpenVol && length >= 4) {
        unsigned char *p;
        uint16_t asked;
        memcpy(&asked, payload + 2, sizeof(asked));
        asked = ntohs(asked);
        p = put16(data, asked);

        if (asked & kFPVolAttributeBit) {
            p = put16(p, kSupportsUTF8Names);
        }

        if (asked & kFPVolSignatureBit) {
            p = put16(p, fake->volume_variable ? AFP_VOL_VARIABLE
                      : AFP_VOL_FIXED);
        }

        if (asked & kFPVolCreateDateBit) {
            p = put32(p, 0);
        }

        if (asked & kFPVolIDBit) {
            const uint16_t vid = fake->volume_ids_by_session
                                 ? __atomic_add_fetch(&fake->volume_id, 1,
                                                      __ATOMIC_ACQ_REL)
                                 : fake->volume_id;
            p = put16(p, vid ? vid : 1);
        }

        if (asked & kFPVolNameBit) {
            p = put16(p, 0);
        }

        if (asked & kFPVolBlockSizeBit) {
            p = put32(p, 4096);
        }

        body_len = (uint32_t)(p - data);
    } else if (payload[0] == afpGetSessionToken) {
        unsigned char *p = put32(data, sizeof(AFP_FAKE_SERVER_TOKEN) - 1);
        memcpy(p, AFP_FAKE_SERVER_TOKEN, sizeof(AFP_FAKE_SERVER_TOKEN) - 1);
        body_len = 4 + sizeof(AFP_FAKE_SERVER_TOKEN) - 1;
    } else if (payload[0] == afpDisconnectOldSession) {
        /* The request holds the command, a pad byte, the type, the token's
         * length and the token. */
        uint32_t token_len = 0;

        if (length >= 8) {
            memcpy(&token_len, payload + 4, sizeof(token_len));
            token_len = ntohl(token_len);
        }

        if (token_len != sizeof(AFP_FAKE_SERVER_TOKEN) - 1
                || length < 8 + token_len
                || memcmp(payload + 8, AFP_FAKE_SERVER_TOKEN,
                          token_len) != 0) {
            result = kFPMiscErr;
        }
    }

    memset(&header, 0, sizeof(header));
    header.flags = DSI_REPLY;
    header.command = request->command;
    header.requestid = request->requestid;
    header.return_code.error_code = (int) htonl((uint32_t) result);
    header.length = htonl(body_len);

    /* Carried out, and its connection ends before the answer. */
    if (dropped) {
        free(listing);
        free(bytes);
        return -1;
    }

    /* The reply ends inside its payload, its connection with it. */
    if (fake->read_cut && payload[0] == afpReadExt && body_len > fake->read_cut
            && nth == fake->read_cut_skip) {
        body_len = fake->read_cut;
        cut = 1;
    }

    if (send_reply(fake, fd, &header, sizeof(header)) < 0) {
        ret = -1;
    } else {
        ret = body_len ? send_reply(fake, fd, body, body_len) : 0;
    }

    free(listing);
    free(bytes);
    return cut ? -1 : ret;
}

/*!
 * @brief The byte read_pattern's file holds at an offset
 *
 * @param[in] offset  the offset
 * @returns the byte
 */
unsigned char afp_fake_server_byte(uint64_t offset)
{
    return (unsigned char)(offset ^ (offset >> 8) ^ (offset >> 16));
}

/*!
 * @brief Refuse a session as afpd at its connection cap refuses it
 *
 * afpd sends DSIERR_SERVBUSY zero-extended, 0x0000fbd1, not as -1071.
 *
 * @param[in] fake       the fake server
 * @param[in] fd         the connection
 * @param[in] requestid  the request's ID as it came, or 0 for none
 */
static void send_busy(const struct afp_fake_server *fake, int fd,
                      uint16_t requestid)
{
    struct dsi_header header;
    uint32_t code = htonl(0xfbd1U);
    memset(&header, 0, sizeof(header));
    header.flags = DSI_REPLY;
    header.command = DSI_DSIOpenSession;
    header.requestid = requestid;
    memcpy(&header.return_code, &code, sizeof(code));
    send_reply(fake, fd, &header, sizeof(header));
}

/*!
 * @brief Refuse unasked the connection beside a status's, as afpd at its cap
 *
 * The connection that asked for no status is the session's, whichever was
 * accepted first.
 *
 * @param[in,out] fake  the fake server
 * @param[in]     fd    the status's connection
 */
static void refuse_beside_status(struct afp_fake_server *fake, int fd)
{
    int session = -1;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->accepted && fake->refused == 0; i++) {
        if (fake->connections[i] != fd && !fake->status_only[i]) {
            session = fake->connections[i];
            fake->refused = 1;
        }
    }

    pthread_mutex_unlock(&fake->lock);

    if (session >= 0) {
        send_busy(fake, session, 0);
        shutdown(session, SHUT_RDWR);
    }
}

/*!
 * @brief Answer DSIGetStatus and DSIOpenSession; count the unanswered tickles
 *
 * @param[in,out] fake     the fake server
 * @param[in]     fd       the connection to answer on
 * @param[in]     request  the request's DSI header
 * @returns 0, or -1 when the reply cannot be sent or the session is
 *          refused
 */
static int answer_dsi(struct afp_fake_server *fake, int fd,
                      const struct dsi_header *request)
{
    struct dsi_header header;
    unsigned char body[512];
    size_t body_len = 0;

    /* afpd over its cap answers busy a connection's first request, a
     * status's too, when it arrives before the refusal. */
    if (__atomic_load_n(&fake->busy, __ATOMIC_RELAXED)
            == AFP_FAKE_SERVER_BUSY_ALWAYS) {
        pthread_mutex_lock(&fake->lock);
        fake->refused++;
        pthread_mutex_unlock(&fake->lock);
        send_busy(fake, fd, request->requestid);
        return -1;
    }

    if (request->command == DSI_DSIGetStatus) {
        struct timespec millisecond = { 0, 1000000 };
        unsigned int accepted = 0;

        for (int waited = 0; waited <= fake->hold_status_ms; waited++) {
            pthread_mutex_lock(&fake->lock);
            accepted = fake->accepted;
            pthread_mutex_unlock(&fake->lock);

            if (accepted >= 2 || waited == fake->hold_status_ms) {
                break;
            }

            nanosleep(&millisecond, NULL);
        }

        pthread_mutex_lock(&fake->lock);
        fake->status_sent_after = accepted;
        pthread_mutex_unlock(&fake->lock);

        if (fake->busy == AFP_FAKE_SERVER_BUSY_AT_ACCEPT) {
            refuse_beside_status(fake, fd);
        }

        body_len = status_block(fake, body);
    } else if (request->command == DSI_DSIOpenSession) {
        int refuse = 0;
        pthread_mutex_lock(&fake->lock);

        if (fake->busy == AFP_FAKE_SERVER_BUSY_AT_OPEN && fake->refused == 0) {
            fake->refused = 1;
            refuse = 1;
        }

        pthread_mutex_unlock(&fake->lock);

        if (refuse) {
            send_busy(fake, fd, request->requestid);
            return -1;
        }

        body[0] = 0;
        body[1] = 4;
        put32(body + 2, fake->session_quantum ? fake->session_quantum
              : AFP_FAKE_SERVER_QUANTUM);
        body_len = 6;

        /* afpd announces its replay cache, of 128 requests. */
        if (fake->replay_cache) {
            body[6] = kServerReplayCacheSize;
            body[7] = 4;
            put32(body + 8, fake->replay_cache_size
                  ? fake->replay_cache_size : 128U);
            body_len = 12;
        }
    } else if (request->command == DSI_DSITickle) {
        pthread_mutex_lock(&fake->lock);
        fake->tickles++;
        pthread_mutex_unlock(&fake->lock);
        return 0;
    } else {
        return 0;
    }

    memset(&header, 0, sizeof(header));
    header.flags = DSI_REPLY;
    header.command = request->command;
    header.requestid = request->requestid;
    header.length = htonl((uint32_t) body_len);

    if (send_reply(fake, fd, &header, sizeof(header)) < 0) {
        return -1;
    }

    return send_reply(fake, fd, body, body_len);
}

/*!
 * @brief Send a case's attention ahead of its command's next answer
 *
 * @param[in,out] fake     the fake server
 * @param[in]     fd       the connection
 * @param[in]     command  the command about to be answered
 */
static void send_notice(struct afp_fake_server *fake, int fd, uint8_t command)
{
    struct dsi_header header;
    uint16_t flags = 0;
    int sends;
    pthread_mutex_lock(&fake->lock);
    sends = fake->notice_on != 0 && fake->notice_on == command;

    if (sends) {
        fake->notice_on = 0;
        flags = htons(fake->notice_flags ? fake->notice_flags
                      : AFPATTN_SHUTDOWN);
    }

    pthread_mutex_unlock(&fake->lock);

    if (!sends) {
        return;
    }

    memset(&header, 0, sizeof(header));
    header.flags = DSI_REQUEST;
    header.command = DSI_DSIAttention;
    header.length = htonl(sizeof(flags));

    if (send_reply(fake, fd, &header, sizeof(header)) == 0) {
        (void) send_reply(fake, fd, &flags, sizeof(flags));
    }
}

/*!
 * @brief Hold a request's answer or a connection's end until the release
 *
 * @param[in,out] fake  the fake server
 */
static void hold_until_released(struct afp_fake_server *fake)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->held = 1;
    pthread_cond_broadcast(&fake->hold_cond);

    while (!fake->released) {
        pthread_cond_wait(&fake->hold_cond, &fake->hold_mutex);
    }

    pthread_mutex_unlock(&fake->hold_mutex);
}

/* A request set aside, whose answer waits for the test's release */
struct aside {
    struct dsi_header header;
    unsigned char *payload; /*!< its AFP bytes, or NULL while none is aside */
    uint32_t length;
};

/*!
 * @brief Set the held request aside, unless released or another is aside
 *
 * @param[in,out] fake     the fake server
 * @param[in,out] aside    receives the request
 * @param[in]     header   its DSI header
 * @param[in]     payload  its AFP bytes, which aside keeps
 * @param[in]     length   their length
 * @returns 1 when the request is aside, 0 when it is to be answered now
 */
static int set_aside(struct afp_fake_server *fake, struct aside *aside,
                     const struct dsi_header *header, unsigned char *payload,
                     uint32_t length)
{
    int kept;
    pthread_mutex_lock(&fake->hold_mutex);
    fake->held = 1;
    pthread_cond_broadcast(&fake->hold_cond);
    kept = !fake->released && !aside->payload;
    pthread_mutex_unlock(&fake->hold_mutex);

    if (kept) {
        aside->header = *header;
        aside->payload = payload;
        aside->length = length;
    }

    return kept;
}

/*!
 * @brief Answer the request aside once released, or return at the next request
 *
 * @param[in,out] fake   the fake server
 * @param[in]     fd     the connection
 * @param[in,out] aside  the request aside, if any
 * @returns 0, or -1 to end the connection
 */
static int answer_aside(struct afp_fake_server *fake, int fd,
                        struct aside *aside)
{
    while (aside->payload) {
        struct pollfd pfd[2] = {
            { fd, POLLIN, 0 },
            { fake->aside_pipe[0], POLLIN, 0 },
        };
        char byte;
        int rc;

        if (poll(pfd, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (pfd[1].revents & POLLIN) {
            if (read(fake->aside_pipe[0], &byte, 1) != 1) {
                return -1;
            }

            rc = answer(fake, fd, &aside->header, aside->payload,
                        aside->length);
            free(aside->payload);
            aside->payload = NULL;
            return rc;
        }

        if (pfd[0].revents) {
            break;
        }
    }

    return 0;
}

/*!
 * @brief Wait until the held request or end has arrived, or the dead wait
 *
 * @param[in,out] fake  the fake server
 * @returns 0 once it has, -1 when it did not arrive
 */
int afp_fake_server_wait_held(struct afp_fake_server *fake)
{
    struct timespec deadline;
    int waited = 0;
    int held;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&fake->hold_mutex);

    while (!fake->held && waited == 0) {
        waited = pthread_cond_timedwait(&fake->hold_cond, &fake->hold_mutex,
                                        &deadline);
    }

    held = fake->held;
    pthread_mutex_unlock(&fake->hold_mutex);
    return held ? 0 : -1;
}

/*!
 * @brief Let the held answer or end go
 *
 * @param[in,out] fake  the fake server
 */
void afp_fake_server_release(struct afp_fake_server *fake)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->released = 1;
    pthread_cond_broadcast(&fake->hold_cond);
    pthread_mutex_unlock(&fake->hold_mutex);

    /* A request aside waits on the pipe, beside its connection. */
    if (write(fake->aside_pipe[1], "", 1) != 1) {
        return;
    }
}

/*!
 * @brief Let the request aside go, the next held request set aside again
 *
 * The hold is rearmed first: no request the answer lets out can pass it.
 *
 * @param[in,out] fake  the fake server, its hold aside
 */
void afp_fake_server_release_aside(struct afp_fake_server *fake)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->held = 0;
    fake->released = 0;
    pthread_mutex_unlock(&fake->hold_mutex);

    if (write(fake->aside_pipe[1], "", 1) != 1) {
        return;
    }
}

/*!
 * @brief Give a 16-bit field of the last open the fake server received
 *
 * @param[in] fake    the fake server, stopped
 * @param[in] offset  the field's offset in the request
 * @returns the field, or 0 when it received no open
 */
static unsigned int open_field(const struct afp_fake_server *fake,
                               unsigned int offset)
{
    unsigned int i = fake->ncommands;

    while (i > 0) {
        i--;

        if (fake->commands[i] == afpOpenFork && fake->lengths[i] >= 12) {
            return (unsigned int) fake->requests[i][offset] << 8
                   | fake->requests[i][offset + 1U];
        }
    }

    return 0;
}

/*!
 * @brief Give the access mode of the last open the fake server received
 *
 * @param[in] fake  the fake server, stopped
 * @returns the access mode, or 0 when it received no open
 */
unsigned int afp_fake_server_open_access(const struct afp_fake_server *fake)
{
    return open_field(fake, 10);
}

/*!
 * @brief Give the file bitmap of the last open the fake server received
 *
 * @param[in] fake  the fake server, stopped
 * @returns the bitmap, or 0 when it received no open
 */
unsigned int afp_fake_server_open_bitmap(const struct afp_fake_server *fake)
{
    return open_field(fake, 8);
}

/*!
 * @brief Note whether an accepted connection is a status's, with no session
 *
 * @param[in,out] fake    the fake server
 * @param[in]     fd      the connection
 * @param[in]     status  1 for a status's connection, 0 for a session's
 */
static void note_status(struct afp_fake_server *fake, int fd, int status)
{
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; i < fake->accepted; i++) {
        if (fake->connections[i] == fd) {
            fake->status_only[i] = (uint8_t) status;
        }
    }

    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Answer the requests of one connection until it ends
 *
 * Each AFP request gets the answer fake's fields ask for, or kFPNoErr alone;
 * on a socketpair the receiver runs on each reply, as the loop would. As
 * afpd does, the connection ends at an AFP request before DSIOpenSession.
 *
 * @param[in,out] fake    the fake server
 * @param[in]     fd      the connection
 * @param[in]     opened  whether its session is open from the start
 */
static void serve_connection(struct afp_fake_server *fake, int fd, int opened)
{
    struct dsi_header header;
    /* A bit for each request ID the connection has carried; afpd's replay
     * cache spans the session's connections, and holds AFP requests alone. */
    unsigned char *own = fake->replay_cache ? NULL : calloc(65536 / 8, 1);
    unsigned char *seen = fake->replay_cache ? fake->session_ids : own;
    struct aside aside = { .payload = NULL };

    while (answer_aside(fake, fd, &aside) == 0
            && read_full(fd, &header, sizeof(header)) == 0) {
        uint32_t length = ntohl(header.length);
        uint16_t id = ntohs(header.requestid);
        unsigned char *payload;
        int rc;

        if (header.flags == DSI_REQUEST && seen
                && (own || header.command == DSI_DSICommand
                    || header.command == DSI_DSIWrite)) {
            pthread_mutex_lock(&fake->lock);

            if (seen[id / 8] & (1U << (id % 8))) {
                fake->repeated_ids++;
            }

            seen[id / 8] |= (unsigned char)(1U << (id % 8));
            pthread_mutex_unlock(&fake->lock);
        }

        if (length > (fake->max_request ? fake->max_request
                      : AFP_FAKE_SERVER_MAX_REQUEST)) {
            break;
        }

        /* Its sender's frame stays part written until the release. */
        if (fake->hold_unread && length > fake->hold_unread) {
            fake->hold_unread = 0;
            hold_until_released(fake);
        }

        payload = malloc(length ? length : 1);

        if (!payload || (length && read_full(fd, payload, length) < 0)) {
            free(payload);
            break;
        }

        if (header.command != DSI_DSICommand
                && header.command != DSI_DSIWrite) {
            free(payload);
            opened |= header.command == DSI_DSIOpenSession;

            if (header.command == DSI_DSIGetStatus
                    || header.command == DSI_DSIOpenSession) {
                note_status(fake, fd, header.command == DSI_DSIGetStatus);
            }

            if (header.flags == DSI_REQUEST
                    && answer_dsi(fake, fd, &header) < 0) {
                break;
            }

            continue;
        }

        if (length == 0 || !opened) {
            free(payload);
            break;
        }

        record(fake, payload, length);

        if (payload[0] == fake->inspect) {
            pthread_mutex_lock(&fake->volume.open_forks_mutex);

            if (fake->volume.open_forks) {
                memcpy(&fake->listed, fake->volume.open_forks,
                       sizeof(fake->listed));
                fake->inspected = 1;
            }

            pthread_mutex_unlock(&fake->volume.open_forks_mutex);
        }

        if (fake->hold && payload[0] == fake->hold) {
            if (fake->hold_skip) {
                fake->hold_skip--;
            } else if (!fake->hold_aside) {
                hold_until_released(fake);
            } else if (set_aside(fake, &aside, &header, payload, length)) {
                continue;
            }
        }

        send_notice(fake, fd, payload[0]);
        rc = answer(fake, fd, &header, payload, length);
        free(payload);

        if (rc < 0) {
            break;
        }
    }

    free(aside.payload);
    free(own);

    if (fake->hold_close && opened) {
        hold_until_released(fake);
    }
}

/*!
 * @brief Serve the socketpair's one connection, then close the server's end
 *
 * The close fails a later request at once, where it would wait unread.
 *
 * @param[in,out] arg  the fake server
 * @returns NULL
 */
static void *serve(void *arg)
{
    struct afp_fake_server *fake = arg;
    serve_connection(fake, fake->peer, 1);
    close(fake->peer);
    fake->peer = -1;
    return NULL;
}

/*!
 * @brief A connection the listener accepted, for its thread
 */
struct accepted_connection {
    struct afp_fake_server *fake;  /*!< the fake server */
    int fd;                        /*!< the connection */
};

/*!
 * @brief Serve one accepted connection, then end it and free its record
 *
 * Shut, not closed, so its number is not reused while listed; one direction
 * per call: macOS refuses SHUT_RDWR once the client's half-close has arrived.
 *
 * @param[in] arg  the connection's record
 * @returns NULL
 */
static void *serve_accepted(void *arg)
{
    struct accepted_connection *connection = arg;
    serve_connection(connection->fake, connection->fd, 0);
    shutdown(connection->fd, SHUT_WR);
    shutdown(connection->fd, SHUT_RD);
    free(connection);
    return NULL;
}

/*!
 * @brief Give each accepted connection a thread until told to stop
 *
 * The listener does not block, and the stop ends the thread within a slice.
 *
 * @param[in,out] arg  the fake server
 * @returns NULL
 */
static void *accept_connections(void *arg)
{
    struct afp_fake_server *fake = arg;
    int reported = 0;

    for (;;) {
        struct accepted_connection *connection;
        struct pollfd pfd = { fake->listener, POLLIN, 0 };
        const int nodelay = 1;
        int stopping;
        int error;
        int fd;
        pthread_mutex_lock(&fake->lock);
        stopping = fake->stopping;
        pthread_mutex_unlock(&fake->lock);

        if (stopping) {
            return NULL;
        }

        fd = accept(fake->listener, NULL, NULL);

        if (fd < 0) {
            /* A connection its client ended before the accept is gone. */
            if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED
                    && errno != EPROTO && errno != reported) {
                reported = errno;
                fprintf(stderr, "fake server: accept() failed: %s\n",
                        strerror(errno));
            }

            poll(&pfd, 1, AFP_FAKE_SERVER_SLICE_MS);
            continue;
        }

        /* The BSDs give the connection the listener's O_NONBLOCK. */
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
        /* As on afpd's sockets: a reply's body, written after its header,
         * would else wait for the client's delayed ACK, 200 ms on NetBSD. */
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        pthread_mutex_lock(&fake->lock);

        if (fake->stopping) {
            pthread_mutex_unlock(&fake->lock);
            close(fd);
            return NULL;
        }

        if (fake->accepted == AFP_FAKE_SERVER_MAX_CONNECTIONS) {
            pthread_mutex_unlock(&fake->lock);
            fprintf(stderr, "fake server: connection dropped: all %d places "
                            "taken\n", AFP_FAKE_SERVER_MAX_CONNECTIONS);
            close(fd);
            continue;
        }

        if ((connection = malloc(sizeof(*connection))) == NULL) {
            pthread_mutex_unlock(&fake->lock);
            fprintf(stderr, "fake server: connection dropped: no memory for "
                            "its record\n");
            close(fd);
            continue;
        }

        connection->fake = fake;
        connection->fd = fd;
        fake->connections[fake->accepted] = fd;
        error = pthread_create(&fake->connection_threads[fake->accepted],
                               NULL, serve_accepted, connection);

        if (error == 0) {
            fake->accepted++;
        }

        pthread_mutex_unlock(&fake->lock);

        if (error != 0) {
            fprintf(stderr, "fake server: connection dropped: no thread: %s\n",
                    strerror(error));
            free(connection);
            close(fd);
        }
    }
}

/*!
 * @brief Close the session's ends and release its server and the volume's
 *        locks
 *
 * @param[in,out] fake  the fake server
 */
static void release(struct afp_fake_server *fake)
{
    if (fake->peer >= 0) {
        close(fake->peer);
    }

    close(fake->server->fd);
    fake->server->fd = -1;
    afp_server_release(fake->server);
    fake->server = NULL;
    fake->volume.server = NULL;
    pthread_rwlock_destroy(&fake->volume.open_lock);
    pthread_mutex_destroy(&fake->volume.open_forks_mutex);
    pthread_mutex_destroy(&fake->volume.startup_mutex);
    pthread_cond_destroy(&fake->volume.startup_condition_cond);
    pthread_mutex_destroy(&fake->hold_mutex);
    pthread_cond_destroy(&fake->hold_cond);
    close(fake->aside_pipe[0]);
    close(fake->aside_pipe[1]);
    dir_cache_destroy(&fake->volume);
}

/*!
 * @brief Open a session on the fake server and start the server's thread
 *
 * The server gets AFP 3.4 and the volume its server, locks, UTF-8 names and a
 * fixed signature; the caller zeroes the fake first and sets its other fields.
 *
 * @param[in,out] fake  the fake server
 * @returns 0, or -1 when the session cannot be made
 */
int afp_fake_server_start(struct afp_fake_server *fake)
{
    static struct afp_versions afp34 = { "AFP3.4", 34 };
    int fds[2];
    fake->listener = -1;
    pthread_mutex_init(&fake->lock, NULL);

    if (pipe(fake->aside_pipe) != 0) {
        return -1;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        close(fake->aside_pipe[0]);
        close(fake->aside_pipe[1]);
        return -1;
    }

    fake->server = afp_server_init(NULL);

    if (!fake->server) {
        close(fds[0]);
        close(fds[1]);
        close(fake->aside_pipe[0]);
        close(fake->aside_pipe[1]);
        return -1;
    }

    /* Generation 0 is the ring's ended one, which takes no request. */
    afpc_dsi_next_generation(fake->server);
    fake->server->using_version = &afp34;
    fake->server->fd = fds[0];
    fake->server->connect_state = SERVER_STATE_CONNECTED;
    fake->peer = fds[1];
    dir_cache_init(&fake->volume);
    pthread_mutex_init(&fake->volume.open_forks_mutex, NULL);
    pthread_mutex_init(&fake->volume.startup_mutex, NULL);
    pthread_cond_init(&fake->volume.startup_condition_cond, NULL);
    pthread_mutex_init(&fake->hold_mutex, NULL);
    pthread_cond_init(&fake->hold_cond, NULL);
    afp_open_lock_init(&fake->volume.open_lock);
    fake->volume.server = fake->server;
    fake->volume.path_encoding = kFPUTF8Name;
    fake->volume.signature = AFP_VOL_FIXED;

    if (pthread_create(&fake->thread, NULL, serve, fake) != 0) {
        release(fake);
        return -1;
    }

    return 0;
}

/*!
 * @brief End the client's requests, wait for the server's thread, and release
 *        the session
 *
 * The server's thread reads the requests' end and returns; the volume's
 * open-fork list stays as the client left it.
 *
 * @param[in,out] fake  the fake server
 */
void afp_fake_server_stop(struct afp_fake_server *fake)
{
    afp_server_run_stop_hook(fake->server);
    shutdown(fake->server->fd, SHUT_WR);
    pthread_join(fake->thread, NULL);
    release(fake);
    pthread_mutex_destroy(&fake->lock);
}

/*!
 * @brief Connect a socket to a listener's address, within 5 s
 *
 * @param[in] fd    the socket, its flags as they were on return
 * @param[in] addr  the address
 * @returns 0, or -1
 */
int afp_fake_server_connect_within(int fd, const struct sockaddr_in *addr)
{
    int flags = fcntl(fd, F_GETFL, 0);
    int error = 0;
    socklen_t len = sizeof(error);
    int ret = -1;

    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return -1;
    }

    if (connect(fd, (const struct sockaddr *) addr, sizeof(*addr)) == 0) {
        ret = 0;
    } else if (errno == EINPROGRESS) {
        for (int waited = 0; waited < AFP_FAKE_SERVER_CONNECT_WAIT_MS;
                waited += AFP_FAKE_SERVER_SLICE_MS) {
            struct pollfd pfd = { fd, POLLOUT, 0 };

            if (poll(&pfd, 1, AFP_FAKE_SERVER_SLICE_MS) == 1) {
                ret = getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0
                      && error == 0 ? 0 : -1;
                break;
            }
        }
    }

    fcntl(fd, F_SETFL, flags);
    return ret;
}

/*!
 * @brief Listen on the loopback address and serve every connection to it
 *
 * The caller zeroes the fake, then sets the fields that shape its answers.
 *
 * @param[in,out] fake  the fake server, whose listen_addr receives the port
 * @returns 0, or -1 when the listener cannot be made
 */
int afp_fake_server_listen(struct afp_fake_server *fake)
{
    socklen_t len = sizeof(fake->listen_addr);
    fake->peer = -1;
    pthread_mutex_init(&fake->lock, NULL);
    pthread_mutex_init(&fake->hold_mutex, NULL);
    pthread_cond_init(&fake->hold_cond, NULL);
    memset(&fake->listen_addr, 0, sizeof(fake->listen_addr));
    fake->listen_addr.sin_family = AF_INET;
    fake->listen_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (pipe(fake->aside_pipe) != 0) {
        fake->listener = -1;
        return -1;
    }

    fake->listener = socket(AF_INET, SOCK_STREAM, 0);

    if (fake->listener < 0
            || fcntl(fake->listener, F_SETFL, O_NONBLOCK) != 0
            || bind(fake->listener, (struct sockaddr *) &fake->listen_addr,
                    sizeof(fake->listen_addr)) != 0
            || getsockname(fake->listener,
                           (struct sockaddr *) &fake->listen_addr, &len) != 0
            || listen(fake->listener, AFP_FAKE_SERVER_MAX_CONNECTIONS) != 0
            || pthread_create(&fake->accept_thread, NULL, accept_connections,
                              fake) != 0) {
        if (fake->listener >= 0) {
            close(fake->listener);
        }

        close(fake->aside_pipe[0]);
        close(fake->aside_pipe[1]);
        fake->listener = -1;
        return -1;
    }

    return 0;
}

/*!
 * @brief Connect to the fake server as a guest, as a mount does
 *
 * @param[in] fake  a listening fake server
 * @returns the connected server, or NULL with errno set
 */
struct afp_server *afp_fake_server_connect(const struct afp_fake_server *fake)
{
    struct afp_connection_request request;
    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake->listen_addr.sin_port);
    request.uam_mask = UAM_NOUSERAUTHENT;
    return afp_server_full_connect(NULL, &request);
}

/*!
 * @brief Connect, attach the volume as a mount does and open a file there
 *
 * @param[in,out] fake         a listening fake server
 * @param[in]     readahead    the mount's readahead
 * @param[in]     writebehind  the mount's writebehind
 * @param[in]     prefetch     the mount's prefetch
 * @param[in]     path         the file's path
 * @param[out]    volume       receives the attached volume
 * @param[out]    fp           receives the file, open for reading and writing
 * @returns the connected server, or NULL where a step fails
 */
struct afp_server *afp_fake_server_mount(struct afp_fake_server *fake,
                                         unsigned int readahead,
                                         unsigned int writebehind,
                                         unsigned int prefetch,
                                         const char *path,
                                         struct afp_volume **volume,
                                         struct afp_file_info **fp)
{
    struct afp_server *server = afp_fake_server_connect(fake);
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;

    if (!server) {
        return NULL;
    }

    *volume = find_volume_by_name(server, "vol");

    if (!*volume
            || afp_connect_volume(*volume, server, mesg, &len, sizeof(mesg))
            != 0) {
        afp_server_remove(server);
        return NULL;
    }

    ml_start_deferred_sender(*volume, readahead, writebehind, prefetch);

    if (ml_open(*volume, path, O_RDWR, fp) != 0) {
        afp_server_logout(server);
        return NULL;
    }

    return server;
}

/*!
 * @brief End the session's connection from the server's side
 *
 * OpenBSD 8.0 may accept a connect's status connection after its session's.
 *
 * @param[in,out] fake  the fake server
 */
void afp_fake_server_drop(struct afp_fake_server *fake)
{
    unsigned int i;
    pthread_mutex_lock(&fake->lock);
    i = fake->accepted;

    while (i > 0 && fake->status_only[i - 1]) {
        i--;
    }

    if (i > 0) {
        shutdown(fake->connections[i - 1], SHUT_RDWR);
    }

    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Refuse a command, or none, while the server's connections run
 *
 * A request already on its way may be answered either way.
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the command refused, or 0
 */
void afp_fake_server_refuse(struct afp_fake_server *fake, uint8_t command)
{
    pthread_mutex_lock(&fake->lock);
    fake->refuse = command;
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Answer sessions busy, or not, while the server's connections run
 *
 * @param[in,out] fake  the fake server
 * @param[in]     busy  an AFP_FAKE_SERVER_BUSY_* way, or 0
 */
void afp_fake_server_busy(struct afp_fake_server *fake, uint8_t busy)
{
    pthread_mutex_lock(&fake->lock);
    __atomic_store_n(&fake->busy, busy, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Send an attention ahead of a command's next answer, or none
 *
 * @param[in,out] fake     the fake server
 * @param[in]     command  the command, or 0
 * @param[in]     flags    the attention's flags, AFPATTN_SHUTDOWN where 0
 */
void afp_fake_server_notice(struct afp_fake_server *fake, uint8_t command,
                            uint16_t flags)
{
    pthread_mutex_lock(&fake->lock);
    fake->notice_on = command;
    fake->notice_flags = flags;
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Stop accepting, end every accepted connection and join the threads
 *
 * @param[in,out] fake  the fake server
 */
void afp_fake_server_stop_listening(struct afp_fake_server *fake)
{
    pthread_mutex_lock(&fake->lock);
    fake->stopping = 1;
    pthread_mutex_unlock(&fake->lock);
    pthread_join(fake->accept_thread, NULL);
    close(fake->listener);

    /* send_reply() reads listener, so it stays set until the threads end. */
    for (unsigned int i = 0; i < fake->accepted; i++) {
        shutdown(fake->connections[i], SHUT_RDWR);
        pthread_join(fake->connection_threads[i], NULL);
        close(fake->connections[i]);
    }

    fake->listener = -1;
    close(fake->aside_pipe[0]);
    close(fake->aside_pipe[1]);
    pthread_mutex_destroy(&fake->lock);
    pthread_mutex_destroy(&fake->hold_mutex);
    pthread_cond_destroy(&fake->hold_cond);
}

/*!
 * @brief Count the requests of one command, of the first 64 received
 *
 * @param[in] fake     the fake server
 * @param[in] command  the AFP command
 * @returns the count
 */
unsigned int afp_fake_server_count(struct afp_fake_server *fake,
                                   uint8_t command)
{
    unsigned int count;
    pthread_mutex_lock(&fake->lock);
    count = afp_fake_server_received(fake, command);
    pthread_mutex_unlock(&fake->lock);
    return count;
}

/*!
 * @brief Count the requests of a command a stopped server received
 *
 * A stopped server has read all its client wrote, and its lock is gone.
 *
 * @param[in] fake     the fake server, after afp_fake_server_stop()
 * @param[in] command  the AFP command
 * @returns how many of the first 64 requests carried the command
 */
unsigned int afp_fake_server_received(const struct afp_fake_server *fake,
                                      uint8_t command)
{
    unsigned int count = 0;

    for (unsigned int i = 0; i < fake->ncommands; i++) {
        if (fake->commands[i] == command) {
            count++;
        }
    }

    return count;
}

/*!
 * @brief Fill the stack below the caller's frame with a pattern
 *
 * A record the function the caller calls next declares and leaves
 * uninitialized then holds the pattern, not zeroes. It lives outside the
 * caller's file, so no build without link-time optimization inlines it into
 * the caller's frame.
 */
void afp_fake_server_dirty_stack(void)
{
    unsigned char area[65536];
    volatile unsigned char *p = area;

    for (size_t i = 0; i < sizeof(area); i++) {
        p[i] = 0xa5;
    }
}
