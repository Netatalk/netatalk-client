/*
 *  afp.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2007 Derrik Pates <dpates@dsdk12.net>
 *  Copyright (C) 2024-2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Servers and volumes: connecting, attaching, detaching, server list
 *
 * The main file of the session layer, libafpclient's control side.
 * Lane: session.
 * Northbound: the front ends and the mid and low levels.
 * Southbound: the protocol layer, the DSI layer and the rings.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "client.h"
#include "codepage.h"
#include "compat.h"
#include "did.h"
#include "dsi.h"
#include "forklist.h"
#include "rings.h"
#include "uam_registry.h"
#include "utils.h"

struct afp_versions      afp_versions[] = {
    { "AFPVersion 1.1", 11 },
    { "AFPVersion 2.0", 20 },
    { "AFPVersion 2.1", 21 },
    { "AFP2.2", 22 },
    { "AFPX03", 30 },
    { "AFP3.1", 31 },
    { "AFP3.2", 32 },
    { "AFP3.3", 33 },
    { "AFP3.4", 34 },
    { NULL, 0 }
};

/*!
 * @brief Write a server signature as hexadecimal text
 *
 * @param[in]  signature  the signature
 * @param[out] text       receives two digits a byte and a NUL
 */
static void format_server_signature(const char signature[AFP_SIGNATURE_LEN],
                                    char text[AFP_SIGNATURE_LEN * 2 + 1])
{
    for (size_t i = 0; i < AFP_SIGNATURE_LEN; i++) {
        snprintf(text + (i * 2), 3, "%02x", (unsigned char)signature[i]);
    }
}

/* The seconds a TCP connect may take */
#define AFP_CONNECT_WAIT 5

/*!
 * @brief Start a TCP connection to an address
 *
 * The connect goes on in the background; await_connection() waits for it.
 *
 * @param[in] address  the address
 * @returns the socket, or -1 with errno set
 */
static int open_connection(const struct addrinfo *address)
{
    int fd = socket(address->ai_family, address->ai_socktype,
                    address->ai_protocol);
    int flags;
    int error;

    if (fd < 0) {
        return -1;
    }

    flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0
            || (connect(fd, address->ai_addr, address->ai_addrlen) < 0
                && errno != EINPROGRESS)) {
        error = errno;
        close(fd);
        errno = error;
        return -1;
    }

    return fd;
}

/*!
 * @brief Wait for a connection open_connection() started
 *
 * Leaves the socket blocking, with Nagle's algorithm off, as the session's
 * reads and writes expect.
 *
 * @param[in] fd       the socket
 * @param[in] timeout  seconds to wait
 * @returns 0, or -1 with errno set, ETIMEDOUT when the wait ends first
 */
static int await_connection(int fd, int timeout)
{
    struct pollfd pfd = { fd, POLLOUT, 0 };
    int nodelay = 1;
    int error = 0;
    socklen_t error_len = sizeof(error);
    int flags;
    int ret;

    do {
        ret = poll(&pfd, 1, timeout * 1000);
    } while (ret < 0 && errno == EINTR);

    if (ret == 0) {
        errno = ETIMEDOUT;
        return -1;
    }

    if (ret < 0
            || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_len) < 0) {
        return -1;
    }

    if (error != 0) {
        errno = error;
        return -1;
    }

    flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
        return -1;
    }

    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay,
                   sizeof(nodelay)) < 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not set TCP_NODELAY on fd=%d: %s",
                       fd, strerror(errno));
    }

    return 0;
}

/*!
 * @brief Test whether the server has answered, or closed, an unused connection
 *
 * @param[in] fd  the connection
 * @returns 1 when it has
 */
static int answered_unasked(int fd)
{
    struct pollfd pfd = { fd, POLLIN, 0 };
    return poll(&pfd, 1, 0) > 0;
}

/*!
 * @brief Write an address as text for the log
 *
 * @param[in]  address  the address
 * @param[out] text     receives the text
 */
static void address_text(const struct addrinfo *address,
                         char text[INET6_ADDRSTRLEN])
{
    switch (address->ai_family) {
    case AF_INET6:
        inet_ntop(AF_INET6,
                  &((struct sockaddr_in6 *) address->ai_addr)->sin6_addr,
                  text, INET6_ADDRSTRLEN);
        break;

    case AF_INET:
        inet_ntop(AF_INET,
                  &((struct sockaddr_in *) address->ai_addr)->sin_addr,
                  text, INET6_ADDRSTRLEN);
        break;

    default:
        snprintf(text, INET6_ADDRSTRLEN, "unknown address family");
        break;
    }
}

static struct afp_server *server_base = NULL;
static pthread_mutex_t server_list_mutex = PTHREAD_MUTEX_INITIALIZER;
/* Broadcast under the server list's lock as an unmount or a detach ends */
static pthread_cond_t unmounts_end = PTHREAD_COND_INITIALIZER;
/* Set where an unmount or an exit's drain found written bytes lost */
static int bytes_lost;
/* Taken around getpwuid(), whose answer two connects would share */
static pthread_mutex_t passwd_mutex = PTHREAD_MUTEX_INITIALIZER;
static int auto_shutdown_on_unmount = 0;
static int auto_disconnect_on_unmount = 1;

/*!
 * @brief Set whether the front end shuts down at the last unmount
 *
 * @param[in] enabled  1 to shut down
 */
void afp_set_auto_shutdown_on_unmount(int enabled)
{
    auto_shutdown_on_unmount = enabled;
}

/*!
 * @brief Whether the front end shuts down at the last unmount
 *
 * @returns 1 when it does
 */
int afp_get_auto_shutdown_on_unmount(void)
{
    return auto_shutdown_on_unmount;
}

/*!
 * @brief Set whether a server disconnects once no volume is attached
 *
 * @param[in] enabled  1 to disconnect
 */
void afp_set_auto_disconnect_on_unmount(int enabled)
{
    auto_disconnect_on_unmount = enabled;
}

/*!
 * @brief Whether requests may still be sent to a server
 *
 * A server is valid from afp_server_init() until afp_server_remove()
 * takes it off the list, through every state the connect path assigns.
 * The server must be alive: the loop holds it across a receive, afpsld's
 * command handlers and afpfsd's commands hold it through their lookups,
 * and the FUSE front end joins its workers before it removes the last
 * volume's server. The state's writers hold the list lock and store it
 * atomically, so this check, on every request's path, takes no lock.
 *
 * @param[in] server  the server, or NULL
 * @returns 1 from afp_server_init() until afp_server_remove(), listed or
 *          not; 0 for NULL, a removed server, or one never set up
 */
int server_still_valid(struct afp_server * server)
{
    if (server == NULL) {
        return 0;
    }

    switch (__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)) {
    case SERVER_STATE_CONNECTED:
    case SERVER_STATE_DISCONNECTED:
    case SERVER_STATE_CONNECTING:
        return 1;

    default:
        return 0;
    }
}

/*!
 * @brief The first server of the list
 *
 * @returns the server, or NULL
 */
struct afp_server *get_server_base(void)
{
    return server_base;
}

/*!
 * @brief Find a listed server by its signature
 *
 * @param[in] signature  AFP_SIGNATURE_LEN bytes
 * @returns the server, or NULL
 */
struct afp_server *find_server_by_signature(char *signature)
{
    struct afp_server * s;

    for (s = get_server_base(); s; s = s->next) {
        if (memcmp(s->signature, signature, AFP_SIGNATURE_LEN) == 0) {
            return s;
        }
    }

    return NULL;
}

/*!
 * @brief Find a listed server by any of its names
 *
 * @param[in] name  the name
 * @returns the server, or NULL
 */
struct afp_server *find_server_by_name(char *name)
{
    for (struct afp_server * s = get_server_base(); s; s = s->next) {
        if (strcmp(s->server_name_utf8, name) == 0) {
            return s;
        }

        if (strcmp(s->server_name, name) == 0) {
            return s;
        }

        if (strcmp(s->server_name_printable, name) == 0) {
            return s;
        }
    }

    return NULL;
}

/*!
 * @brief Hold a server while the list still holds it
 *
 * @param[in] target  the server
 * @returns the server, held, or NULL
 */
struct afp_server *find_server_by_pointer(struct afp_server *target)
{
    pthread_mutex_lock(&server_list_mutex);

    for (struct afp_server *s = server_base; s; s = s->next) {
        if (s == target) {
            __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&server_list_mutex);
            return s;
        }
    }

    pthread_mutex_unlock(&server_list_mutex);
    return NULL;
}

/*!
 * @brief Find a listed server by any address of an address list
 *
 * @param[in] address  the address list
 * @returns the server, or NULL
 */
struct afp_server *find_server_by_address(struct addrinfo *address)
{
    struct afp_server *s;

    for (s = server_base; s; s = s->next) {
        for (struct addrinfo *p = address; p; p = p->ai_next) {
            if (s->used_address != NULL && s->used_address->ai_addr != NULL &&
                    p != NULL && p->ai_addr != NULL &&
                    s->used_address->ai_addrlen == p->ai_addrlen &&
                    memcmp(s->used_address->ai_addr, p->ai_addr,
                           p->ai_addrlen) == 0) {
                return s;
            }
        }
    }

    return NULL;
}

/*!
 * @brief Test whether a signature names a server: 16 bytes, not all zero
 *
 * @param[in] signature  the signature of a status reply
 * @returns 1 when it does, 0 otherwise
 */
int afp_signature_is_valid(const char signature[AFP_SIGNATURE_LEN])
{
    static const char zero_signature[AFP_SIGNATURE_LEN] = {0};
    return memcmp(signature, zero_signature, sizeof(zero_signature)) != 0;
}

/*!
 * @brief Test whether a server's status carried a signature that names it
 *
 * @param[in] server  the server, or NULL
 * @returns 1 when it did, 0 otherwise
 */
int afp_server_has_valid_signature(const struct afp_server *server)
{
    return server != NULL && afp_signature_is_valid(server->signature);
}

/*!
 * @brief Read a server's status over a connection of its own
 *
 * Runs wholly on the calling thread, outside the loop.
 *
 * @param[in]  address   the addresses to try, in order
 * @param[out] status    what the server reports
 * @param[out] answered  receives the address that answered, or NULL
 * @returns 0, or a negative errno: the connect's when no address connects,
 *          the exchange's when the connected server does not answer
 */
int afp_server_probe(struct addrinfo *address,
                     struct afp_server_status *status,
                     const struct addrinfo **answered)
{
    int error = EINVAL;

    for (; address; address = address->ai_next) {
        char text[INET6_ADDRSTRLEN];
        int fd;
        int rc;
        address_text(address, text);
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Attempting connection to %s ...", text);
        fd = open_connection(address);

        if (fd < 0) {
            error = errno;
            continue;
        }

        if (await_connection(fd, AFP_CONNECT_WAIT) < 0) {
            error = errno;
            close(fd);
            continue;
        }

        if (answered) {
            *answered = address;
        }

        rc = afpc_dsi_getstatus(fd, status);
        close(fd);
        return rc;
    }

    return error ? -error : -EIO;
}

/*!
 * @brief Take a status reply's fields into the server and identify it
 *
 * @param[in,out] server  the server
 * @param[in]     status  what the server reported
 */
void afp_server_adopt_status(struct afp_server *server,
                             const struct afp_server_status *status)
{
    memcpy(server->server_name, status->server_name,
           sizeof(server->server_name));
    memcpy(server->server_name_utf8, status->server_name_utf8,
           sizeof(server->server_name_utf8));
    memcpy(server->server_name_printable, status->server_name_printable,
           sizeof(server->server_name_printable));
    memcpy(server->machine_type, status->machine_type,
           sizeof(server->machine_type));
    memcpy(server->signature, status->signature, sizeof(server->signature));
    memcpy(server->icon, status->icon, sizeof(server->icon));
    memcpy(server->versions, status->versions, sizeof(server->versions));
    server->supported_uams = status->supported_uams;
    server->flags = status->flags;
    afp_server_identify(server);
}

/*!
 * @brief Give a server the address of its next connection
 *
 * The swap runs under the server list's lock, under which the status text
 * reads the address in use, and the old address is freed after it.
 *
 * @param[in,out] server   the server
 * @param[in]     address  the address, which the server then owns
 */
void afp_server_replace_address(struct afp_server *server,
                                struct addrinfo *address)
{
    struct addrinfo *old = NULL;

    if (!server || !address) {
        return;
    }

    pthread_mutex_lock(&server_list_mutex);

    if (server->address != address) {
        old = server->address;
        server->address = address;
    }

    server->used_address = NULL;
    pthread_mutex_unlock(&server_list_mutex);

    if (old) {
        freeaddrinfo(old);
    }
}

/*!
 * @brief Take a reference on a server
 *
 * @param[in,out] s  the server
 */
void afp_server_hold(struct afp_server *s)
{
    __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
}

/*!
 * @brief Drop a reference on a server, freeing it with the last
 *
 * @param[in,out] s  the server
 */
void afp_server_release(struct afp_server *s)
{
    if (__atomic_sub_fetch(&s->refcount, 1, __ATOMIC_ACQ_REL) == 0) {
        afp_free_server(&s);
    }
}

/*!
 * @brief Hold every listed server, in one take of the list lock
 *
 * The caller releases every server in the array, then frees the array.
 *
 * @param[out] count  receives the number of servers held
 * @returns the servers, in list order, or NULL with count 0 for no memory
 */
struct afp_server **afp_server_hold_listed(size_t *count)
{
    struct afp_server **held;
    size_t listed = 0;
    size_t n = 0;
    pthread_mutex_lock(&server_list_mutex);

    for (const struct afp_server *s = server_base; s; s = s->next) {
        listed++;
    }

    /* One spare: an empty list still gets an array; NULL means no memory */
    held = calloc(listed + 1, sizeof(*held));

    for (struct afp_server *s = server_base;
            held && s && n < listed; s = s->next) {
        afp_server_hold(s);
        held[n++] = s;
    }

    pthread_mutex_unlock(&server_list_mutex);
    *count = n;

    if (held == NULL) {
        log_for_client(NULL, AFPFSD, LOG_ERR,
                       "No memory to hold the listed servers; no session ends");
    }

    return held;
}

/*!
 * @brief Find a server by name, and hold it
 *
 * @param[in] name  the name
 * @returns the server, held, or NULL
 */
struct afp_server *afp_server_find_by_name_hold(char *name)
{
    struct afp_server * s;
    pthread_mutex_lock(&server_list_mutex);
    s = find_server_by_name(name);

    if (s) {
        __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
    }

    pthread_mutex_unlock(&server_list_mutex);
    return s;
}

/*!
 * @brief Find a server by address, and hold it
 *
 * @param[in] address  the address list
 * @returns the server, held, or NULL
 */
struct afp_server *afp_server_find_by_address_hold(struct addrinfo * address)
{
    struct afp_server * s;
    pthread_mutex_lock(&server_list_mutex);
    s = find_server_by_address(address);

    if (s) {
        __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
    }

    pthread_mutex_unlock(&server_list_mutex);
    return s;
}

/*!
 * @brief Find a volume by its address, and hold its server
 *
 * @param[in] id  the volume's address
 * @returns the volume, or NULL
 */
struct afp_volume *afp_volume_find_by_pointer_hold(void *id)
{
    struct afp_volume * v;
    pthread_mutex_lock(&server_list_mutex);

    for (struct afp_server * s = server_base; s; s = s->next) {
        for (int j = 0; j < s->num_volumes; j++) {
            v = &s->volumes[j];

            if ((void *) v == id) {
                __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
                pthread_mutex_unlock(&server_list_mutex);
                return v;
            }
        }
    }

    pthread_mutex_unlock(&server_list_mutex);
    return NULL;
}

/*!
 * @brief Find the volume whose mount point is the one given, and hold its
 *        server
 *
 * The volume's mount point is matched whatever its mounted state.
 * afpfsd runs each command on a thread of its own, so another client's
 * unmount can remove the server while a command uses it; the reference
 * keeps the server until the command releases it.
 *
 * @param[in] mountpoint  the mount point
 * @returns the volume, its server held until afp_server_release(), or
 *          NULL when no volume has that mount point
 */
struct afp_volume *afp_volume_find_by_mountpoint_hold(const char *mountpoint)
{
    struct afp_volume * v;
    pthread_mutex_lock(&server_list_mutex);

    for (struct afp_server * s = server_base; s; s = s->next) {
        for (int j = 0; j < s->num_volumes; j++) {
            v = &s->volumes[j];

            if (strcmp(v->mountpoint, mountpoint) == 0) {
                __atomic_add_fetch(&s->refcount, 1, __ATOMIC_RELAXED);
                pthread_mutex_unlock(&server_list_mutex);
                return v;
            }
        }
    }

    pthread_mutex_unlock(&server_list_mutex);
    return NULL;
}

/*!
 * @brief Lock the server list
 */
void afp_lock_server_list(void)
{
    pthread_mutex_lock(&server_list_mutex);
}

/*!
 * @brief Unlock the server list
 */
void afp_unlock_server_list(void)
{
    pthread_mutex_unlock(&server_list_mutex);
}

/*!
 * @brief Whether any of a server's volumes is mounted or unmounting
 *
 * @param[in] server  the server
 * @returns 1 when one is
 */
int something_is_mounted(struct afp_server * server)
{
    int i;

    for (i = 0; i < server->num_volumes; i++) {
        if (__atomic_load_n(&server->volumes[i].mounted, __ATOMIC_ACQUIRE)
                != AFP_VOLUME_UNMOUNTED) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Whether any of a server's volumes, but one, is attached
 *
 * @param[in] server  the server
 * @param[in] except  the volume left out, or NULL for none
 * @returns 1 when one of the others is not detached, 0 otherwise
 */
int something_is_attached(const struct afp_server *server,
                          const struct afp_volume *except)
{
    for (int i = 0; i < server->num_volumes; i++) {
        if (&server->volumes[i] != except
                && __atomic_load_n(&server->volumes[i].attached,
                                   __ATOMIC_ACQUIRE) != AFP_VOLUME_DETACHED) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Whether an unmount or a detach of any of a server's volumes is under
 *        way
 *
 * @param[in] server  the server
 * @returns 1 for a volume unmounting or detaching
 */
static int something_is_unmounting(const struct afp_server *server)
{
    for (int i = 0; i < server->num_volumes; i++) {
        if (__atomic_load_n(&server->volumes[i].mounted, __ATOMIC_ACQUIRE)
                == AFP_VOLUME_UNMOUNTING
                || __atomic_load_n(&server->volumes[i].attached,
                                   __ATOMIC_ACQUIRE) == AFP_VOLUME_DETACHING) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief Wait until no unmount or detach of a server's volumes is under way
 *
 * @param[in] s  the server, held
 */
void afp_server_await_unmounts(struct afp_server *s)
{
    pthread_mutex_lock(&server_list_mutex);

    while (something_is_unmounting(s)) {
        afpc_point(AFPC_POINT_UNMOUNTS_WAIT, s);
        pthread_cond_wait(&unmounts_end, &server_list_mutex);
    }

    pthread_mutex_unlock(&server_list_mutex);
}

/*!
 * @brief Read and clear the mark that an unmount or an exit's drain lost
 *        written bytes
 *
 * @returns 1 where one did since the last take
 */
int afp_bytes_lost_take(void)
{
    return __atomic_exchange_n(&bytes_lost, 0, __ATOMIC_ACQ_REL);
}

/*!
 * @brief Detach a volume at unmount
 *
 * Closes the forks still open. Once no volume of the server stays attached,
 * the server logs out and is removed, unless afpsld turned that off.
 *
 * @param[in,out] volume  the attached volume
 * @returns the open files whose written bytes the server did not all take, or -1
 *          for NULL
 */
int afp_detach_volume(struct afp_volume * volume)
{
    struct afp_server * server;
    int lost;

    if (volume == NULL) {
        return -1;
    }

    server = volume->server;
    __atomic_store_n(&volume->attached, AFP_VOLUME_DETACHING, __ATOMIC_RELEASE);
    /* The forks' flushes tell the cache, which empties after them. */
    lost = remove_fork_list(volume);
    afpc_point(AFPC_POINT_DETACH_FREED, volume);
    dir_cache_purge(volume);

    /* A close on a dropped connection would reconnect to send it. */
    if (volume->dtrefnum
            && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            == SERVER_STATE_CONNECTED) {
        afp_closedt(server, volume->dtrefnum);
    }

    volume->dtrefnum = 0;

    if (lost > 0) {
        __atomic_store_n(&bytes_lost, 1, __ATOMIC_RELEASE);
    }

    pthread_mutex_lock(&server_list_mutex);
    __atomic_store_n(&volume->attached, AFP_VOLUME_DETACHED, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&unmounts_end);
    pthread_mutex_unlock(&server_list_mutex);
    afpc_point(AFPC_POINT_DETACHED, volume);

    if (something_is_attached(server, NULL)) {
        return lost;
    }

    if (auto_disconnect_on_unmount) {
        afp_server_logout(server);
    }

    return lost;
}

/*!
 * @brief Detach every volume of a server that is not detached, and close
 *        the files of one that is
 *
 * Volumes afp_server_prepare_end() marked detaching are detached too. In
 * afpsld, a client can open a file on a volume another client detached.
 *
 * @param[in,out] server  the server
 * @returns 0, or 1 when a detach fails
 */
int afp_unmount_all_volumes(struct afp_server * server)
{
    int i;

    for (i = 0; i < server->num_volumes; i++) {
        if (__atomic_load_n(&server->volumes[i].attached, __ATOMIC_ACQUIRE)
                == AFP_VOLUME_DETACHED) {
            remove_fork_list(&server->volumes[i]);
        } else if (afp_detach_volume(&server->volumes[i]) < 0) {
            return 1;
        }
    }

    return 0;
}

/*!
 * @brief End an unmount the volume stays mounted after: its states stored
 *        back under the server list's lock, for the exit's wait
 *
 * @param[in,out] volume    the volume
 * @param[in]     attached  the attached state to store back, or NULL for none
 */
static void restore_volume(struct afp_volume *volume,
                           const unsigned char *attached)
{
    pthread_mutex_lock(&server_list_mutex);

    if (attached) {
        __atomic_store_n(&volume->attached, *attached, __ATOMIC_RELEASE);
    }

    __atomic_store_n(&volume->mounted, AFP_VOLUME_MOUNTED, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&unmounts_end);
    pthread_mutex_unlock(&server_list_mutex);
}

/*!
 * @brief Clear the ending mark from a setter's name; the server's post then
 *        brings the bytes its drain left held where the session is awake
 *
 * @param[in,out] s     the server
 * @param[in]     name  the setter's DSI_ENDING_* name
 */
static void clear_mark(struct afp_server *s, unsigned char name)
{
    if (afpc_dsi_clear_ending(s, name) && !afp_server_is_suspended(s)
            && rings_behind_taken(s) > 0) {
        struct dsi_post *post = &s->post;
        afpc_dsi_post_queue(s, &post, 1);
    }
}

/*!
 * @brief Drain every fork that writes behind on each volume of a server not
 *        detached
 *
 * @param[in,out] s       the server
 * @param[in]     text    the log's words for a fork left holding bytes, or
 *                        NULL for no line
 * @param[out]    failed  receives the forks found failed
 * @returns the forks left holding bytes, a volume whose references could not
 *          be taken counting one
 */
static int drain_volumes(struct afp_server *s, const char *text, int *failed)
{
    int held = 0;
    *failed = 0;

    for (int i = 0; i < s->num_volumes; i++) {
        struct afp_volume *v = &s->volumes[i];
        int volume_failed;
        int n;

        if (__atomic_load_n(&v->attached, __ATOMIC_ACQUIRE)
                == AFP_VOLUME_DETACHED) {
            continue;
        }

        n = forklist_drain_volume(v, text, &volume_failed);
        held += n < 0 ? 1 : n;
        *failed += volume_failed;
    }

    return held;
}

/*!
 * @brief Leave an unmount no suspend refuses to the one under way, which a
 *        refusal's restore then makes unmount as it
 *
 * @param[in,out] volume  the volume
 * @returns 1 where the one under way owes it, 0 where that one has ended,
 *          restored or unmounted
 */
static int owe_unmount(struct afp_volume *volume)
{
    int owed;
    pthread_mutex_lock(&volume->startup_mutex);
    owed = __atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
           == AFP_VOLUME_UNMOUNTING;

    if (owed) {
        volume->unmount_owed = 1;
    }

    pthread_mutex_unlock(&volume->startup_mutex);
    return owed;
}

/*!
 * @brief Unmount a mounted volume and detach it
 *
 * A server's last volume makes the session end's first steps and drains its
 * files before the front end's unmount; a refused one restores its state.
 *
 * @param[in,out] volume     the volume, or NULL
 * @param[in]     refusable  1 for an unmount a suspend under way refuses
 * @returns the open files whose written bytes the server did not all take, -1 for
 *          NULL or one the front end keeps, else an AFP_UNMOUNT_* value
 */
int afp_unmount_volume(struct afp_volume * volume, int refusable)
{
    unsigned char mounted = AFP_VOLUME_MOUNTED;
    unsigned char attached;
    int ended = AFP_END_BESIDE;
    int failed;
    int owed;
    int ends;

    if (volume == NULL) {
        return -1;
    }

    afpc_point(AFPC_POINT_UNMOUNT_SWAP, volume);

    /* Commands run on threads of their own: one unmount alone goes on. */
    while (!__atomic_compare_exchange_n(&volume->mounted, &mounted,
                                        AFP_VOLUME_UNMOUNTING, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        afpc_point(AFPC_POINT_UNMOUNT_LOST, volume);

        if (mounted != AFP_VOLUME_UNMOUNTING) {
            return AFP_UNMOUNT_NOT_MOUNTED;
        }

        if (refusable || owe_unmount(volume)) {
            return AFP_UNMOUNT_UNDER_WAY;
        }

        mounted = AFP_VOLUME_MOUNTED;
    }

    afpc_point(AFPC_POINT_UNMOUNT_SWAPPED, volume);
    attached = __atomic_load_n(&volume->attached, __ATOMIC_ACQUIRE);
    ends = auto_disconnect_on_unmount
           && !something_is_attached(volume->server, volume);

    if (ends) {
        ended = afp_server_prepare_end(volume->server, refusable);
    }

    if (ended == AFP_END_REFUSED) {
        restore_volume(volume, NULL);
        /* FUSE's own end, or an unmount no suspend refuses, met its span. */
        pthread_mutex_lock(&volume->startup_mutex);
        owed = volume->destroyed_while_unmounting || volume->unmount_owed;
        volume->unmount_owed = 0;
        pthread_mutex_unlock(&volume->startup_mutex);
        return owed ? afp_unmount_volume(volume, 0) : AFP_UNMOUNT_SUSPENDING;
    }

    if (ends) {
        (void) drain_volumes(volume->server, NULL, &failed);
    }

    if (libafpclient->unmount_volume && libafpclient->unmount_volume(volume) != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "FUSE unmount not supported - volume remains mounted on %s",
                       volume->mountpoint);
        restore_volume(volume, ends ? &attached : NULL);

        if (ends && ended == AFP_END_TOOK) {
            clear_mark(volume->server, DSI_ENDING_UNMOUNT);
        }

        return -1;
    }

    __atomic_store_n(&volume->mounted, AFP_VOLUME_UNMOUNTED, __ATOMIC_RELEASE);
    /* Detaching the last volume can free its server and volume storage. */
    return afp_detach_volume(volume);
}

/*!
 * @brief Mark a volume's start as pending; the caller holds startup_mutex
 *
 * @param[in,out] v  the volume
 */
void afp_volume_start_begun(struct afp_volume *v)
{
    v->starting = 1;
}

/*!
 * @brief End a volume's pending start, waking every wait for it; the caller
 *        holds startup_mutex
 *
 * @param[in,out] v  the volume
 */
void afp_volume_start_ended(struct afp_volume *v)
{
    v->starting = 0;
    pthread_cond_broadcast(&v->startup_condition_cond);
}

/*!
 * @brief Wait until a volume's pending start has ended
 *
 * @param[in,out] v  the volume, its server held
 */
void afp_volume_await_start(struct afp_volume *v)
{
    pthread_mutex_lock(&v->startup_mutex);

    while (v->starting) {
        afpc_point(AFPC_POINT_START_WAIT, v);
        pthread_cond_wait(&v->startup_condition_cond, &v->startup_mutex);
    }

    pthread_mutex_unlock(&v->startup_mutex);
}


/*!
 * @brief Free a volume list, each volume's cache and locks first
 *
 * @param[in,out] volumes  the list, or NULL
 * @param[in]     count    its length
 */
void afp_free_volumes(struct afp_volume *volumes, unsigned int count)
{
    for (unsigned int i = 0; volumes && i < count; i++) {
        dir_cache_destroy(&volumes[i]);
        pthread_rwlock_destroy(&volumes[i].open_lock);
        pthread_mutex_destroy(&volumes[i].open_forks_mutex);
        pthread_mutex_destroy(&volumes[i].startup_mutex);
        pthread_cond_destroy(&volumes[i].startup_condition_cond);
    }

    free(volumes);
}

/*!
 * @brief Free a server, its buffers and its address list
 *
 * A request lives in its sender's storage, and every sender is done before the
 * last hold goes: no slot holds one. The password is cleared before the free.
 *
 * @param[in,out] sp  the server, set to NULL
 */
void afp_free_server(struct afp_server **sp)
{
    struct afp_server * server;

    if (sp == NULL) {
        return;
    }

    server = *sp;

    if (!server) {
        return;
    }

    if (server->incoming_buffer) {
        free(server->incoming_buffer);
    }

    afp_free_volumes(server->volumes, server->num_volumes);
    free(server->unclosed_forks);
    explicit_bzero(server->password, sizeof(server->password));
    pthread_mutex_destroy(&server->unclosed_forks_mutex);
    pthread_mutex_destroy(&server->send_mutex);
    pthread_mutex_destroy(&server->op_mutex);
    rings_free(server);
    afpc_dsi_ring_free(server);

    if (server->address) {
        freeaddrinfo(server->address);
    }

    afpc_point(AFPC_POINT_SERVER_FREE, server);
    free(server);
    *sp = NULL;
}

/*!
 * @brief Set the call that stops a server's deferred sender at its removal
 *
 * @param[in,out] s     the server, whose mount has not run
 * @param[in]     hook  the stop
 * @param[in]     arg   its argument
 */
void afp_server_set_stop_hook(struct afp_server *s, afp_stop_hook hook,
                              void *arg)
{
    s->stop_arg = arg;
    __atomic_store_n(&s->stop_hook, hook, __ATOMIC_RELEASE);
}

/*!
 * @brief Run a server's stop hook where one is set, once among its callers
 *
 * @param[in,out] s  the server
 */
void afp_server_run_stop_hook(struct afp_server *s)
{
    afp_stop_hook hook = __atomic_exchange_n(&s->stop_hook, NULL,
                                             __ATOMIC_ACQ_REL);

    if (hook) {
        hook(s->stop_arg);
    }
}

/*!
 * @brief Take a server off the list and end its connection
 *
 * The unlink marks the server destroyed under the list lock, which is
 * the state validity reads. The connection then ends: its descriptor
 * leaves the loop's set and every request waiting on it fails with EIO.
 * The stop hook then joins the deferred sender, so the sender's own thread
 * never removes its server. The creation's reference is released last.
 *
 * @param[in,out] s  the server, or NULL
 * @returns 0, or -ENOENT for a server that was not listed
 */
int afp_server_remove(struct afp_server *s)
{
    struct afp_server *s2;
    int replaced = 0;
    int found = 0;

    if (s == NULL) {
        return 0;
    }

    pthread_mutex_lock(&server_list_mutex);

    if (s == server_base) {
        server_base = s->next;
        found = 1;
    } else {
        for (s2 = server_base; s2; s2 = s2->next) {
            if (s == s2->next) {
                s2->next = s->next;
                found = 1;
                break;
            }
        }
    }

    if (found) {
        replaced = s->connect_state;
        __atomic_store_n(&s->connect_state, SERVER_STATE_DESTROYED,
                         __ATOMIC_RELEASE);
    }

    pthread_mutex_unlock(&server_list_mutex);

    if (!found) {
        return -ENOENT;
    }

    if (replaced == SERVER_STATE_CONNECTED) {
        afp_server_wake_waiters();
    }

    loop_disconnect(s);
    afp_server_run_stop_hook(s);
    /* Release the initial reference from creation.
     * The server will be freed when all holders release. */
    afp_server_release(s);
    return 0;
}

/*!
 * @brief Log a server's session out, end its connection and remove it
 *
 * The logout starts no reconnect; with the loop on another thread, the caller
 * waits for afpd to end the logged-out session, or for the expiry.
 *
 * @param[in,out] s  the server, whose connection may be down and which may
 *                   be off the list
 * @returns afp_server_remove()'s result
 */
int afp_server_logout(struct afp_server *s)
{
    afp_logout(s);
    afpc_dsi_half_close(s);
    loop_disconnect(s);
    return afp_server_remove(s);
}

/*!
 * @brief Allocate a server for an address, neither listed nor connected
 *
 * @param[in] address  the server's address list, which the server then owns
 *                     and frees with itself, or NULL
 * @returns the server, holding one reference, or NULL when memory runs out
 */
struct afp_server *afp_server_init(struct addrinfo * address)
{
    struct afp_server * s;
    struct passwd *pw;
    void *p;

    if (posix_memalign(&p, AFP_LINE, sizeof(*s)) != 0) {
        return NULL;
    }

    s = p;
    memset((void *) s, 0, sizeof(*s));
    s->exit_flag = 0;
    s->next = NULL;
    s->bufsize = 128 * 1024;
    s->incoming_buffer = malloc(s->bufsize);

    if (s->incoming_buffer == NULL) {
        free(s);
        return NULL;
    }

    s->attention_quantum = AFP_DEFAULT_ATTENTION_QUANTUM;
    s->fd = -1;
    s->connect_state = SERVER_STATE_DISCONNECTED;
    s->address = address;
    /* Initialize mutexes */
    pthread_mutex_init(&s->unclosed_forks_mutex, NULL);
    pthread_mutex_init(&s->send_mutex, NULL);
    pthread_mutex_init(&s->op_mutex, NULL);
    afpc_dsi_ring_init(s);
    rings_make(s);
    afp_server_connection_generation_init(s);
    s->refcount = 1;
    /* AFP 3.3+ replay cache - initialized to disabled */
    s->supports_replay_cache = 0;
    /* A user the passwd database lacks keeps the process's IDs, and a name
     * no server user has. getpwuid() answers in one buffer, which each call
     * rewrites as it reads the database. */
    pthread_mutex_lock(&passwd_mutex);
    pw = getpwuid(geteuid());

    if (pw) {
        s->passwd.pw_uid = pw->pw_uid;
        s->passwd.pw_gid = pw->pw_gid;
        snprintf(s->passwd_name, sizeof(s->passwd_name), "%s", pw->pw_name);
    } else {
        s->passwd.pw_uid = geteuid();
        s->passwd.pw_gid = getegid();
    }

    pthread_mutex_unlock(&passwd_mutex);
    s->passwd.pw_name = s->passwd_name;
    return s;
}

/*!
 * @brief Copy a server's public details into the structure afpc reads
 *
 * @param[in]  server  the server
 * @param[out] basic   receives the details
 */
void afp_server_fill_basic(const struct afp_server *server,
                           struct afpc_server_info *basic)
{
    memset(basic, 0, sizeof(*basic));
    memcpy(basic->server_name_printable,
           server->server_name_printable,
           sizeof(basic->server_name_printable));
    /* The public field is a byte shorter than the server's: a type of
     * sixteen characters loses its last to keep its terminator. */
    memcpy(basic->machine_type,
           server->machine_type,
           sizeof(basic->machine_type) - 1);
    memcpy(basic->icon,
           server->icon,
           sizeof(basic->icon));
    memcpy(basic->signature,
           server->signature,
           sizeof(basic->signature));
    memcpy(basic->versions,
           server->versions,
           sizeof(basic->versions));
    basic->supported_uams = server->supported_uams;
    basic->flags = server->flags;
    basic->server_type = server->server_type;
}

#define AFP_CLIENT_ID_LEN 16

static pthread_once_t client_identity_once = PTHREAD_ONCE_INIT;
static struct afp_token client_id;
static uint32_t client_id_time;

/*!
 * @brief Make the client's ID for session tokens, once per process
 *
 * afpd ends a session of the same ID and another time as one a restarted
 * client left, so neither changes while the process runs.
 */
static void make_client_identity(void)
{
    pid_t pid = getpid();
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    client_id_time = (uint32_t) time(NULL);
    client_id.length = AFP_CLIENT_ID_LEN;
    memcpy(client_id.data, &pid, sizeof(pid));
    memcpy(client_id.data + sizeof(pid), &client_id_time,
           sizeof(client_id_time));

    if (fd >= 0) {
        char random[AFP_CLIENT_ID_LEN];

        if (read(fd, random, sizeof(random)) == (ssize_t) sizeof(random)) {
            memcpy(client_id.data, random, sizeof(random));
        }

        close(fd);
    }
}

/*!
 * @brief Ask the server for the token a reconnect continues the session with
 *
 * A server that refuses the request, or does not continue sessions, holds no
 * token, so a reconnect starts a new session.
 *
 * @param[in,out] server  server with a session logged in
 */
void afp_server_take_token(struct afp_server *server)
{
    server->token.length = 0;

    if (!afp_server_continues_sessions(server)) {
        return;
    }

    pthread_once(&client_identity_once, make_client_identity);
    /* The reply fills the token: a request whose own reconnect started a
     * new session leaves the token that session took. */
    afp_getsessiontoken(server, kLoginWithTimeAndID, client_id_time,
                        &client_id, &server->token);
}

/*!
 * @brief Note a DSICloseSession: the session the token names has ended
 *
 * @param[in,out] server  server that closed the session
 */
void afp_server_token_ended(struct afp_server *server)
{
    /* afpd closes a reconnect's own connection when it refuses its login,
     * and the token's session lives on. */
    if (__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            == SERVER_STATE_CONNECTED) {
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
    }
}

/*!
 * @brief Log in with the server's UAM, user name and password
 *
 * @param[in,out] server  server with a DSI session open
 * @param[out]    mesg    receives why a login fails
 * @param[in,out] l       bytes of mesg in use
 * @param[in]     max     capacity of mesg
 * @returns 0, also for kFPMiscErr and kFPCallNotSupported, which it takes
 *          for a session already logged in, or 1 when the login fails
 */
int afp_server_login(struct afp_server *server,
                     char *mesg, unsigned int *l, unsigned int max)
{
    int rc;
    __atomic_store_n(&server->password_login,
                     (unsigned char)(server->using_uam != UAM_NOUSERAUTHENT
                                     && server->password[0] != '\0'),
                     __ATOMIC_RELEASE);
    rc = afp_dologin(server, server->using_uam,
                     server->username, server->password);

    switch (rc) {
    case -1:
        *l += snprintf(mesg + *l, max - *l,
                       "Could not find a valid UAM\n");
        goto error;

    case kFPAuthContinue:
        *l += snprintf(mesg + *l, max - *l,
                       "Unsupported authentication method\n");
        goto error;

    case kFPBadUAM:
        *l += snprintf(mesg + *l, max - *l,
                       "Specified UAM is unknown\n");
        goto error;

    case kFPBadVersNum:
        *l += snprintf(mesg + *l, max - *l,
                       "Server does not support this AFP version\n");
        goto error;

    case kFPCallNotSupported:
    case kFPMiscErr:
        *l += snprintf(mesg + *l, max - *l,
                       "Already logged in\n");
        break;

    case kFPNoServer:
        *l += snprintf(mesg + *l, max - *l,
                       "Authentication server not responding\n");
        goto error;

    case kFPPwdExpiredErr:
    case kFPPwdNeedsChangeErr:
        *l += snprintf(mesg + *l, max - *l,
                       "Warning: password needs changing\n");
        goto error;

    case kFPServerGoingDown:
        *l += snprintf(mesg + *l, max - *l,
                       "Server going down, so I can't log you in\n");
        goto error;

    case kFPUserNotAuth:
        *l += snprintf(mesg + *l, max - *l,
                       "Authentication failed\n");
        goto error;

    case 0:
        break;

    default:
        *l += snprintf(mesg + *l, max - *l,
                       "Unknown error, maybe username/passwd needed?\n");
        goto error;
    }

    return 0;
error:
    return 1;
}

/*!
 * @brief Change a user's password with the session's UAM
 *
 * @param[in] server     the server
 * @param[in] username   the user
 * @param[in] oldpasswd  the current password
 * @param[in] newpasswd  the new one
 * @returns afp_dopasswd()'s result
 */
int afp_server_passwd(struct afp_server *server,
                      char *username, char *oldpasswd, char *newpasswd)
{
    return afp_dopasswd(server, server->using_uam, username, oldpasswd,
                        newpasswd);
}


/*!
 * @brief Find a volume by the name a URL gives
 *
 * @param[in] server   the server
 * @param[in] volname  UTF-8 volume name
 * @returns the volume, or NULL when none matches or the name does not
 *          decode whole
 */
struct afp_volume *find_volume_by_name(struct afp_server * server,
                                       char *volname)
{
    int i;
    struct afp_volume * using_volume = NULL;
    char converted_volname[AFP_VOLUME_NAME_UTF8_LEN];

    /* A name that does not decode whole names another volume. */
    if (convert_utf8dec_to_utf8pre(volname, (int)strlen(volname),
                                   converted_volname,
                                   AFP_VOLUME_NAME_UTF8_LEN) != 0) {
        return NULL;
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "find_volume_by_name: looking for '%s' (converted: '%s')",
                   volname, converted_volname);

    for (i = 0; i < server->num_volumes; i++)  {
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "find_volume_by_name: comparing with volume[%d] '%s'",
                       i, server->volumes[i].volume_name_printable);

        if (strcmp(converted_volname,
                   server->volumes[i].volume_name_printable) == 0) {
            using_volume = &server->volumes[i];
            goto out;
        }
    }

out:
    return using_volume;
}

/*!
 * @brief Open a volume and take its name encoding and attributes
 *
 * A volume without fixed directory IDs is detached again, but in a reconnect,
 * which fails and leaves it attached. A failure writes its reason to mesg.
 *
 * @param[in,out] volume  the volume
 * @param[in]     server  the volume's server
 * @param[out]    mesg    receives the reason for a failure
 * @param[in,out] l       bytes of mesg in use
 * @param[in]     max     capacity of mesg
 * @returns 0 once open, or 1
 */
static int open_volume(struct afp_volume * volume, struct afp_server * server,
                       char *mesg, unsigned int *l, unsigned int max)
{
    unsigned short bitmap =
        kFPVolAttributeBit | kFPVolSignatureBit |
        kFPVolCreateDateBit | kFPVolIDBit |
        kFPVolNameBit;
    char new_encoding;
    int ret;

    if (server->using_version->av_number >= 30) {
        bitmap |= kFPVolNameBit | kFPVolBlockSizeBit;
    }

    /* A new session's directory IDs may differ from the last one's. */
    dir_cache_purge(volume);
    ret = afp_volopen(volume, bitmap,
                      (strlen(volume->volpassword) > 0) ? volume->volpassword : NULL);

    switch (ret) {
    case kFPAccessDenied:
        *l += snprintf(mesg + *l, max - *l,
                       "Incorrect volume password\n");
        goto error;

    case kFPNoErr:
        break;

    case ETIMEDOUT:
        *l += snprintf(mesg + *l, max - *l,
                       "Timed out waiting to open volume\n");
        goto error;

    case kFPBitmapErr:
    case kFPMiscErr:
    case kFPObjectNotFound:
    case kFPParamErr:
    default:
        /* A request not sent or not answered opens no volume either. */
        *l += snprintf(mesg + *l, max - *l,
                       "Could not open volume\n");
        goto error;
    }

    /* It is said that if a volume's encoding will be the same
     * the server's. */
    if (volume->attributes & kSupportsUTF8Names) {
        new_encoding = kFPUTF8Name;
    } else {
        new_encoding = kFPLongName;
    }

    volume->path_encoding = new_encoding;

    if (volume->signature != AFP_VOL_FIXED) {
        /* A detach can remove the server, whose removal joins the deferred
         * sender, which may be this reconnect's thread: its unmount detaches. */
        if (afp_server_reconnects_here(server)) {
            log_for_client(NULL, AFPFSD, LOG_INFO,
                           "Volume %s does not support fixed directories",
                           volume->volume_name_printable);
        } else {
            *l += snprintf(mesg + *l, max - *l,
                           "Volume %s does not support fixed directories\n",
                           volume->volume_name_printable);
            afp_detach_volume(volume);
        }

        goto error;
    }

    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Volume attributes: 0x%04x (UnixPrivs=%d ExtAttrs=%d UTF8Names=%d NoNetworkUIDs=%d)",
                   volume->attributes,
                   !!(volume->attributes & kSupportsUnixPrivs),
                   !!(volume->attributes & kSupportsExtAttrs),
                   !!(volume->attributes & kSupportsUTF8Names),
                   !!(volume->attributes & kNoNetworkUserIDs));

    if (server->using_version->av_number >= 30) {
        if (volume->attributes & kSupportsUnixPrivs) {
            volume->extra_flags |= VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
        } else {
            volume->extra_flags &= ~VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
        }
    } else {
        /* This is very odd, but AFP 2.x doesn't give timestamps for directories */
    }

    return 0;
error:
    return 1;
}

/*!
 * @brief Open a volume, and mark it mounted and attached
 *
 * @param[in,out] volume  the volume
 * @param[in]     server  the volume's server
 * @param[out]    mesg    receives the reason for a failure
 * @param[in,out] l       bytes of mesg in use
 * @param[in]     max     capacity of mesg
 * @returns 0 once mounted and attached, or 1
 */
int afp_connect_volume(struct afp_volume * volume, struct afp_server * server,
                       char *mesg, unsigned int *l, unsigned int max)
{
    if (open_volume(volume, server, mesg, l, max)) {
        return 1;
    }

    __atomic_store_n(&volume->mounted, AFP_VOLUME_MOUNTED, __ATOMIC_RELEASE);
    __atomic_store_n(&volume->attached, AFP_VOLUME_ATTACHED, __ATOMIC_RELEASE);
    return 0;
}

static _Thread_local const struct afp_server *reconnecting;

/*!
 * @brief Take a server's reconnect, naming this thread its owner
 *
 * Every win ends at end_reconnect(), which clears both.
 *
 * @param[in,out] server  the server
 * @returns 1 where this thread won it
 */
static int afp_server_reconnect_try_begin(struct afp_server *server)
{
    char expected = 0;

    if (!__atomic_compare_exchange_n(&server->reconnect_in_progress,
                                     &expected, 1, 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return 0;
    }

    reconnecting = server;
    return 1;
}

/*!
 * @brief Test whether this thread runs the server's reconnect
 *
 * @param[in] server  the server
 * @returns 1 when it does
 */
int afp_server_reconnects_here(const struct afp_server *server)
{
    return reconnecting == server;
}

/* Broadcast when any server's reconnect ends, and a live connection's end */
static pthread_mutex_t reconnect_ends_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reconnect_ends = PTHREAD_COND_INITIALIZER;

/*!
 * @brief End a reconnect this thread began, handing its waiters its outcome
 *
 * Closes kept while it ran go out after it, whatever the outcome; a connected
 * end posts for the held bytes where an entry is taken. Keeps errno.
 *
 * @param[in,out] server   the server
 * @param[in]     outcome  AFP_OUTCOME_CONNECTED, _FAILED or _AGAIN
 */
static void end_reconnect(struct afp_server *server, int outcome)
{
    int saved_errno = errno;
    afpc_point(AFPC_POINT_RECONNECT_ENDS, server);
    pthread_mutex_lock(&reconnect_ends_mutex);
    server->reconnect_outcome = (unsigned char) outcome;
    __atomic_store_n(&server->reconnect_in_progress, 0, __ATOMIC_RELEASE);
    reconnecting = NULL;
    pthread_cond_broadcast(&reconnect_ends);
    pthread_mutex_unlock(&reconnect_ends_mutex);
    afpc_point(AFPC_POINT_RECONNECT_ENDED, server);
    close_unclosed_forks(server);

    if (outcome == AFP_OUTCOME_CONNECTED && rings_behind_taken(server) > 0) {
        struct dsi_post *post = &server->post;
        afpc_dsi_post_queue(server, &post, 1);
    }

    errno = saved_errno;
}

/*!
 * @brief Whether a server's connection of a generation is still up
 *
 * @param[in] server      the server
 * @param[in] generation  the generation
 * @returns 1 while it is the current one, connected or connecting
 */
static int connection_stands(const struct afp_server *server,
                             unsigned int generation)
{
    /* The state first, so no old generation pairs with a later state. */
    int state = __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE);
    return afp_server_connection_generation(server) == generation
           && (state == SERVER_STATE_CONNECTED
               || state == SERVER_STATE_CONNECTING);
}

/*!
 * @brief Wait while another thread reconnects a server, or while a connection
 *        whose end is under way stands
 *
 * A reconnect ends within the waits of its connect and of its requests, and
 * a connection's end within the loop's read of the close or the expiry.
 *
 * @param[in] server      the server
 * @param[in] generation  the connection a refusal at its end met, or
 *                        AFP_AWAIT_BESIDE_RECONNECT
 * @returns the outcome the last reconnect's end stored, but
 *          AFP_OUTCOME_END_WAITED for a generation whose wait met no reconnect
 */
int afp_server_await_reconnect(struct afp_server *server,
                               unsigned int generation)
{
    int met = generation == AFP_AWAIT_BESIDE_RECONNECT;
    int outcome;
    afpc_point(AFPC_POINT_AWAIT, server);
    pthread_mutex_lock(&reconnect_ends_mutex);

    for (;;) {
        if (afp_server_reconnect_is_in_progress(server)) {
            met = 1;
        } else if (generation == AFP_AWAIT_BESIDE_RECONNECT
                   || !connection_stands(server, generation)) {
            break;
        }

        afpc_point(AFPC_POINT_AWAIT_WAIT, server);
        pthread_cond_wait(&reconnect_ends, &reconnect_ends_mutex);
    }

    outcome = met ? server->reconnect_outcome : AFP_OUTCOME_END_WAITED;
    pthread_mutex_unlock(&reconnect_ends_mutex);
    return outcome;
}

/*!
 * @brief Wake every thread waiting beside a reconnect or a connection's end
 *
 * For a store of a connection's state made under another lock.
 */
void afp_server_wake_waiters(void)
{
    pthread_mutex_lock(&reconnect_ends_mutex);
    pthread_cond_broadcast(&reconnect_ends);
    pthread_mutex_unlock(&reconnect_ends_mutex);
}

/* Why reconnect_held() ended */
enum held_end {
    HELD_CONNECTED,
    HELD_FOUND_UP,      /*!< no attempt: the connection was not down */
    HELD_REFUSED,       /*!< no attempt: the session ends or suspends */
    HELD_FAILED,        /*!< an attempt that did not connect, or no password */
};

/*!
 * @brief Connect a disconnected server again, log in and reopen its volumes,
 *        for the thread that owns its reconnect
 *
 * The server must answer with the signature it had, so a changed endpoint
 * never receives the saved credentials, and a removal or a disconnect while
 * the reconnect runs fails it. The reconnect sends alone, and forks survive
 * if the session continues. The caller releases the reconnect.
 *
 * @param[in,out] s     the server
 * @param[out]    mesg  receives the reason for a failure
 * @param[in,out] l     bytes of mesg in use
 * @param[in]     max   capacity of mesg
 * @returns enum held_end; errno set for HELD_REFUSED and HELD_FAILED
 */
static enum held_end reconnect_held(struct afp_server *s, char *mesg,
                                    unsigned int *l, unsigned int max)
{
    int i;
    int ret = 0;
    int rc;
    struct afp_volume * v;
    struct afp_server_status status;
    const struct addrinfo *answered = NULL;
    char expected_signature[AFP_SIGNATURE_LEN];
    char expected_signature_text[AFP_SIGNATURE_LEN * 2 + 1];
    char peer_signature_text[AFP_SIGNATURE_LEN * 2 + 1];
    uint64_t closed[AFP_WINDOW_SET_WORDS] = { 0 };
    unsigned char notified = 1;
    afpc_point(AFPC_POINT_RECONNECT_BEGUN, s);

    /* Another thread's reconnect connected, or the server was removed. */
    if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED) {
        return HELD_FOUND_UP;
    }

    /* Under the state lock: a setter whose mark comes after this read meets
     * this reconnect in its await. */
    if (afpc_dsi_is_ending(s)) {
        *l += snprintf(mesg + *l, max - *l,
                       "Not reconnecting to %s: its session is ending or "
                       "suspending\n",
                       s->server_name_printable);
        errno = ECONNABORTED;
        return HELD_REFUSED;
    }

    if (__atomic_load_n(&s->password_login, __ATOMIC_ACQUIRE)
            && s->password[0] == '\0') {
        *l += snprintf(mesg + *l, max - *l,
                       "Not reconnecting to %s: no password is held for "
                       "its login\n",
                       s->server_name_printable);
        errno = EACCES;
        return HELD_FAILED;
    }

    afpc_point(AFPC_POINT_RECONNECT_ATTEMPT, s);
    /* A notice from here on, on any connection this publishes, stays. */
    __atomic_compare_exchange_n(&s->shutdown_gate, &notified, 2, 0,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);

    /* ServerSignature is optional in AFP, but a nonzero value is mandatory
     * for automatic session reuse.  FPGetSrvrInfo is performed before login
     * so a changed endpoint cannot receive the saved credentials. */
    if (!afp_server_has_valid_signature(s)) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Refusing to reconnect to %s: saved AFP ServerSignature is zero or unavailable",
                       s->server_name_printable);
        *l += snprintf(mesg + *l, max - *l,
                       "Refusing to resume %s without a valid server signature\n",
                       s->server_name_printable);
        errno = EPROTO;
        goto error;
    }

    memcpy(expected_signature, s->signature, sizeof(expected_signature));
    format_server_signature(expected_signature, expected_signature_text);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Verifying AFP ServerSignature before reconnecting to %s (expected %s)",
                   s->server_name_printable, expected_signature_text);
    rc = afp_server_probe(s->address, &status, &answered);

    if (rc == 0 && !afp_signature_is_valid(status.signature)) {
        rc = -EPROTO;
    }

    if (rc != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not read AFP ServerSignature while reconnecting to %s: %s",
                       s->server_name_printable, strerror(-rc));
        *l += snprintf(mesg + *l, max - *l,
                       "Could not verify server signature for %s\n",
                       s->server_name_printable);
        errno = -rc;
        goto error;
    }

    format_server_signature(status.signature, peer_signature_text);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "AFP ServerSignature for %s is %s",
                   s->server_name_printable, peer_signature_text);

    if (memcmp(status.signature, expected_signature,
               sizeof(expected_signature)) != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Refusing to reconnect to %s: AFP ServerSignature mismatch (expected %s, got %s)",
                       s->server_name_printable, expected_signature_text,
                       peer_signature_text);
        *l += snprintf(mesg + *l, max - *l,
                       "Refusing to resume %s: server signature changed or is invalid\n",
                       s->server_name_printable);
        errno = EPROTO;
        goto error;
    }

    if (afp_server_connect(s, 0))  {
        *l += snprintf(mesg + *l, max - *l,
                       "Error resuming connection to %s\n",
                       s->server_name_printable);

        if (errno == 0) {
            errno = ECONNRESET;
        }

        goto error;
    }

    /* The password goes only to the address whose status gave the signature:
     * another address of the name may be another server. */
    if (s->used_address != answered) {
        *l += snprintf(mesg + *l, max - *l,
                       "Refusing to resume %s at another address\n",
                       s->server_name_printable);
        errno = EPROTO;
        goto error;
    }

    if (afp_server_open_session(s) != 0) {
        *l += snprintf(mesg + *l, max - *l,
                       "Error opening DSI session to %s\n",
                       s->server_name_printable);
        errno = ECONNRESET;
        goto error;
    }

    /* The connect leaves EINPROGRESS, which would pass for the login's
     * error. */
    errno = 0;

    if (afp_server_login(s, mesg, l, max)) {
        if (errno == 0) {
            errno = EACCES;
        }

        goto error;
    }

    int answer = kFPMiscErr;

    if (__atomic_exchange_n(&s->token_ended, 0, __ATOMIC_ACQ_REL)) {
        s->token.length = 0;
    }

    if (s->token.length > 0) {
        answer = afp_disconnectoldsession(s, 0, &s->token);

        /* A lost reply leaves the hand-over open, so the token is kept. As
         * afpd 4.5+ queues hand-overs, an expired wait counts as refused. */
        if (afpc_dsi_unanswered(answer) && answer != ETIMEDOUT) {
            *l += snprintf(mesg + *l, max - *l,
                           "Connection to %s ended while resuming\n",
                           s->server_name_printable);
            errno = ECONNRESET;
            goto error;
        }
    }

    if (answer == kFPNoErr) {
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Continued the session on %s",
                       s->server_name_printable);
    } else {
        /* The process that refused the token ends with its connection, so the
         * new session logs in on another, whose token a reconnect can use. */
        if (s->token.length > 0) {
            /* afpd's master hands the connection of an expired wait to the
             * old session, which reads this logout once it takes it over. */
            if (answer == ETIMEDOUT) {
                afp_logout(s);
            }

            s->token.length = 0;

            if (afp_server_connect(s, 0) || s->used_address != answered
                    || afp_server_open_session(s) != 0) {
                *l += snprintf(mesg + *l, max - *l,
                               "Error resuming connection to %s\n",
                               s->server_name_printable);
                errno = ECONNRESET;
                goto error;
            }

            if (afp_server_login(s, mesg, l, max)) {
                /* errno may still hold this connect's EINPROGRESS. */
                errno = EACCES;
                goto error;
            }
        }

        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "New session on %s; open files fail until reopened",
                       s->server_name_printable);
        afp_server_next_session_generation(s);
        forget_unclosed_forks(s);

        for (i = 0; i < s->num_volumes; i++) {
            v = &s->volumes[i];
            forget_open_forks(v);
            /* Desktop references belong to the old AFP session. */
            v->dtrefnum = 0;

            /* A volume an unmount is detaching stays closed; the reopen leaves
             * an unmount's mount state, and past a failed open none opens. */
            if (ret == 0
                    && __atomic_load_n(&v->attached, __ATOMIC_ACQUIRE)
                    == AFP_VOLUME_ATTACHED
                    && open_volume(v, v->server, mesg, l, max)) {
                *l += snprintf(mesg + *l, max - *l,
                               "Could not mount %s\n",
                               v->volume_name_printable);
                ret = 1;
            }
        }

        /* Unless every volume opened, no token is taken and the next reconnect
         * starts anew; afpd keeps a dropped session, so the logout ends it. */
        if (ret == 0) {
            afp_server_take_token(s);
        } else {
            afp_logout(s);
            errno = EIO;
        }
    }

    if (ret != 0) {
        goto error;
    }

    /* After the last session open's quantum, before the clear an ask's slot
     * test loads: no ask of the old connection reaches this one. */
    rings_close_every(s, closed);
    rings_queue_closed(s, closed);
    /* A removal, or a disconnect, while the reconnect ran took the
     * descriptor or changed the state under the list lock; the reconnect
     * then fails. */
    pthread_mutex_lock(&server_list_mutex);

    if (__atomic_load_n(&s->fd, __ATOMIC_ACQUIRE) < 0
            || s->connect_state != SERVER_STATE_CONNECTING) {
        pthread_mutex_unlock(&server_list_mutex);
        *l += snprintf(mesg + *l, max - *l,
                       "Connection to %s ended while resuming\n",
                       s->server_name_printable);
        errno = ECONNRESET;
        goto error;
    }

    __atomic_store_n(&s->connect_state, SERVER_STATE_CONNECTED,
                     __ATOMIC_RELEASE);
    pthread_mutex_unlock(&server_list_mutex);
    /* A connected connection's tickles change the loop's timeout. */
    signal_main_thread();
    /* Before the outcome's hand-over: a reopen it lets go meets no kept
     * close's deny mode. */
    afpc_point(AFPC_POINT_RECONNECT_CLOSES, s);
    close_unclosed_forks(s);
    notified = 2;
    __atomic_compare_exchange_n(&s->shutdown_gate, &notified, 0, 0,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    afpc_point(AFPC_POINT_RECONNECT_CLOSED, s);
    return HELD_CONNECTED;
error:
    loop_disconnect(s);
    return HELD_FAILED;
}

/*!
 * @brief Connect a disconnected server again, log in and reopen its volumes
 *
 * An ending session, or one whose login's password is wiped, is refused, and
 * a connection found up is left as it is.
 *
 * @param[in,out] s     the server
 * @param[out]    mesg  receives the reason for a failure
 * @param[in,out] l     bytes of mesg in use
 * @param[in]     max   capacity of mesg
 * @returns 0 once connected or found up, AFP_RECONNECT_ELSEWHERE beside
 *          another's, AFP_RECONNECT_ENDING for an ending session, else 1
 */
int afp_server_reconnect(struct afp_server * s, char *mesg,
                         unsigned int *l, unsigned int max)
{
    enum held_end end;

    if (!afp_server_reconnect_try_begin(s)) {
        return AFP_RECONNECT_ELSEWHERE;
    }

    end = reconnect_held(s, mesg, l, max);
    end_reconnect(s, end == HELD_CONNECTED ? AFP_OUTCOME_CONNECTED
                  : end == HELD_FAILED ? AFP_OUTCOME_FAILED
                  : AFP_OUTCOME_AGAIN);
    return end == HELD_FAILED ? 1 : end == HELD_REFUSED ? AFP_RECONNECT_ENDING
           : 0;
}

/*!
 * @brief Test whether a server's session holds a fork open or a close kept
 *
 * @param[in] s  the server
 * @returns 1 when it holds either, 0 otherwise
 */
static int holds_forks(struct afp_server *s)
{
    int held = 0;

    for (int i = 0; !held && i < s->num_volumes; i++) {
        struct afp_volume *v = &s->volumes[i];
        pthread_mutex_lock(&v->open_forks_mutex);
        held = v->open_forks != NULL;
        pthread_mutex_unlock(&v->open_forks_mutex);
    }

    if (!held) {
        pthread_mutex_lock(&s->unclosed_forks_mutex);
        held = s->num_unclosed_forks > 0;
        pthread_mutex_unlock(&s->unclosed_forks_mutex);
    }

    return held;
}

/*!
 * @brief Reconnect a server whose connection dropped, unless it is suspended
 *
 * @param[in,out] s           the server
 * @param[in]     forks_only  1 to reconnect only a session that holds forks
 * @returns 0, or -1 after a WARNING line for a server it cannot reach
 */
static int connect_dropped(struct afp_server *s, int forks_only)
{
    char mesg[MAX_ERROR_LEN];

    for (int again = 0; ; again = 1) {
        unsigned int l = 0;
        int rc;

        if (afp_server_is_suspended(s)) {
            return 0;
        }

        (void) afp_server_await_reconnect(s, AFP_AWAIT_BESIDE_RECONNECT);

        /* A resume whose reconnect failed has left its session asleep. */
        if (afp_server_is_suspended(s)
                || __atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
                != SERVER_STATE_DISCONNECTED
                || (forks_only && !holds_forks(s))) {
            return 0;
        }

        memset(mesg, 0, sizeof(mesg));
        rc = afp_server_reconnect(s, mesg, &l, sizeof(mesg));

        if (rc == 0) {
            return 0;
        }

        if (again || rc != AFP_RECONNECT_ELSEWHERE) {
            break;
        }
    }

    /* The reconnect that refused this one may have ended, connected. */
    if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED) {
        return 0;
    }

    if (mesg[0] != '\0') {
        log_for_client(NULL, AFPFSD, LOG_WARNING, "%s", mesg);
    } else {
        log_for_client(NULL, AFPFSD, LOG_WARNING, "Could not reconnect to %s",
                       s->server_name_printable);
    }

    return -1;
}

/*!
 * @brief Make a session end's first steps: its reconnect, its mark, then each
 *        volume marked detaching
 *
 * Beside a suspend's mark a refusable end fails, and another waits for the
 * suspend's end. The caller holds no lock, and detaches every volume marked.
 *
 * @param[in,out] s          the server
 * @param[in]     refusable  1 for an end a suspend under way refuses
 * @returns AFP_END_TOOK, AFP_END_BESIDE for another setter's mark, or
 *          AFP_END_REFUSED, with nothing marked
 */
int afp_server_prepare_end(struct afp_server *s, int refusable)
{
    unsigned char found = afpc_dsi_ending_name(s);
    int took;

    for (;;) {
        if (found == DSI_ENDING_SUSPEND) {
            if (refusable) {
                return AFP_END_REFUSED;
            }

            afpc_dsi_await_suspend_clear(s);
        }

        (void) connect_dropped(s, 1);
        afpc_point(AFPC_POINT_UNMOUNT_TAKE, s);
        took = afpc_dsi_take_ending(s, DSI_ENDING_UNMOUNT, &found);

        if (took || found != DSI_ENDING_SUSPEND) {
            break;
        }

        if (refusable) {
            return AFP_END_REFUSED;
        }
    }

    afpc_point(AFPC_POINT_UNMOUNT_TOOK, s);

    for (int i = 0; i < s->num_volumes; i++) {
        unsigned char attached = AFP_VOLUME_ATTACHED;
        __atomic_compare_exchange_n(&s->volumes[i].attached, &attached,
                                    AFP_VOLUME_DETACHING, 0, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE);
    }

    (void) afp_server_await_reconnect(s, AFP_AWAIT_BESIDE_RECONNECT);
    return took ? AFP_END_TOOK : AFP_END_BESIDE;
}

/*!
 * @brief Suspend a server's session
 *
 * Under the ending mark every write goes through and the open files' bytes
 * land before FPZzzzz; the sleeping flag then keeps the session to resume.
 *
 * @param[in,out] s  the server
 * @returns 0, -EIO where written bytes could not be sent, or -1: another mark
 *          or asleep, a server out of reach, FPZzzzz refused or unanswered
 */
int afp_server_suspend(struct afp_server *s)
{
    unsigned char found;
    int failed;

    if (connect_dropped(s, 0) != 0) {
        return -1;
    }

    afpc_point(AFPC_POINT_SUSPEND_TAKE, s);

    if (!afpc_dsi_take_ending(s, DSI_ENDING_SUSPEND, &found)) {
        return -1;
    }

    (void) afp_server_await_reconnect(s, AFP_AWAIT_BESIDE_RECONNECT);

    if (drain_volumes(s, NULL, &failed) > 0) {
        clear_mark(s, DSI_ENDING_SUSPEND);
        return -EIO;
    }

    if (afp_zzzzz(s)) {
        clear_mark(s, DSI_ENDING_SUSPEND);
        return -1;
    }

    afpc_dsi_end_suspend(s);
    afpc_point(AFPC_POINT_SUSPEND_ASLEEP, s);
    loop_disconnect(s);
    return 0;
}

/*!
 * @brief Land what a server's open files hold before the daemon exits
 *
 * After the unmounts and any suspend, the exit's name refuses later reconnects
 * and gives the drain 120 s; held bytes reconnect a dropped connection first.
 *
 * @param[in,out] s  the server, held
 * @returns 0, or -EIO where a fork was left holding bytes or found failed
 */
int afp_server_exit_drain(struct afp_server *s)
{
    int failed;
    int held;
    afp_server_await_unmounts(s);
    afpc_dsi_await_suspend_clear(s);

    if (rings_behind_taken(s) > 0) {
        (void) connect_dropped(s, 0);
    }

    afpc_point(AFPC_POINT_EXIT_STORE, s);
    afpc_dsi_store_exit(s);
    afpc_point(AFPC_POINT_EXIT_STORED, s);
    held = drain_volumes(s, "written bytes not sent before the exit", &failed);

    if (held + failed > 0) {
        __atomic_store_n(&bytes_lost, 1, __ATOMIC_RELEASE);
        return -EIO;
    }

    return 0;
}

/*!
 * @brief Take a server's shutdown notice: every later write goes through, and
 *        what the open files hold lands
 *
 * Called by the attention's thread; a reconnect turns the gate and its
 * connected end clears it.
 *
 * @param[in,out] s  the server
 */
void afp_server_shutdown_notice(struct afp_server *s)
{
    int failed;
    __atomic_store_n(&s->shutdown_gate, 1, __ATOMIC_RELEASE);
    afpc_point(AFPC_POINT_NOTICE_DRAIN, s);
    (void) drain_volumes(s, NULL, &failed);
}

/*!
 * @brief Resume a suspended server's session with a reconnect
 *
 * The sleeping flag is taken under the reconnect, and stored back there
 * wherever the reconnect does not connect, so a send meets it first.
 *
 * @param[in,out] s     the server
 * @param[out]    mesg  receives the reason for a failure
 * @param[in,out] l     bytes of mesg in use
 * @param[in]     max   capacity of mesg
 * @returns 0 once resumed, -1 for a server that is not suspended, 1 where the
 *          session stays suspended
 */
int afp_server_resume(struct afp_server *s, char *mesg, unsigned int *l,
                      unsigned int max)
{
    enum held_end end;

    if (!afp_server_is_suspended(s)) {
        return -1;
    }

    afpc_point(AFPC_POINT_RESUME_READ, s);

    /* Only another resume wins it while the session sleeps. */
    if (!afp_server_reconnect_try_begin(s)) {
        return -1;
    }

    afpc_point(AFPC_POINT_RESUME_BEGUN, s);

    if (!afpc_dsi_take_suspended(s)) {
        end_reconnect(s, AFP_OUTCOME_AGAIN);
        return -1;
    }

    end = reconnect_held(s, mesg, l, max);

    if (end != HELD_CONNECTED) {
        afpc_dsi_store_suspended(s);
    }

    end_reconnect(s, end == HELD_CONNECTED ? AFP_OUTCOME_CONNECTED
                  : AFP_OUTCOME_AGAIN);
    return end == HELD_CONNECTED ? 0 : 1;
}

/*!
 * @brief Restart a disconnected server's session at an address, with a
 *        password
 *
 * The reconnect stays this thread's from the address's swap to the
 * password's wipe, so no other thread's reconnect reads either while they
 * change, or logs in with a password the wipe then clears.
 *
 * @param[in,out] s         the server
 * @param[in]     address   the address list, which the server owns from then
 *                          on, or which is freed
 * @param[in]     password  the password the login sends
 * @param[out]    mesg      receives the reason for a failure
 * @param[in,out] l         bytes of mesg in use
 * @param[in]     max       capacity of mesg
 * @returns 0 once connected or found up, else -1, errno EINVAL (no server),
 *          ECONNRESET, ECONNABORTED (an ending session) or the reconnect's
 */
int afp_server_restart(struct afp_server *s, struct addrinfo *address,
                       const char *password, char *mesg, unsigned int *l,
                       unsigned int max)
{
    enum held_end end;

    if (!s) {
        if (address) {
            freeaddrinfo(address);
        }

        errno = EINVAL;
        return -1;
    }

    if (!afp_server_reconnect_try_begin(s)) {
        freeaddrinfo(address);
        errno = ECONNRESET;
        return -1;
    }

    /* Another thread's reconnect connected since the caller read it down:
     * the live connection keeps its address. */
    if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED) {
        freeaddrinfo(address);
        end_reconnect(s, AFP_OUTCOME_AGAIN);
        return 0;
    }

    afp_server_replace_address(s, address);
    strlcpy(s->password, password, sizeof(s->password));
    afpc_point(AFPC_POINT_RESTART_PASSWORD, s);
    errno = 0;
    end = reconnect_held(s, mesg, l, max);
    explicit_bzero(s->password, sizeof(s->password));
    end_reconnect(s, end == HELD_CONNECTED ? AFP_OUTCOME_CONNECTED
                  : end == HELD_FAILED ? AFP_OUTCOME_FAILED
                  : AFP_OUTCOME_AGAIN);
    return end == HELD_CONNECTED || end == HELD_FOUND_UP ? 0 : -1;
}


/*!
 * @brief Connect a server's session socket to the first address that answers
 *
 * The standing connection ends first, failing its requests with EIO. The next
 * generation restarts the request IDs where the server keeps no replay cache.
 *
 * @param[in,out] server  server to connect
 * @param[in]     full    1 to read the server's status first, 0 not
 * @returns 0, or a negative errno, which errno holds too: the connect's when
 *          no address connects, -ENOENT for a server removed meanwhile,
 *          -EMFILE for a descriptor past the loop's select() set, or the
 *          status read's, -ETIMEDOUT when it timed out
 */
int afp_server_connect(struct afp_server *server, int full)
{
    struct addrinfo *address;
    struct afp_server_status status;
    struct timeval t1, t2;
    int error = EINVAL;
    int fd = -1;
    unsigned int connection_generation;
    loop_disconnect(server);
    connection_generation = afpc_dsi_next_generation(server);
    afpc_point(AFPC_POINT_CONNECT_GENERATION, server);
    log_for_client(NULL, AFPFSD, LOG_INFO,
                   "Connection generation now %u", connection_generation);

    for (address = server->address; address; address = address->ai_next) {
        char text[INET6_ADDRSTRLEN];
        int session;
        int rc;
        address_text(address, text);
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Attempting connection to %s ...", text);
        fd = open_connection(address);

        if (fd < 0) {
            error = errno;
            continue;
        }

        if (await_connection(fd, AFP_CONNECT_WAIT) < 0) {
            error = errno;
            close(fd);
            fd = -1;
            continue;
        }

        if (!full) {
            break;
        }

        /* The session's connection is made while the status is read. */
        session = open_connection(address);
        gettimeofday(&t1, NULL);
        rc = afpc_dsi_getstatus(fd, &status);
        gettimeofday(&t2, NULL);
        close(fd);

        if (rc == 0 && (session < 0
                        || await_connection(session, AFP_CONNECT_WAIT) < 0)) {
            rc = -errno;
        }

        /* afpd counts a status's process against its cap until the status
         * closes, and answers unasked a connection the cap refuses. */
        if (rc == 0 && answered_unasked(session)) {
            close(session);
            session = open_connection(address);

            if (session < 0
                    || await_connection(session, AFP_CONNECT_WAIT) < 0) {
                rc = -errno;
            }
        }

        if (rc != 0) {
            if (session >= 0) {
                close(session);
            }

            errno = -rc;
            return rc;
        }

        fd = session;
        afp_server_adopt_status(server, &status);

        if ((t2.tv_sec - t1.tv_sec) > 0) {
            server->tx_delay = (t2.tv_sec - t1.tv_sec) * 1000;
        } else {
            server->tx_delay = (t2.tv_usec - t1.tv_usec) / 1000;
        }

        break;
    }

    if (fd < 0) {
        errno = error;
        return -error;
    }

    if (fd >= FD_SETSIZE) {
        close(fd);
        errno = EMFILE;
        return -EMFILE;
    }

    server->exit_flag = 0;
    /* A server removed while this connect ran stays removed: its state,
     * its list entry and its published descriptor change under the list
     * lock. */
    pthread_mutex_lock(&server_list_mutex);

    if (server->connect_state == SERVER_STATE_DESTROYED) {
        pthread_mutex_unlock(&server_list_mutex);
        close(fd);
        errno = ENOENT;
        return -ENOENT;
    }

    __atomic_store_n(&server->fd, fd, __ATOMIC_RELEASE);
    __atomic_store_n(&server->connect_state, SERVER_STATE_CONNECTING,
                     __ATOMIC_RELEASE);
    server->used_address = address;
    int found = 0;

    for (struct afp_server *s = server_base; s; s = s->next) {
        if (s == server) {
            found = 1;
            break;
        }
    }

    if (!found) {
        server->next = server_base;
        server_base = server;
    }

    add_fd_and_signal(fd);
    pthread_mutex_unlock(&server_list_mutex);
    return 0;
}

/*!
 * @brief Open a DSI session, once more on a fresh connection when refused
 *
 * A session refused while a status's process still counts against afpd's cap
 * opens once that process ends; another address may be another server. The
 * fresh connection reads the address list, which only a reconnect's owner
 * replaces, so it owns the server's reconnect too.
 *
 * @param[in,out] server  the server, connected
 * @returns afpc_dsi_opensession()'s result, or -EPROTO for a fresh connection
 *          at another address
 */
int afp_server_open_session(struct afp_server *server)
{
    const struct addrinfo *address = server->used_address;
    int owner = afp_server_reconnects_here(server);
    int rc = afpc_dsi_opensession(server);

    if (rc == 0 || rc == ETIMEDOUT
            || (!owner && !afp_server_reconnect_try_begin(server))) {
        return rc;
    }

    if (afp_server_connect(server, 0) == 0) {
        rc = -EPROTO;

        if (server->used_address == address) {
            rc = afpc_dsi_opensession(server);
        }
    }

    if (!owner) {
        end_reconnect(server, rc == 0 ? AFP_OUTCOME_CONNECTED
                      : AFP_OUTCOME_FAILED);
    }

    return rc;
}

/*!
 * @brief The highest AFP version both sides speak, at most the one asked for
 *
 * @param[in] versions   the server's version numbers, ending at a 0
 * @param[in] requested  the version asked for, or 0 for any
 * @returns the version, or NULL for none in common
 */
struct afp_versions *pick_version(unsigned char *versions,
                                  unsigned char requested)
{
    /* Pick the highest mutually supported AFP version, bounded by the
       requested version when one was supplied. */
    int i;
    char version_num = 0;
    struct afp_versions * p;

    if (requested) {
        requested = min(requested, AFP_MAX_SUPPORTED_VERSION);
    }

    i = 0;

    while (i < SERVER_MAX_VERSIONS) {
        if (!versions[i]) {
            break;
        }

        if (!requested || versions[i] <= requested) {
            version_num = max(version_num, versions[i]);
        }

        i++;
    }

    for (p = afp_versions; p->av_name; p++) {
        if (p->av_number == version_num) {
            return p;
        }
    }

    return NULL;
}

/*!
 * @brief The highest UAM both masks hold
 *
 * @param[in] uam2  one mask
 * @param[in] uam1  the other
 * @returns the UAM's bit, or -1 for none
 */
int pick_uam(unsigned int uam2, unsigned int uam1)
{
    int i;

    for (i = 15; i >= 0; i--) {
        if (((1 << i)) & (uam2 & uam1)) {
            return (1 << i);
        }
    }

    return -1;
}

/*!
 * @brief Write a server's volume names, comma-separated
 *
 * The names stop where the buffer ends, the last of them cut short there.
 *
 * @param[in]  server  the server
 * @param[out] names   receives the names and a NUL
 * @param[in]  max     capacity of names, 1 or more
 * @returns the bytes the names take in names
 */
int afp_list_volnames(struct afp_server * server, char *names, int max)
{
    int len = 0;
    names[0] = '\0';

    for (int i = 0; i < server->num_volumes && len < max - 1; i++) {
        int n = snprintf(names + len, (size_t)(max - len), "%s%s",
                         i > 0 ? ", " : "",
                         server->volumes[i].volume_name_printable);

        if (n < 0) {
            break;
        }

        /* snprintf() counts the bytes of the whole name. */
        len += n < max - len ? n : max - len - 1;
    }

    return len;
}
