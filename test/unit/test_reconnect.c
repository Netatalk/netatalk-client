/*
 * test_reconnect.c: a session whose connection drops, or whose socket takes
 * no more, against the listening fake server
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of a session whose connection drops, or whose socket
 *        takes no more, against the listening fake server
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/afp_replies.h"
#include "lib/client.h"
#include "lib/dsi_protocol.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/midlevel.h"
#include "lib/uam_registry.h"
#include "tap.h"

#define FAKE_FLAGS (kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName)

struct write_in_thread {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    int result;
};

struct params_in_thread {
    struct afp_server *server;
    int result;
    int started;    /*!< set once suspend_once() is at its call */
};

struct read_in_thread {
    struct afp_volume *volume;
    struct afp_file_info *fp;
    off_t offset;
    int result;
};

struct copy_in_thread {
    struct afp_volume *volume;
    struct afp_file_info *in;
    struct afp_file_info *out;
};

/* The log lines of each kind the cases check. */
static int frames_not_taken;
static int sends_ended;
static int stray_replies;

/*!
 * @brief Swallow a log line, counting the kinds the cases check
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   the line
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;

    if (strstr(message, "dsi_send: no room on fd=") != NULL) {
        __atomic_add_fetch(&frames_not_taken, 1, __ATOMIC_RELEASE);
    }

    if (strstr(message, "ending the connection") != NULL) {
        __atomic_add_fetch(&sends_ended, 1, __ATOMIC_RELEASE);
    }

    if (strstr(message, "no idea what this is a reply to") != NULL) {
        __atomic_add_fetch(&stray_replies, 1, __ATOMIC_RELEASE);
    }
}

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief Sleep for a number of milliseconds
 *
 * @param[in] ms  milliseconds to sleep
 */
static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/*!
 * @brief Connect to a listening fake server and exchange one DSI request
 *
 * @param[in] fake     the fake server
 * @param[in] command  DSI_DSIGetStatus or DSI_DSIOpenSession
 * @returns the connection once the whole reply has come, or -1
 */
static int dsi_exchange(const struct afp_fake_server *fake, uint8_t command)
{
    struct dsi_header header;
    char body[1024];
    uint32_t length;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct pollfd pfd = { fd, POLLIN, 0 };
    int answered;
    memset(&header, 0, sizeof(header));
    header.flags = DSI_REQUEST;
    header.command = command;
    header.requestid = htons(1);
    answered = fd >= 0
               && connect(fd, (const struct sockaddr *) &fake->listen_addr,
                          sizeof(fake->listen_addr)) == 0
               && send(fd, &header, sizeof(header), 0)
               == (ssize_t) sizeof(header)
               && poll(&pfd, 1, 5000) == 1
               && recv(fd, &header, sizeof(header), MSG_WAITALL)
               == (ssize_t) sizeof(header);
    length = answered ? ntohl(header.length) : 0;

    if (answered && length <= sizeof(body)
            && recv(fd, body, length, MSG_WAITALL) == (ssize_t) length) {
        return fd;
    }

    if (fd >= 0) {
        close(fd);
    }

    return -1;
}

/*!
 * @brief Wait up to a second for the fake server to receive a logout
 *
 * @param[in] fake  a listening fake server
 * @returns the logouts it received
 */
static unsigned int wait_for_logout(struct afp_fake_server *fake)
{
    for (int i = 0; i < 100 && afp_fake_server_count(fake, afpLogout) == 0;
            i++) {
        sleep_ms(10);
    }

    return afp_fake_server_count(fake, afpLogout);
}

/*!
 * @brief Count the requests on a server's queue
 *
 * @param[in] server  the server
 * @returns the count
 */
static uint64_t queued(struct afp_server *server)
{
    uint64_t pending;
    pthread_mutex_lock(&server->request_queue_mutex);
    pending = server->stats.requests_pending;
    pthread_mutex_unlock(&server->request_queue_mutex);
    return pending;
}

/*!
 * @brief Wait up to a second for a request to join a server's queue
 *
 * @param[in] server  the server
 * @returns the requests queued
 */
static uint64_t wait_for_queued(struct afp_server *server)
{
    uint64_t pending = 0;

    for (int i = 0; i < 100 && pending == 0; i++) {
        pending = queued(server);

        if (pending == 0) {
            sleep_ms(10);
        }
    }

    return pending;
}

/*!
 * @brief Write 16 bytes through the file of a write_in_thread, once
 *
 * @param[in,out] arg  the write_in_thread, which receives the result
 * @returns NULL
 */
static void *write_once(void *arg)
{
    struct write_in_thread *w = arg;
    char data[16] = "";
    size_t written = 0;
    w->result = ll_write(w->volume, data, sizeof(data), 0, 0, w->fp,
                         &written);
    return NULL;
}

/*!
 * @brief Write 16 bytes through the mount's write of a write_in_thread, once
 *
 * @param[in,out] arg  the write_in_thread, which receives the result
 * @returns NULL
 */
static void *write_behind_once(void *arg)
{
    struct write_in_thread *w = arg;
    char data[16] = "";
    w->result = ml_write(w->volume, data, sizeof(data), 0, 0, w->fp);
    return NULL;
}

/*!
 * @brief Write a quantum through the mount's write of a write_in_thread, once
 *
 * @param[in,out] arg  the write_in_thread, which receives the result
 * @returns NULL
 */
static void *write_quantum_once(void *arg)
{
    static char quantum[65536];
    struct write_in_thread *w = arg;
    w->result = ml_write(w->volume, quantum, w->volume->server->quantum, 0,
                         0, w->fp);
    return NULL;
}

/*!
 * @brief Read 32 KiB at the offset of a read_in_thread, once
 *
 * @param[in,out] arg  the read_in_thread, which receives the result
 * @returns NULL
 */
static void *read_once(void *arg)
{
    static char bytes[32768];
    struct read_in_thread *r = arg;
    int eof = 0;
    r->result = ml_read(r->volume, bytes, sizeof(bytes), r->offset, r->fp,
                        &eof);
    return NULL;
}

/*!
 * @brief Wait up to 3 s for the log to tell of more replies to no request
 *
 * @param[in] seen  the count of them it had told of
 * @returns 1 once it has, 0 otherwise
 */
static int stray_reply_after(int seen)
{
    for (int i = 0; i < 300; i++) {
        if (__atomic_load_n(&stray_replies, __ATOMIC_ACQUIRE) > seen) {
            return 1;
        }

        sleep_ms(10);
    }

    return 0;
}

/*!
 * @brief Wait up to 5 s for a thread to be in a frame's write
 *
 * A sender holds the send lock from its frame's first byte to its last.
 *
 * @param[in,out] server  the server
 * @returns 1 once one is, 0 otherwise
 */
static int wait_for_a_frame(struct afp_server *server)
{
    for (int i = 0; i < 1000; i++) {
        if (pthread_mutex_trylock(&server->send_mutex) != 0) {
            return 1;
        }

        pthread_mutex_unlock(&server->send_mutex);
        sleep_ms(5);
    }

    return 0;
}

/*!
 * @brief Set a server's default wait once a writer's frame is being written
 *
 * The writer read the wait before it queued its request: the queue's lock,
 * taken here after it, puts the store behind that read.
 *
 * @param[in,out] server   the server
 * @param[in]     seconds  the wait
 * @returns 1, or 0 when no frame is being written or no request is queued
 */
static int set_wait_behind_a_frame(struct afp_server *server, int seconds)
{
    if (!wait_for_a_frame(server) || wait_for_queued(server) == 0) {
        return 0;
    }

    server->dsi_default_timeout = seconds;
    return 1;
}

/*!
 * @brief Ask for the server parameters of a params_in_thread, once
 *
 * @param[in,out] arg  the params_in_thread, which receives the result
 * @returns NULL
 */
static void *params_once(void *arg)
{
    struct params_in_thread *p = arg;
    p->result = afp_getsrvrparms(p->server);
    return NULL;
}

/*!
 * @brief Suspend the server of a params_in_thread, once
 *
 * @param[in,out] arg  the params_in_thread, which receives the result
 * @returns NULL
 */
static void *suspend_once(void *arg)
{
    struct params_in_thread *p = arg;
    __atomic_store_n(&p->started, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&p->result, afp_server_suspend(p->server),
                     __ATOMIC_RELEASE);
    return NULL;
}

/*!
 * @brief Resume the server of a params_in_thread, once
 *
 * @param[in,out] arg  the params_in_thread, which receives the result
 * @returns NULL
 */
static void *resume_once(void *arg)
{
    struct params_in_thread *p = arg;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    p->result = afp_server_resume(p->server, mesg, &len, sizeof(mesg));
    return NULL;
}

/*!
 * @brief Copy the first MiB of a copy_in_thread's source, once
 *
 * @param[in] arg  the copy_in_thread
 * @returns NULL
 */
static void *copy_once(void *arg)
{
    const struct copy_in_thread *c = arg;
    (void) ml_copy_range_within(c->volume, c->in, 0, c->out, 0, 1U << 20,
                                SIZE_MAX);
    return NULL;
}

/*!
 * @brief Connect to the fake server as a guest and open a file on its volume
 *
 * @param[in]  fake    a listening fake server
 * @param[out] volume  the attached volume
 * @param[out] fp      the open file
 * @returns the connected server
 */
static struct afp_server *open_session(struct afp_fake_server *fake,
                                       struct afp_volume **volume,
                                       struct afp_file_info **fp)
{
    struct afp_connection_request request;
    struct afp_server *server;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    /* A stall's note tells of its own session. */
    test_tap_note[0] = '\0';
    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake->listen_addr.sin_port);
    request.uam_mask = UAM_NOUSERAUTHENT;
    server = afp_server_full_connect(NULL, &request);
    CHECK(server != NULL);
    /* The cases' requests wait by their own waits. */
    server->reply_wait = 0;
    *volume = find_volume_by_name(server, "vol");
    CHECK(*volume != NULL);
    CHECK(afp_connect_volume(*volume, server, mesg, &len, sizeof(mesg))
          == 0);
    CHECK(ml_open(*volume, "/file", O_RDWR, fp) == 0);
    CHECK((*fp)->forkid == AFP_FAKE_SERVER_FORK);
    return server;
}

/*!
 * @brief Count the connections a listening fake server has accepted
 *
 * @param[in,out] fake  the fake server
 * @returns the count
 */
static unsigned int connections(struct afp_fake_server *fake)
{
    unsigned int accepted;
    pthread_mutex_lock(&fake->lock);
    accepted = fake->accepted;
    pthread_mutex_unlock(&fake->lock);
    return accepted;
}

/*!
 * @brief Wait until the loop has ended a server's connection
 *
 * The loop signals request_queue_cond once it has set the state.
 *
 * @param[in,out] server  the server
 * @returns 1 once the server is disconnected, 0 when the loop did not end the
 *          connection within AFP_FAKE_SERVER_DEAD_WAIT seconds
 */
static int wait_disconnected(struct afp_server *server)
{
    struct timespec deadline;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&server->request_queue_mutex);

    while (__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED && waited == 0) {
        waited = pthread_cond_timedwait(&server->request_queue_cond,
                                        &server->request_queue_mutex,
                                        &deadline);
    }

    pthread_mutex_unlock(&server->request_queue_mutex);
    return __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
           == SERVER_STATE_DISCONNECTED;
}

/*!
 * @brief End the connection from the server, and wait for the loop to see it
 *
 * @param[in,out] fake    the fake server
 * @param[in]     server  the connected server
 */
static void drop_session(struct afp_fake_server *fake,
                         struct afp_server *server)
{
    const int fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    ssize_t end;
    char byte;
    int why;
    afp_fake_server_drop(fake);

    if (!wait_disconnected(server)) {
        end = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        why = errno;
        snprintf(test_tap_note, sizeof(test_tap_note),
                 "the client's socket: %s; %u connections accepted",
                 end == 0 ? "the server's end has come"
                 : end > 0 ? "bytes wait" : strerror(why), connections(fake));
    }

    CHECK(server->connect_state == SERVER_STATE_DISCONNECTED);
}

/*!
 * @brief Set whether a listening fake server refuses new sessions as busy
 *
 * @param[in,out] fake  the fake server
 * @param[in]     busy  AFP_FAKE_SERVER_BUSY_ALWAYS, or 0
 */
static void set_busy(struct afp_fake_server *fake, uint8_t busy)
{
    pthread_mutex_lock(&fake->lock);
    __atomic_store_n(&fake->busy, busy, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&fake->lock);
}

/*!
 * @brief Count the sessions a listening fake server has refused as busy
 *
 * @param[in,out] fake  the fake server
 * @returns the count
 */
static unsigned int refusals(struct afp_fake_server *fake)
{
    unsigned int refused;
    pthread_mutex_lock(&fake->lock);
    refused = fake->refused;
    pthread_mutex_unlock(&fake->lock);
    return refused;
}

/*!
 * @brief Stall the fake server, and note the stall's time and urgent byte
 *
 * The counts of frames not taken and of sends ended start at 0 after it.
 *
 * @param[in,out] fake    the fake server, which listens
 * @param[in,out] server  the session's server
 * @returns what afp_fake_server_stall() returns
 */
static int stall(struct afp_fake_server *fake, struct afp_server *server)
{
    int rc;
    fake->hold = afpGetSrvrParms;
    rc = afp_fake_server_stall(fake, server);
    __atomic_store_n(&frames_not_taken, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&sends_ended, 0, __ATOMIC_RELEASE);
    snprintf(test_tap_note, sizeof(test_tap_note),
             "the stall took %u ms, its urgent byte %s", fake->stall_ms,
             fake->stall_urged ? "sent" : "refused");
    return rc;
}

/*!
 * @brief Close a file and the session, and stop the fake server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the connected server, which is removed
 * @param[in,out] volume  the file's volume
 * @param[in,out] fp      the open file, which is freed
 */
static void close_session(struct afp_fake_server *fake,
                          struct afp_server *server,
                          struct afp_volume *volume, struct afp_file_info *fp)
{
    ml_close(volume, fp);
    free(fp);
    afp_logout(server, 1);
    afp_server_remove(server);
    afp_fake_server_stop_listening(fake);
}

/*!
 * @brief Check sessions whose connection drops or whose socket takes no more
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *again;
    char data[16] = "";
    size_t written;
    test_tap_init(argc, argv);
    /* A write to a server end that has gone must fail, not end the test. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    CHECK(init_uams() == 0);
    CHECK(afp_main_quick_startup(NULL) == 0);
    {
        /* Netatalk continues the lost session with the first login's token:
         * the write in hand keeps its fork, and nothing is opened again. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(server->token.length == sizeof(AFP_FAKE_SERVER_TOKEN) - 1);
        /* The desktop reference the session opened stays its own too. */
        volume->dtrefnum = 1;
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(written == sizeof(data));
        CHECK(fp->forkid == AFP_FAKE_SERVER_FORK);
        CHECK(volume->dtrefnum == 1);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);
        CHECK(afp_fake_server_count(&fake, afpGetSessionToken) == 1);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 1);
        CHECK(afp_fake_server_count(&fake, afpOpenFork) == 1);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);

        /* The connect restarted the request IDs below the one the write took
         * before it; the requests after pass that one. */
        for (int i = 0; i < 16; i++) {
            CHECK(afp_getsrvrparms(server) == 0);
        }

        close_session(&fake, server, volume, fp);
        CHECK(fake.repeated_ids == 0);
    }
    {
        /* With afpd's replay cache, request IDs run on across the reconnect,
         * as the cache would answer a repeated one with its old reply. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.replay_cache = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(server->supports_replay_cache);
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);

        for (int i = 0; i < 16; i++) {
            CHECK(afp_getsrvrparms(server) == 0);
        }

        close_session(&fake, server, volume, fp);
        CHECK(fake.repeated_ids == 0);
    }
    {
        /* A session whose open names no replay cache has none, whatever
         * the session before it had. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.replay_cache = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(server->supports_replay_cache
              && server->replay_cache_size == 128);
        fake.replay_cache = 0;
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(!server->supports_replay_cache
              && server->replay_cache_size == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A reconnect cut off before its continue is answered fails, keeping
         * the token and fork for the next; a write meanwhile fails at once. */
        struct write_in_thread w;
        pthread_t writer;
        struct timespec start;
        struct timespec end;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        w.volume = volume;
        w.fp = fp;
        CHECK(pthread_create(&writer, NULL, write_once, &w) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        clock_gettime(CLOCK_MONOTONIC, &start);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        clock_gettime(CLOCK_MONOTONIC, &end);
        CHECK(end.tv_sec - start.tv_sec < 2);
        afp_fake_server_drop(&fake);
        afp_fake_server_release(&fake);
        pthread_join(writer, NULL);
        CHECK(w.result == -EIO);
        CHECK(fp->forkid == AFP_FAKE_SERVER_FORK);
        CHECK(server->token.length == sizeof(AFP_FAKE_SERVER_TOKEN) - 1);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 1);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A refused token starts a new session on a connection of its own:
         * the old file's writes fail with EIO unsent, and a new open works. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpDisconnectOldSession;
        fake.refusal = kFPMiscErr;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->dtrefnum = 1;
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(fp->forkid == 0);
        CHECK(volume->dtrefnum == 0);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
        CHECK(afp_fake_server_count(&fake, afpGetSessionToken) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 2);
        CHECK(volume->open_forks == NULL);
        CHECK(volume->writable_forks == 0);
        CHECK(ml_open(volume, "/file", O_RDWR, &again) == 0);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, again, &written) == 0);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        CHECK(ml_close(volume, again) == 0);
        free(again);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A detach after a drop leaves the desktop reference unclosed, as
         * its close would reconnect to send it. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        free(fp);
        volume->dtrefnum = 1;
        afp_server_hold(server);
        drop_session(&fake, server);
        CHECK(afp_detach_volume(volume) == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseDT) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(volume->dtrefnum == 0);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* Without kSupportsReconnect, a server other than Netatalk is asked
         * for no token, and its reconnect never asks to continue. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.machine_type = "TimeCapsule8,119";
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(server->token.length == 0);
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(afp_fake_server_count(&fake, afpGetSessionToken) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 0);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A new session whose volume does not open logs out and takes no
         * token, so the next reconnect starts another and opens the volume. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        /* The server refuses a token it did not give. */
        server->token.data[0] ^= 1;
        fake.refuse = afpOpenVol;
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(server->token.length == 0);
        CHECK(wait_for_logout(&fake) == 1);
        fake.refuse = 0;
        CHECK(afp_getsrvrparms(server) != 0);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 3);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A reconnect whose login the server refuses fails with EACCES,
         * whatever the connect before it left in errno. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        fake.refuse = afpLogin;
        errno = 0;
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(errno == EACCES);
        fake.refuse = 0;
        close_session(&fake, server, volume, fp);
    }
    {
        /* A resume of a session that is not suspended is refused. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == -1);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        CHECK(!afp_server_is_suspended(server));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 0);
        /* The login's message alone. */
        CHECK(afp_fake_server_count(&fake, afpGetSrvrMsg) == 1);
        CHECK(fp->forkid == AFP_FAKE_SERVER_FORK);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A resume refuses a dropped session that no suspend marked, and a
         * failed one keeps the mark. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        fake.refuse = afpLogin;
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == -1);
        CHECK(!afp_server_is_suspended(server));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        afp_server_set_suspended(server, 1);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(afp_server_is_suspended(server));
        /* So does one beside another thread's reconnect, which it leaves. */
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(afp_server_is_suspended(server));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_server_reconnect_is_in_progress(server));
        afp_server_reconnect_end(server);
        fake.refuse = 0;
        len = 0;
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(!afp_server_is_suspended(server));
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A request on an ended session's fork number fails with EIO unsent,
         * whatever the record holds, as a new session may reuse the number. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_next_session_generation(server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A fork from an ended session is not listed and its record loses it,
         * as the reconnect that overtook its open cleared the listed ones. */
        struct afp_file_info late;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        memset(&late, 0, sizeof(late));
        late.forkid = AFP_FAKE_SERVER_FORK + 1;
        late.session = afp_server_session_generation(server);
        afp_server_next_session_generation(server);
        CHECK(add_opened_fork(volume, &late) == -1);
        CHECK(late.forkid == 0);
        CHECK(volume->open_forks == fp && fp->largelist_next == NULL);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A request past the send's first test when another thread's reconnect
         * begins is not written: the test is made again with the frame. */
        struct params_in_thread p;
        pthread_t asker;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        p.server = server;
        pthread_mutex_lock(&server->send_mutex);
        CHECK(pthread_create(&asker, NULL, params_once, &p) == 0);
        /* Queued, the request is past the send's first test, and waits for
         * its frame's turn. */
        CHECK(wait_for_queued(server) == 1);
        CHECK(afp_server_reconnect_try_begin(server));
        pthread_mutex_unlock(&server->send_mutex);
        pthread_join(asker, NULL);
        afp_server_reconnect_end(server);
        CHECK(p.result == -EIO);
        CHECK(afp_fake_server_count(&fake, afpGetSrvrParms) == 1);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A close while the session is suspended never leaves; the reconnect
         * that continues the session closes the fork the server kept open. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_set_suspended(server, 1);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        free(fp);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 0);
        CHECK(server->num_unclosed_forks == 1);
        afp_server_set_suspended(server, 0);
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        CHECK(server->num_unclosed_forks == 0);
        afp_logout(server, 1);
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A kept close outlives the volume list a server parameters reply
         * replaces once no volume is in use; the reconnect sends it. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        struct {
            struct dsi_header header __attribute__((__packed__));
            uint32_t time;
            uint8_t numvolumes;
            uint8_t flags;
            char name[4];
        } __attribute__((__packed__)) parms_reply;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_set_suspended(server, 1);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        free(fp);
        volume->attached = AFP_VOLUME_DETACHED;
        volume->mounted = AFP_VOLUME_UNMOUNTED;
        memset(&parms_reply, 0, sizeof(parms_reply));
        parms_reply.numvolumes = 1;
        memcpy(parms_reply.name, "\x03vol", 4);
        CHECK(afp_getsrvrparms_reply(server, (char *) &parms_reply,
                                     sizeof(parms_reply), NULL) == 0);
        CHECK(server->volumes != volume);
        afp_server_set_suspended(server, 0);
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        afp_logout(server, 1);
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A connect whose server parameters the server refuses after the
         * login logs out, as afpd keeps a session whose connection ends. */
        struct afp_connection_request request;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpGetSrvrParms;
        CHECK(afp_fake_server_listen(&fake) == 0);
        memset(&request, 0, sizeof(request));
        afp_default_url(&request.url);
        snprintf(request.url.servername, sizeof(request.url.servername),
                 "127.0.0.1");
        request.url.port = ntohs(fake.listen_addr.sin_port);
        request.uam_mask = UAM_NOUSERAUTHENT;
        CHECK(afp_server_full_connect(NULL, &request) == NULL);
        CHECK(wait_for_logout(&fake) == 1);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A request to continue whose wait expires counts as refused: its
         * connection carries a logout, and a new session logs in on another. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(fp->forkid == 0);
        CHECK(server->stats.commands[afpLogout] == 1);
        /* The held connection reads nothing until its release, so a logout
         * counted here went out on another connection. */
        CHECK(afp_fake_server_count(&fake, afpLogout) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        afp_fake_server_release(&fake);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A session the server ended has no token to hand back: the
         * reconnect starts a new session without asking to continue. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 0);
        CHECK(fp->forkid == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A logout whose reconnect starts a new session goes out there and
         * ends that session, as it names nothing of the old one. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpDisconnectOldSession;
        fake.refusal = kFPMiscErr;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        CHECK(afp_logout(server, 1) == 0);
        CHECK(wait_for_logout(&fake) == 1);
        ml_close(volume, fp);
        free(fp);
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A file a copy reopens in a new session is listed and tended. */
        struct copy_in_thread c;
        pthread_t copier;
        uint64_t writes_out;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS | kSupportsCopyfile;
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.data_length = 1U << 20;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/target", O_WRONLY | O_CREAT, &again) == 0);
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
        fake.hold = afpCopyFile;
        again->size = 0;
        c.volume = volume;
        c.in = fp;
        c.out = again;
        CHECK(pthread_create(&copier, NULL, copy_once, &c) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        afp_server_next_session_generation(server);
        forget_open_forks(volume);
        afp_fake_server_release(&fake);
        pthread_join(copier, NULL);
        CHECK(afp_fake_server_count(&fake, afpCopyFile) == 1);
        CHECK(volume->open_forks == again);
        CHECK(volume->writable_forks == 1);
        afp_fake_server_hold_again(&fake, afpWriteExt);
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, again)
              == (int) sizeof(data));
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(ml_write(volume, data, sizeof(data), sizeof(data), 0, again)
              == (int) sizeof(data));
        /* The second write's bytes are held. */
        pthread_mutex_lock(&server->send_mutex);
        writes_out = server->stats.commands[afpWriteExt];
        pthread_mutex_unlock(&server->send_mutex);
        CHECK(writes_out == 1);
        afp_fake_server_release(&fake);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 2));
        CHECK(ml_close(volume, again) == 0);
        free(again);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A token request whose own reconnect starts a new session leaves
         * the token that session took. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        afp_server_take_token(server);
        CHECK(server->token.length == sizeof(AFP_FAKE_SERVER_TOKEN) - 1);
        CHECK(afp_fake_server_count(&fake, afpGetSessionToken) == 2);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* An unmount's claim, as afp_unmount_volume() holds it while FUSE
         * unmounts, outlives a reconnect that reopens the volume in a new
         * session: FUSE's destroy then starts no second teardown. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->mounted = AFP_VOLUME_UNMOUNTING;
        drop_session(&fake, server);
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(fp->forkid == 0);
        CHECK(volume->mounted == AFP_VOLUME_UNMOUNTING);
        CHECK(afp_unmount_volume(volume) == -1);
        close_session(&fake, server, volume, fp);
    }
    {
        /* An unmount whose fork close reconnects into a new session leaves
         * its volume closed and unmounted, so a second unmount does nothing.
         * The hold keeps the removed server's volume to look at. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        drop_session(&fake, server);
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
        CHECK(afp_unmount_volume(volume) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 1);
        CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED);
        CHECK(volume->attached == AFP_VOLUME_DETACHED);
        CHECK(afp_unmount_volume(volume) == -1);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A suspend reconnects a dropped session, then has the server sleep. */
        char mesg[MAX_ERROR_LEN] = "";
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        CHECK(afp_server_suspend(server) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpZzzzz) == 1);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* Held bytes start no reconnect, and leave on the next request's. */
        struct afp_file_info *held = NULL;
        struct afp_file_info *sent = NULL;
        unsigned int attempts;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpWriteExt;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(ml_open(volume, "/sent", O_WRONLY, &sent) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, sent)
              == (int) sizeof(data));
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        set_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
        attempts = connections(&fake);
        drop_session(&fake, server);

        /* The second file's write has failed and left the queue. */
        for (int i = 0; i < 200 && queued(server) != 0; i++) {
            sleep_ms(10);
        }

        CHECK(queued(server) == 0);
        sleep_ms(100);
        CHECK(connections(&fake) == attempts);
        afp_fake_server_release(&fake);
        set_busy(&fake, 0);
        CHECK(afp_getsrvrparms(server) == 0);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 2));
        CHECK(ml_close(volume, held) == 0);
        /* The second file's write ended with its connection. */
        CHECK(ml_close(volume, sent) == -EIO);
        free(held);
        free(sent);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A flush reconnects for held bytes, past an unanswered continue. */
        struct afp_file_info *held = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        drop_session(&fake, server);
        CHECK(ml_fsync(volume, held) == -EIO);
        CHECK(server->stats.commands[afpLogout] == 1);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        afp_fake_server_release(&fake);
        /* The new session took the file's fork with its bytes. */
        CHECK(ml_close(volume, held) == -EIO);
        free(held);
        close_session(&fake, server, volume, fp);
    }
    {
        /* The closes kept go ahead of a flush's held bytes. Behind a close
         * left unanswered, the next close and the bytes wait for a reply. */
        struct afp_file_info *held = NULL;
        struct afp_file_info *one = NULL;
        struct afp_file_info *two = NULL;
        uint64_t writes_out;
        int own;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpCloseFork;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(ml_open(volume, "/one", O_RDONLY, &one) == 0);
        CHECK(ml_open(volume, "/two", O_RDONLY, &two) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        /* Two closes are kept with the session away. */
        afp_server_set_suspended(server, 1);
        drop_session(&fake, server);
        CHECK(ml_close(volume, one) == -EIO);
        CHECK(ml_close(volume, two) == -EIO);
        free(one);
        free(two);
        CHECK(server->num_unclosed_forks == 2);
        afp_server_set_suspended(server, 0);
        own = server->dsi_default_timeout;
        server->dsi_default_timeout = 1;
        CHECK(ml_fsync(volume, held) == -EIO);
        server->dsi_default_timeout = own;
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(server->num_unclosed_forks == 1);
        /* The bytes were not sent behind the unanswered close. */
        pthread_mutex_lock(&server->send_mutex);
        writes_out = server->stats.commands[afpWriteExt];
        pthread_mutex_unlock(&server->send_mutex);
        CHECK(writes_out == 0);
        /* The server answers the close it held, and the tender comes. */
        afp_fake_server_release(&fake);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 1));
        /* The kept close goes ahead of the file's close. */
        CHECK(ml_close(volume, held) == 0);
        free(held);
        CHECK(server->num_unclosed_forks == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* Bytes held at a socket without room leave once the server
         * answers again, on the connection they were written on. */
        struct afp_file_info *roomless = NULL;
        struct write_in_thread held;
        struct write_in_thread second;
        struct stat st;
        pthread_t writer;
        pthread_t other;
        unsigned int made;
        int not_taken;
        int cut;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/roomless", O_WRONLY, &roomless) == 0);
        made = connections(&fake);
        CHECK(stall(&fake, server) == 0);
        /* The first write holds the fork's lock while its frame waits 3 s. */
        held.volume = volume;
        held.fp = roomless;
        held.result = 0;
        second = held;
        server->dsi_default_timeout = 3;
        CHECK(pthread_create(&writer, NULL, write_behind_once, &held) == 0);
        CHECK(set_wait_behind_a_frame(server, 1));
        CHECK(pthread_create(&other, NULL, write_behind_once, &second) == 0);
        CHECK(ml_getattr_fresh(volume, "/roomless", &st) == -EIO);
        pthread_join(writer, NULL);
        pthread_join(other, NULL);
        not_taken = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        cut = __atomic_load_n(&sends_ended, __ATOMIC_ACQUIRE);
        CHECK(held.result == (int) sizeof(data));
        /* The second write's bytes were its caller's still. */
        CHECK(second.result == -EIO);
        CHECK(not_taken == 1);
        CHECK(cut == 0);
        /* A stat afterwards tries the bytes once, and asks nothing itself. */
        CHECK(ml_getattr_fresh(volume, "/roomless", &st) == -EIO);
        not_taken = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        TEST_int(not_taken, 2,
                 "frames the socket did not take, after the second stat");
        /* A suspend cannot send them either, and leaves the session awake. */
        CHECK(afp_server_suspend(server) == -EIO);
        CHECK(!afp_server_is_suspended(server));
        afp_fake_server_release(&fake);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 1));
        CHECK(ml_close(volume, roomless) == 0);
        CHECK(connections(&fake) == made);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* The tender, woken by a write that ends behind a frame not taken,
         * sends nothing. */
        struct afp_file_info *one = NULL;
        struct afp_file_info *two = NULL;
        struct write_in_thread first;
        struct write_in_thread second;
        pthread_t writer;
        pthread_t other;
        int not_taken;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/one", O_WRONLY, &one) == 0);
        CHECK(ml_open(volume, "/two", O_WRONLY, &two) == 0);
        CHECK(stall(&fake, server) == 0);
        first.volume = volume;
        first.fp = one;
        first.result = 0;
        second = first;
        second.fp = two;
        /* The first frame waits 3 s for room, the second write behind it. */
        server->dsi_default_timeout = 3;
        CHECK(pthread_create(&writer, NULL, write_behind_once, &first) == 0);
        CHECK(set_wait_behind_a_frame(server, 1));
        CHECK(pthread_create(&other, NULL, write_behind_once, &second) == 0);
        pthread_join(writer, NULL);
        pthread_join(other, NULL);
        CHECK(first.result == (int) sizeof(data));
        CHECK(second.result == (int) sizeof(data));
        /* A frame of the tender's would give up 1.4 s after it began. */
        sleep_ms(3000);
        not_taken = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        CHECK(not_taken == 1);
        afp_fake_server_release(&fake);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 2));
        CHECK(ml_close(volume, one) == 0);
        CHECK(ml_close(volume, two) == 0);
        free(one);
        free(two);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A write that waits for its fork's lock while a frame finds no room
         * is not sent on a session marked for its sleep either. */
        struct afp_file_info *roomless = NULL;
        struct write_in_thread held;
        struct write_in_thread second;
        pthread_t writer;
        pthread_t other;
        int not_taken;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/roomless", O_WRONLY, &roomless) == 0);
        CHECK(stall(&fake, server) == 0);
        held.volume = volume;
        held.fp = roomless;
        held.result = 0;
        second = held;
        server->dsi_default_timeout = 3;
        CHECK(pthread_create(&writer, NULL, write_behind_once, &held) == 0);
        CHECK(set_wait_behind_a_frame(server, 1));
        /* A suspend's mark: a write that finds it is its caller's to send. */
        afp_server_set_suspended(server, 1);
        CHECK(pthread_create(&other, NULL, write_behind_once, &second) == 0);
        pthread_join(writer, NULL);
        pthread_join(other, NULL);
        afp_server_set_suspended(server, 0);
        not_taken = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        CHECK(held.result == (int) sizeof(data));
        CHECK(second.result == -EIO);
        CHECK(not_taken == 1);
        afp_fake_server_release(&fake);
        CHECK(afp_fake_server_count_becomes(&fake, afpWriteExt, 1));
        CHECK(ml_close(volume, roomless) == 0);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A flush behind a writer whose quantum finds no room is not sent. */
        struct afp_file_info *roomless = NULL;
        struct write_in_thread whole;
        pthread_t writer;
        int not_taken;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/roomless", O_WRONLY, &roomless) == 0);
        CHECK(stall(&fake, server) == 0);
        whole.volume = volume;
        whole.fp = roomless;
        whole.result = 0;
        CHECK(pthread_create(&writer, NULL, write_quantum_once, &whole)
              == 0);
        CHECK(wait_for_a_frame(server));
        CHECK(ml_fsync(volume, roomless) == -EIO);
        not_taken = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        pthread_join(writer, NULL);
        /* The quantum was the writer's still, and failed its write. */
        CHECK(whole.result == -EIO);
        CHECK(not_taken == 1);
        afp_fake_server_release(&fake);
        CHECK(ml_close(volume, roomless) == 0);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A close without room is tried once and kept for the next requests. */
        struct afp_file_info *roomless = NULL;
        unsigned int closed;
        int tried;
        int cut;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(ml_open(volume, "/roomless", O_RDONLY, &roomless) == 0);
        CHECK(stall(&fake, server) == 0);
        CHECK(ml_close(volume, roomless) != 0);
        free(roomless);
        tried = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        cut = __atomic_load_n(&sends_ended, __ATOMIC_ACQUIRE);
        CHECK(tried == 1);
        CHECK(cut == 0);
        CHECK(server->num_unclosed_forks == 1);
        afp_fake_server_release(&fake);
        /* The first request's answer comes behind the held one's. */
        CHECK(afp_getsrvrparms(server) == 0);
        CHECK(afp_getsrvrparms(server) == 0);
        closed = afp_fake_server_count(&fake, afpCloseFork);
        CHECK(closed == 1);
        CHECK(server->num_unclosed_forks == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* Behind an unanswered kept close, nothing more is sent. */
        struct afp_file_info *one = NULL;
        struct afp_file_info *two = NULL;
        unsigned int asked;
        int own;
        int seen;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(ml_open(volume, "/one", O_RDONLY, &one) == 0);
        CHECK(ml_open(volume, "/two", O_RDONLY, &two) == 0);
        CHECK(stall(&fake, server) == 0);
        CHECK(ml_close(volume, one) != 0);
        CHECK(ml_close(volume, two) != 0);
        free(one);
        free(two);
        CHECK(server->num_unclosed_forks == 2);
        /* The server answers the request it held: it takes frames again. */
        seen = __atomic_load_n(&stray_replies, __ATOMIC_ACQUIRE);
        afp_fake_server_release(&fake);
        CHECK(stray_reply_after(seen));
        /* It reads the first close, and nothing behind it. */
        afp_fake_server_hold_again(&fake, afpCloseFork);
        asked = afp_fake_server_count(&fake, afpGetSrvrParms);
        own = server->dsi_default_timeout;
        server->dsi_default_timeout = 1;
        CHECK(afp_getsrvrparms(server) != 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(server->num_unclosed_forks == 1);
        server->dsi_default_timeout = own;
        seen = __atomic_load_n(&stray_replies, __ATOMIC_ACQUIRE);
        afp_fake_server_release(&fake);
        CHECK(stray_reply_after(seen));
        /* The unanswered close is not sent again; the kept one leaves first. */
        CHECK(afp_getsrvrparms(server) == 0);
        CHECK(server->num_unclosed_forks == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 2);
        /* The request behind the first close was not written. */
        CHECK(afp_fake_server_count(&fake, afpGetSrvrParms) == asked + 1);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A read whose look finds no room fails and asks for nothing itself. */
        static char bytes[32768];
        struct afp_file_info *roomless = NULL;
        int eof = 0;
        int opened;
        int tried;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        /* A look that falls due between two of the reads is answered. */
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.cnid_by_name = 1;
        fake.read_file = 1;
        fake.data_length = 8U << 20;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->readahead = 4;
        CHECK(ml_open(volume, "/roomless", O_RDONLY, &roomless) == 0);

        /* Reads in a row open a window, which asks ahead of them. */
        for (int i = 0; i < 6; i++) {
            CHECK(ml_read(volume, bytes, sizeof(bytes),
                          (off_t) i * (off_t) sizeof(bytes), roomless, &eof)
                  == (int) sizeof(bytes));
        }

        /* The third request is the window's first: it asks for a quantum. */
        opened = afp_fake_server_request_of(&fake, afpReadExt, 2);
        CHECK(afp_fake_server_value_of(&fake, opened, 12) == server->quantum);
        CHECK(stall(&fake, server) == 0);
        /* The window's bytes are more than a second old: the read looks. */
        sleep_ms(1200);
        CHECK(ml_read(volume, bytes, sizeof(bytes),
                      6 * (off_t) sizeof(bytes), roomless, &eof) == -EIO);
        tried = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        CHECK(tried == 1);
        afp_fake_server_release(&fake);
        CHECK(ml_close(volume, roomless) == 0);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A window whose first request finds no room ends there. */
        static char bytes[32768];
        struct afp_file_info *roomless = NULL;
        unsigned int asked;
        int eof = 0;
        int tried;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.read_file = 1;
        fake.data_length = 8U << 20;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->readahead = 4;
        CHECK(ml_open(volume, "/roomless", O_RDONLY, &roomless) == 0);

        /* 64 KiB read in a row: the read after them opens a window. */
        for (int i = 0; i < 2; i++) {
            CHECK(ml_read(volume, bytes, sizeof(bytes),
                          (off_t) i * (off_t) sizeof(bytes), roomless, &eof)
                  == (int) sizeof(bytes));
        }

        CHECK(stall(&fake, server) == 0);
        CHECK(ml_read(volume, bytes, sizeof(bytes),
                      2 * (off_t) sizeof(bytes), roomless, &eof) == -EIO);
        tried = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        CHECK(tried == 1);
        afp_fake_server_release(&fake);
        CHECK(ml_read(volume, bytes, sizeof(bytes),
                      3 * (off_t) sizeof(bytes), roomless, &eof)
              == (int) sizeof(bytes));
        /* The close's answer follows every request written before it. */
        CHECK(ml_close(volume, roomless) == 0);
        asked = afp_fake_server_count(&fake, afpReadExt);
        CHECK(asked == 3);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A reader behind another's request that finds no room asks nothing. */
        static char bytes[32768];
        struct afp_file_info *roomless = NULL;
        struct read_in_thread first;
        pthread_t reader;
        off_t end;
        int eof = 0;
        int tried;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.read_file = 1;
        fake.data_length = 8U << 20;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->readahead = 8;
        CHECK(ml_open(volume, "/roomless", O_RDONLY, &roomless) == 0);

        /* A window of four quanta from 64 KiB, with places free. */
        for (int i = 0; i < 3; i++) {
            CHECK(ml_read(volume, bytes, sizeof(bytes),
                          (off_t) i * (off_t) sizeof(bytes), roomless, &eof)
                  == (int) sizeof(bytes));
        }

        /* The answer to this request follows the window's replies. */
        CHECK(afp_getsrvrparms(server) == 0);
        end = 2 * (off_t) sizeof(bytes) + 4 * (off_t) server->quantum;
        CHECK(stall(&fake, server) == 0);
        /* The first reads at the window's end, which no read of the window
         * holds: its request waits 3 s or more for room. */
        first.volume = volume;
        first.fp = roomless;
        first.offset = end;
        first.result = 0;
        server->dsi_default_timeout = 3;
        CHECK(pthread_create(&reader, NULL, read_once, &first) == 0);
        CHECK(wait_for_a_frame(server));
        CHECK(ml_read(volume, bytes, sizeof(bytes), end, roomless, &eof)
              == -EIO);
        tried = __atomic_load_n(&frames_not_taken, __ATOMIC_ACQUIRE);
        pthread_join(reader, NULL);
        server->dsi_default_timeout = 1;
        CHECK(tried == 1);
        CHECK(first.result == -EIO);
        afp_fake_server_release(&fake);
        CHECK(ml_close(volume, roomless) == 0);
        free(roomless);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A read whose window cannot ask for its bytes, on a session whose
         * reconnect fails, asks for none ahead: the read itself tries once. */
        static char bytes[32768];
        struct afp_file_info *away = NULL;
        unsigned int refused;
        int eof = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.read_file = 1;
        fake.data_length = 8U << 20;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->readahead = 4;
        CHECK(ml_open(volume, "/away", O_RDONLY, &away) == 0);

        /* 64 KiB read in a row: the read after them opens a window. */
        for (int i = 0; i < 2; i++) {
            CHECK(ml_read(volume, bytes, sizeof(bytes),
                          (off_t) i * (off_t) sizeof(bytes), away, &eof)
                  == (int) sizeof(bytes));
        }

        set_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
        drop_session(&fake, server);
        refused = refusals(&fake);
        CHECK(ml_read(volume, bytes, sizeof(bytes),
                      2 * (off_t) sizeof(bytes), away, &eof) == -EIO);
        /* A reconnect for the window's request, and one for the read alone. */
        CHECK(refusals(&fake) == refused + 2);
        set_busy(&fake, 0);
        CHECK(ml_close(volume, away) == 0);
        free(away);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A suspend beside another thread's reconnect waits for its end,
         * and the session that makes takes what the open files hold. */
        struct afp_file_info *held = NULL;
        struct params_in_thread asks;
        struct params_in_thread sleeps;
        pthread_t asker;
        pthread_t sleeper;
        char mesg[MAX_ERROR_LEN] = "";
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        drop_session(&fake, server);
        /* The server keeps the answer to the reconnect's hand-over back. */
        asks.server = server;
        CHECK(pthread_create(&asker, NULL, params_once, &asks) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        sleeps.server = server;
        sleeps.started = 0;
        __atomic_store_n(&sleeps.result, -2, __ATOMIC_RELEASE);
        CHECK(pthread_create(&sleeper, NULL, suspend_once, &sleeps) == 0);

        for (int i = 0; i < 500
                && !__atomic_load_n(&sleeps.started, __ATOMIC_ACQUIRE); i++) {
            sleep_ms(10);
        }

        CHECK(__atomic_load_n(&sleeps.started, __ATOMIC_ACQUIRE));
        sleep_ms(300);
        CHECK(__atomic_load_n(&sleeps.result, __ATOMIC_ACQUIRE) == -2);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 0);
        afp_fake_server_release(&fake);
        pthread_join(asker, NULL);

        for (int i = 0; i < 500
                && __atomic_load_n(&sleeps.result, __ATOMIC_ACQUIRE) == -2;
                i++) {
            sleep_ms(10);
        }

        CHECK(__atomic_load_n(&sleeps.result, __ATOMIC_ACQUIRE) == 0);
        pthread_join(sleeper, NULL);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        CHECK(afp_fake_server_count(&fake, afpZzzzz) == 1);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(ml_close(volume, held) == 0);
        free(held);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A suspend that waited for a resume whose reconnect then failed
         * finds the session asleep again, and connects nothing. */
        struct params_in_thread wakes;
        struct params_in_thread sleeps;
        pthread_t waker;
        pthread_t sleeper;
        unsigned int logins;
        char mesg[MAX_ERROR_LEN] = "";
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(afp_server_suspend(server) == 0);
        logins = afp_fake_server_count(&fake, afpLogin);
        wakes.server = server;
        CHECK(pthread_create(&waker, NULL, resume_once, &wakes) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        sleeps.server = server;
        sleeps.started = 0;
        __atomic_store_n(&sleeps.result, -2, __ATOMIC_RELEASE);
        CHECK(pthread_create(&sleeper, NULL, suspend_once, &sleeps) == 0);

        for (int i = 0; i < 500
                && !__atomic_load_n(&sleeps.started, __ATOMIC_ACQUIRE); i++) {
            sleep_ms(10);
        }

        CHECK(__atomic_load_n(&sleeps.started, __ATOMIC_ACQUIRE));
        sleep_ms(300);
        CHECK(__atomic_load_n(&sleeps.result, __ATOMIC_ACQUIRE) == -2);
        /* The connection ends under the resume's hand-over. */
        afp_fake_server_drop(&fake);
        afp_fake_server_release(&fake);
        pthread_join(waker, NULL);
        pthread_join(sleeper, NULL);
        CHECK(wakes.result != 0);
        CHECK(sleeps.result == -1);
        CHECK(server->connect_state == SERVER_STATE_DISCONNECTED);
        CHECK(afp_server_is_suspended(server));
        CHECK(afp_fake_server_count(&fake, afpLogin) == logins + 1);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
        close_session(&fake, server, volume, fp);
    }
    {
        /* An unmount tells of an open file whose held bytes cannot leave
         * beside a reconnect that is under way. */
        struct afp_file_info *held = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        /* The unmount frees the records of both open files. */
        CHECK(afp_unmount_volume(volume) == 1);
        afp_server_reconnect_end(server);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* An unmount tells of an open file whose held bytes a new session
         * took, the one its own send made: the record is on no list then. */
        struct afp_file_info *held = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpDisconnectOldSession;
        fake.refusal = kFPMiscErr;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        drop_session(&fake, server);
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        CHECK(afp_unmount_volume(volume) == 1);
        /* The new session left both records to their owner. */
        ml_close(volume, held);
        free(held);
        ml_close(volume, fp);
        free(fp);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* An unmount tells of a file whose written bytes the server refused. */
        struct afp_file_info *refused = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpWriteExt;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/refused", O_WRONLY, &refused) == 0);
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, refused)
              == (int) sizeof(data));
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        /* The unmount frees the records of both open files. */
        CHECK(afp_unmount_volume(volume) == 1);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* An unmount tells of an open file whose write failed with its
         * connection before a new session took its record off the list. */
        struct afp_file_info *sent = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpWriteExt;
        fake.refuse = afpDisconnectOldSession;
        fake.refusal = kFPMiscErr;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/sent", O_WRONLY, &sent) == 0);
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, sent)
              == (int) sizeof(data));
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        drop_session(&fake, server);
        afp_fake_server_release(&fake);
        /* The flush takes the write's failure; the next request makes the
         * new session, and fails as the old one's. */
        CHECK(ml_fsync(volume, sent) == -EIO);
        CHECK(afp_getsrvrparms(server) != 0);
        CHECK(volume->open_forks == NULL);
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        CHECK(afp_unmount_volume(volume) == 1);
        /* The new session left both records to their owner. */
        ml_close(volume, sent);
        free(sent);
        ml_close(volume, fp);
        free(fp);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* An unmount tells of no file closed since a new session took it. */
        struct afp_file_info *held = NULL;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpDisconnectOldSession;
        fake.refusal = kFPMiscErr;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->writebehind = 4;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
        CHECK(ml_open(volume, "/held", O_WRONLY, &held) == 0);
        CHECK(afp_server_reconnect_try_begin(server));
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, held)
              == (int) sizeof(data));
        afp_server_reconnect_end(server);
        drop_session(&fake, server);
        /* The request that makes the new session fails as the old one's. */
        CHECK(afp_getsrvrparms(server) != 0);
        CHECK(volume->open_forks == NULL);
        CHECK(ml_close(volume, held) == -EIO);
        free(held);
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        CHECK(afp_unmount_volume(volume) == 0);
        ml_close(volume, fp);
        free(fp);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* The fake server's drop ends a session's connection and spares a
         * status's accepted after it, an order OpenBSD 8.0 accepts in. */
        struct pollfd ended = { -1, POLLIN, 0 };
        char byte;
        int status;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        ended.fd = dsi_exchange(&fake, DSI_DSIOpenSession);
        status = dsi_exchange(&fake, DSI_DSIGetStatus);
        CHECK(ended.fd >= 0 && status >= 0);
        afp_fake_server_drop(&fake);
        CHECK(poll(&ended, 1, 5000) == 1 && recv(ended.fd, &byte, 1, 0) == 0);
        CHECK(recv(status, &byte, 1, MSG_DONTWAIT) == -1
              && (errno == EAGAIN || errno == EWOULDBLOCK));
        close(ended.fd);
        close(status);
        afp_fake_server_stop_listening(&fake);
    }
    return test_tap_finish();
}
