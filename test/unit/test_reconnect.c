/*
 * test_reconnect.c: a reconnect continues the session it lost, or starts
 * a new one without the old one's forks
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of a reconnect against the fake AFP server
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
#ifdef HAVE_LIBFUSE
#include "fuse/fuse_fs.h"
#endif
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/afp_replies.h"
#include "lib/client.h"
#include "lib/did.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "lib/forklist.h"
#include "lib/lowlevel.h"
#include "lib/mapping.h"
#include "lib/midlevel.h"
#include "lib/rings.h"
#include "lib/uam_registry.h"
#include "login_password.h"
#include "path_forms.h"
#include "ring_helpers.h"
#include "tap.h"

#define FAKE_FLAGS (kSrvrSig | kSupportsTCP | kSupportsUTF8SrvrName)

struct params_in_thread {
    struct afp_server *server;
    int result;
};

struct copy_in_thread {
    struct afp_volume *volume;
    struct afp_file_info *in;
    struct afp_file_info *out;
};

struct unmount_in_thread {
    struct afp_volume *volume;
    int result;
};

struct logout_in_thread {
    struct afp_server *server;
    int result;
    int returned;  /*!< 1 once the logout has returned */
};

static void keep_log_line(void *priv, enum logtypes logtype, int loglevel,
                          const char *message);
static int answer_unmount(struct afp_volume *volume);

/* The library's log lines would otherwise land in the TAP stream. */
static struct libafpclient quiet_client = {
    .unmount_volume = answer_unmount,
    .log_for_client = keep_log_line,
};

/* afpsld's setting, which no header declares */
void afp_set_auto_disconnect_on_unmount(int enabled);

/*! What a front end's unmount found, and what it answers */
static struct {
    int answer;    /*!< 0 to unmount, -1 to refuse */
    int ending;    /*!< whether the volume's server was marked ending */
    int attached;  /*!< the volume's attached state */
    int reconnecting; /*!< whether a reconnect of the server was running */
} unmount_seen;

/* Whether a case stands in for a front end's unmount, the log dropped. Cases
 * switch this, never the client, which the loop reads. */
static int front_end_unmounts;

/*!
 * @brief Stand in for a front end's unmount, and note what it finds
 *
 * @param[in] volume  the volume
 * @returns unmount_seen's answer
 */
static int note_unmount(struct afp_volume *volume)
{
    unmount_seen.ending = afpc_dsi_is_ending(volume->server);
    unmount_seen.attached = __atomic_load_n(&volume->attached,
                                            __ATOMIC_ACQUIRE);
    unmount_seen.reconnecting =
        afp_server_reconnect_is_in_progress(volume->server);
    return unmount_seen.answer;
}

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
 * @brief Suspend the server of a params_in_thread, once
 *
 * @param[in,out] arg  the params_in_thread, which receives the result
 * @returns NULL
 */
static void *suspend_once(void *arg)
{
    struct params_in_thread *p = arg;
    p->result = afp_server_suspend(p->server);
    return NULL;
}

/*!
 * @brief Reconnect the server of a params_in_thread, once
 *
 * @param[in,out] arg  the params_in_thread, which receives the result
 * @returns NULL
 */
static void *reconnect_once(void *arg)
{
    struct params_in_thread *p = arg;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    p->result = afp_server_reconnect(p->server, mesg, &len, sizeof(mesg));
    return NULL;
}

/*!
 * @brief Unmount the volume of an unmount_in_thread, once
 *
 * @param[in,out] arg  the unmount_in_thread, which receives the result
 * @returns NULL
 */
static void *unmount_once(void *arg)
{
    struct unmount_in_thread *u = arg;
    u->result = afp_unmount_volume(u->volume, 1);
    return NULL;
}

/*!
 * @brief Log out and remove the server of a logout_in_thread, once
 *
 * @param[in,out] arg  the logout_in_thread, which receives the result
 * @returns NULL
 */
static void *logout_once(void *arg)
{
    struct logout_in_thread *l = arg;
    l->result = afp_server_logout(l->server);
    __atomic_store_n(&l->returned, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* A source the client copies on the server, at the offload's lower limit */
#define SERVER_COPY (8U << 20)

/*!
 * @brief Copy a copy_in_thread's source, once
 *
 * @param[in] arg  the copy_in_thread
 * @returns NULL
 */
static void *copy_once(void *arg)
{
    const struct copy_in_thread *c = arg;
    (void) ml_copy_range_within(c->volume, c->in, 0, c->out, 0, SERVER_COPY,
                                SIZE_MAX);
    return NULL;
}

/*!
 * @brief Connect to the fake server and open a file on its volume
 *
 * @param[in]  fake      a listening fake server
 * @param[in]  password  a cleartext login's password, or NULL for a guest login
 * @param[out] volume    the attached volume
 * @param[out] fp        the open file
 * @returns the connected server
 */
static struct afp_server *open_session_with(struct afp_fake_server *fake,
                                            const char *password,
                                            struct afp_volume **volume,
                                            struct afp_file_info **fp)
{
    struct afp_connection_request request;
    struct afp_server *server;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake->listen_addr.sin_port);
    request.uam_mask = UAM_NOUSERAUTHENT;

    if (password) {
        snprintf(request.url.username, sizeof(request.url.username), "user");
        snprintf(request.url.password, sizeof(request.url.password), "%s",
                 password);
        request.uam_mask = UAM_CLEARTXTPASSWRD;
    }

    server = afp_server_full_connect(NULL, &request);
    CHECK(server != NULL);
    *volume = find_volume_by_name(server, "vol");
    CHECK(*volume != NULL);
    CHECK(afp_connect_volume(*volume, server, mesg, &len, sizeof(mesg))
          == 0);
    CHECK(ml_open(*volume, "/file", O_RDWR, fp) == 0);
    CHECK((*fp)->forkid == AFP_FAKE_SERVER_FORK);
    return server;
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
    return open_session_with(fake, NULL, volume, fp);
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
    afp_fake_server_drop(fake);

    for (int i = 0; i < 300
            && __atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_DISCONNECTED; i++) {
        sleep_ms(10);
    }

    CHECK(server->connect_state == SERVER_STATE_DISCONNECTED);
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
    fork_record_put(fp);
    afp_logout(server);
    afp_server_remove(server);
    afp_fake_server_stop_listening(fake);
}

/* The points' arrivals, the holds armed for a case thread's next arrival,
 * and the holds standing; a point takes the lock inside product locks. */
static pthread_mutex_t points_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t points_cond = PTHREAD_COND_INITIALIZER;
static unsigned int point_counts[128];
static unsigned char point_armed[128];
/* Armed for the next thread of any kind: the loop's, the attention's */
static unsigned char point_armed_any[128];
static unsigned char point_holding[128];
/* The reason the last refused send of a case thread wrote */
static int point_refusal;
/* The fork whose sends of its bytes a point refuses finally, or NULL */
static const void *point_refusing;
/* Whether the volume-wide drain's array cannot be made */
static int point_failing_arrays;
/* The deferred sender waits before each act while set; its stop clears it */
static int point_holding_acts;
/* Sends that took a place while their server was not CONNECTED */
static unsigned int point_unconnected_sends;
/* Set on the threads a case starts, which point_arm() holds */
static _Thread_local int case_thread;

/*!
 * @brief The program's test points: count, note and hold as the case arms them
 *
 * @param[in] point   the point reached
 * @param[in] object  the point's object, a refused send's call record
 * @returns 1 to fail a refused fork's send or the drain's array, else 0
 */
static int case_points(enum afpc_point point, void *object)
{
    int answer;
    pthread_mutex_lock(&points_lock);
    point_counts[point]++;

    if (case_thread && point == AFPC_POINT_SEND_REFUSED) {
        const struct dsi_call *call = object;
        point_refusal = call ? call->refusal : -1;
    }

    if (point == AFPC_POINT_SENDER_STOP) {
        point_holding_acts = 0;
        note_sender_stop();
    }

    if (point == AFPC_POINT_PORT_TAKE) {
        note_port_take(object);
    }

    if (point == AFPC_POINT_SEND_RESERVED
            && __atomic_load_n(&((const struct afp_server *) object)
                               ->connect_state, __ATOMIC_ACQUIRE)
            != SERVER_STATE_CONNECTED) {
        point_unconnected_sends++;
    }

    if ((case_thread && point_armed[point]) || point_armed_any[point]) {
        point_armed[point] = 0;
        point_armed_any[point] = 0;
        point_holding[point] = 1;
        pthread_cond_broadcast(&points_cond);

        while (point_holding[point]) {
            pthread_cond_wait(&points_cond, &points_lock);
        }
    }

    pthread_cond_broadcast(&points_cond);

    while (point == AFPC_POINT_PORT_ACT && point_holding_acts) {
        pthread_cond_wait(&points_cond, &points_lock);
    }

    /* Read after the hold, as a case refuses a held sender's send. */
    answer = (point == AFPC_POINT_BEHIND_SEND && object == point_refusing)
             || (point == AFPC_POINT_DRAIN_ALLOC && point_failing_arrays);
    pthread_mutex_unlock(&points_lock);
    return answer;
}

/*!
 * @brief Refuse a fork's sends of its bytes finally, or none
 *
 * @param[in] fp  the fork, or NULL
 */
static void refuse_sends(const struct afp_file_info *fp)
{
    pthread_mutex_lock(&points_lock);
    point_refusing = fp;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Hold the deferred sender before each act, or let it go
 *
 * @param[in] on  1 to hold it
 */
static void hold_acts(int on)
{
    pthread_mutex_lock(&points_lock);
    point_holding_acts = on;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Start a case's points afresh
 */
static void points_reset(void)
{
    pthread_mutex_lock(&points_lock);
    memset(point_counts, 0, sizeof(point_counts));
    memset(point_armed, 0, sizeof(point_armed));
    memset(point_armed_any, 0, sizeof(point_armed_any));
    memset(point_holding, 0, sizeof(point_holding));
    point_refusal = -1;
    point_refusing = NULL;
    point_failing_arrays = 0;
    point_holding_acts = 0;
    point_unconnected_sends = 0;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Hold the next case thread that reaches a point
 *
 * @param[in] point  the point
 */
static void point_arm(enum afpc_point point)
{
    pthread_mutex_lock(&points_lock);
    point_armed[point] = 1;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Hold the next thread of any kind that reaches a point
 *
 * @param[in] point  the point
 */
static void point_arm_any(enum afpc_point point)
{
    pthread_mutex_lock(&points_lock);
    point_armed_any[point] = 1;
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Let the thread a point holds go
 *
 * @param[in] point  the point
 */
static void point_release(enum afpc_point point)
{
    pthread_mutex_lock(&points_lock);
    point_holding[point] = 0;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief A point's arrivals so far
 *
 * @param[in] point  the point
 * @returns the arrivals since the case's reset
 */
static unsigned int point_count(enum afpc_point point)
{
    unsigned int count;
    pthread_mutex_lock(&points_lock);
    count = point_counts[point];
    pthread_mutex_unlock(&points_lock);
    return count;
}

/*!
 * @brief The sends that took a place while their server was not CONNECTED
 *
 * @returns their count since the case's reset
 */
static unsigned int unconnected_sends(void)
{
    unsigned int count;
    pthread_mutex_lock(&points_lock);
    count = point_unconnected_sends;
    pthread_mutex_unlock(&points_lock);
    return count;
}

/*!
 * @brief Wait until a point has this many arrivals, or holds a thread
 *
 * @param[in] point  the point
 * @param[in] count  the arrivals, or 0 to wait for a thread it holds
 * @returns 0, or -1 at the dead wait
 */
static int point_await(enum afpc_point point, unsigned int count)
{
    struct timespec dead;
    int waited = 0;
    int reached;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!(reached = count ? point_counts[point] >= count
                       : point_holding[point]) && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    pthread_mutex_unlock(&points_lock);
    return reached ? 0 : -1;
}

/*! @brief A call a case runs on a thread of its own, which a point may hold */
struct case_call {
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *out;  /*!< a copy's destination, an open's fork */
    const char *path;
    const char *data;           /*!< a write's bytes */
    size_t size;
    off_t offset;
    int (*run)(struct case_call *c);
    int result;
    int returned;  /*!< under points_lock */
    pthread_t thread;
};

/*!
 * @brief Run a case's call as a case thread
 *
 * @param[in,out] arg  the case_call, which receives the result
 * @returns NULL
 */
static void *run_case_call(void *arg)
{
    struct case_call *c = arg;
    int result;
    case_thread = 1;
    result = c->run(c);
    pthread_mutex_lock(&points_lock);
    c->result = result;
    c->returned = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    return NULL;
}

/*!
 * @brief Start a case's call on a thread of its own
 *
 * @param[in,out] c    the call, its fields set but run
 * @param[in]     run  what the thread runs
 * @returns 0, or -1 when the thread does not start
 */
static int start_case_call(struct case_call *c,
                           int (*run)(struct case_call *c))
{
    c->run = run;
    c->result = 1;
    c->returned = 0;
    return pthread_create(&c->thread, NULL, run_case_call, c) == 0 ? 0 : -1;
}

/*!
 * @brief Join a case's call once it has returned
 *
 * @param[in,out] c  the call
 * @returns 0, or -1 at the dead wait, the thread left running
 */
static int join_case_call(struct case_call *c)
{
    struct timespec dead;
    int waited = 0;
    int returned;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!c->returned && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    returned = c->returned;
    pthread_mutex_unlock(&points_lock);

    if (returned) {
        pthread_join(c->thread, NULL);
    }

    return returned ? 0 : -1;
}

/*!
 * @brief Ask for the server parameters
 *
 * @param[in] c  the call
 * @returns afp_getsrvrparms()'s result
 */
static int ask_params(struct case_call *c)
{
    return afp_getsrvrparms(c->server);
}

/*!
 * @brief Write 16 bytes at the start of the call's file
 *
 * @param[in] c  the call
 * @returns ll_write()'s result
 */
static int write_16(struct case_call *c)
{
    char data[16] = "";
    size_t written = 0;
    return ll_write(c->volume, data, sizeof(data), 0, 0, c->fp, &written);
}

/* Longer than any system's loopback connection takes with 4 KiB buffers
 * asked: its frame stays part written while the server reads none of it */
#define LONG_WRITE (4U << 20)

/*!
 * @brief Write LONG_WRITE bytes at the start of the call's file
 *
 * @param[in] c  the call
 * @returns ll_write()'s result, or -EIO where it wrote less
 */
static int write_long(struct case_call *c)
{
    static const char data[LONG_WRITE];
    size_t written = 0;
    int ret = ll_write(c->volume, data, sizeof(data), 0, 0, c->fp, &written);
    return ret == 0 && written != sizeof(data) ? -EIO : ret;
}

/*!
 * @brief Read 16 bytes at the start of the call's file
 *
 * @param[in] c  the call
 * @returns ll_read()'s result
 */
static int read_16(struct case_call *c)
{
    char data[16];
    int eof = 0;
    return ll_read(c->volume, data, sizeof(data), 0, c->fp, &eof);
}

/*!
 * @brief Read the attributes of the call's path
 *
 * @param[in] c  the call
 * @returns the length the attributes show, or getattr_path()'s negative errno
 */
static int stat_path(struct case_call *c)
{
    struct stat st;
    int ret = getattr_path(c->volume, c->path, &st);
    return ret == 0 ? (int) st.st_size : ret;
}

/*!
 * @brief Set the modification time by the node ID the call's size holds
 *
 * @param[in] c  the call
 * @returns ml_setattr_node()'s result
 */
static int set_time_by_node(struct case_call *c)
{
    return ml_setattr_node(c->volume, (uint32_t) c->size, ML_SET_MTIME, 0, 0,
                           0, 1000000000);
}

/*!
 * @brief Read the attributes by the node ID the call's size holds
 *
 * @param[in] c  the call
 * @returns ml_getattr_node()'s result
 */
static int getattr_by_node(struct case_call *c)
{
    struct stat st;
    return ml_getattr_node(c->volume, (uint32_t) c->size, 0, NULL, &st);
}

/*!
 * @brief Read the volume's figures for statfs(2)
 *
 * @param[in] c  the call
 * @returns ml_statfs()'s result
 */
static int stat_volume(struct case_call *c)
{
    struct statvfs st;
    return ml_statfs(c->volume, "/", &st);
}

/*!
 * @brief Unlink the call's path
 *
 * @param[in] c  the call
 * @returns ml_unlink()'s result
 */
static int unlink_path(struct case_call *c)
{
    return ml_unlink(c->volume, c->path);
}

/*!
 * @brief Copy the call's file into its destination
 *
 * @param[in] c  the call
 * @returns ml_copy_range_within()'s result
 */
static int copy_source(struct case_call *c)
{
    return (int) ml_copy_range_within(c->volume, c->fp, 0, c->out, 0,
                                      SERVER_COPY, SIZE_MAX);
}

/*!
 * @brief Open the call's path for reading
 *
 * @param[in,out] c  the call, whose out receives the fork
 * @returns ml_open()'s result
 */
static int open_path(struct case_call *c)
{
    return ml_open(c->volume, c->path, O_RDONLY, &c->out);
}

/*!
 * @brief Open the call's path for reading and writing
 *
 * @param[in,out] c  the call, whose out receives the fork
 * @returns ml_open()'s result
 */
static int open_writing(struct case_call *c)
{
    return ml_open(c->volume, c->path, O_RDWR, &c->out);
}

/*!
 * @brief Take the call's server off the list
 *
 * @param[in] c  the call
 * @returns afp_server_remove()'s result
 */
static int remove_server(struct case_call *c)
{
    return afp_server_remove(c->server);
}

/*!
 * @brief Reconnect the call's server
 *
 * @param[in] c  the call
 * @returns afp_server_reconnect()'s result
 */
static int reconnect(struct case_call *c)
{
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    return afp_server_reconnect(c->server, mesg, &len, sizeof(mesg));
}

/*!
 * @brief Suspend the call's server
 *
 * @param[in] c  the call
 * @returns afp_server_suspend()'s result
 */
static int suspend(struct case_call *c)
{
    return afp_server_suspend(c->server);
}

/*!
 * @brief Resume the call's server
 *
 * @param[in] c  the call
 * @returns afp_server_resume()'s result
 */
static int resume(struct case_call *c)
{
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    return afp_server_resume(c->server, mesg, &len, sizeof(mesg));
}

/*!
 * @brief Unmount the call's volume as the command does, which a suspend refuses
 *
 * @param[in] c  the call
 * @returns afp_unmount_volume()'s result
 */
static int unmount_refusable(struct case_call *c)
{
    return afp_unmount_volume(c->volume, 1);
}

/*!
 * @brief Unmount the call's volume as FUSE's own end, which no suspend refuses
 *
 * @param[in] c  the call
 * @returns afp_unmount_volume()'s result
 */
static int unmount_final(struct case_call *c)
{
    return afp_unmount_volume(c->volume, 0);
}

/*!
 * @brief Land what the call's server's files hold, as the exit does
 *
 * @param[in] c  the call
 * @returns afp_server_exit_drain()'s result
 */
static int exit_drain(struct case_call *c)
{
    return afp_server_exit_drain(c->server);
}

/*!
 * @brief Wait for the unmounts of the call's server under way
 *
 * @param[in] c  the call
 * @returns 0
 */
static int await_unmounts(struct case_call *c)
{
    afp_server_await_unmounts(c->server);
    return 0;
}

/*!
 * @brief End the connection of the server's current generation
 *
 * @param[in] c  the call
 * @returns 0
 */
static int disconnect(struct case_call *c)
{
    loop_disconnect(c->server);
    return 0;
}

/*!
 * @brief Drop the session from the server's side and await its end's store
 *
 * @param[in,out] fake  the fake server
 * @returns 0, or -1 at the dead wait
 */
static int drop_live_session(struct afp_fake_server *fake)
{
    unsigned int woke = point_count(AFPC_POINT_END_WOKE);
    afp_fake_server_drop(fake);
    return point_await(AFPC_POINT_END_WOKE, woke + 1);
}

/*!
 * @brief Hold the fake server's next request of its held command again
 *
 * @param[in,out] fake  the fake server, whose last hold was let go
 */
static void hold_again(struct afp_fake_server *fake)
{
    pthread_mutex_lock(&fake->hold_mutex);
    fake->held = 0;
    fake->released = 0;
    pthread_mutex_unlock(&fake->hold_mutex);
}

/*!
 * @brief Drop a live session and start a reconnect the fake server holds
 *
 * @param[in,out] fake  the fake server, holding the next afpLogin
 * @param[in,out] r     the reconnect's call, its server set
 * @returns 0, or -1
 */
static int start_held_reconnect(struct afp_fake_server *fake,
                                struct case_call *r)
{
    if (drop_live_session(fake) != 0 || start_case_call(r, reconnect) != 0) {
        return -1;
    }

    return afp_fake_server_wait_held(fake);
}

/* The case's warnings and errors, each ended by '\n', under points_lock */
static char case_log[8192];
/* Whether the case's log keeps INFO lines too */
static int case_log_info;
/* answer_unmount()'s answer, and whether it waits first for an exit's wait;
 * under points_lock */
static int unmount_answer;
static int unmount_awaits_exit;
static int unmount_saw_exit;

/*!
 * @brief Keep a warning or an error of the library for the case to read
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the message's level
 * @param[in] message   the message
 */
static void keep_log_line(void *priv, enum logtypes logtype, int loglevel,
                          const char *message)
{
    size_t used;
    (void) priv;
    (void) logtype;

    if (loglevel > (__atomic_load_n(&case_log_info, __ATOMIC_ACQUIRE)
                    ? LOG_INFO : LOG_WARNING)
            || __atomic_load_n(&front_end_unmounts, __ATOMIC_ACQUIRE)) {
        return;
    }

    pthread_mutex_lock(&points_lock);
    used = strlen(case_log);

    if (used < sizeof(case_log) - 1) {
        snprintf(case_log + used, sizeof(case_log) - used, "%s\n", message);
    }

    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Whether the case's log holds a text
 *
 * @param[in] text  the text
 * @returns 1 where it does
 */
static int was_logged(const char *text)
{
    int found;
    pthread_mutex_lock(&points_lock);
    found = strstr(case_log, text) != NULL;
    pthread_mutex_unlock(&points_lock);
    return found;
}

/*!
 * @brief Answer a front end's unmount as the case sets, or note what it finds
 *
 * @param[in] volume  the volume
 * @returns the case's answer, 0 unless set
 */
static int answer_unmount(struct afp_volume *volume)
{
    int awaits;
    int answer;

    if (__atomic_load_n(&front_end_unmounts, __ATOMIC_ACQUIRE)) {
        return note_unmount(volume);
    }

    pthread_mutex_lock(&points_lock);
    awaits = unmount_awaits_exit;
    pthread_mutex_unlock(&points_lock);

    if (awaits) {
        int saw = point_await(AFPC_POINT_UNMOUNTS_WAIT, 1) == 0;
        pthread_mutex_lock(&points_lock);
        unmount_saw_exit = saw;
        pthread_mutex_unlock(&points_lock);
    }

    pthread_mutex_lock(&points_lock);
    answer = unmount_answer;
    pthread_mutex_unlock(&points_lock);
    return answer;
}

/*!
 * @brief Set what the front end's unmount answers, and whether it waits first
 *
 * @param[in] answer  the answer
 * @param[in] awaits  1 to wait for the exit's wait first
 */
static void set_unmount_answer(int answer, int awaits)
{
    pthread_mutex_lock(&points_lock);
    unmount_answer = answer;
    unmount_awaits_exit = awaits;
    unmount_saw_exit = 0;
    case_log[0] = '\0';
    pthread_mutex_unlock(&points_lock);
}

/*!
 * @brief Wait until a case's call has returned or a point holds a thread
 *
 * @param[in] point  the point
 * @param[in] c      the call
 * @returns 0 once either has, -1 at the dead wait
 */
static int point_await_or_return(enum afpc_point point,
                                 const struct case_call *c)
{
    struct timespec dead;
    int waited = 0;
    int ret;
    clock_gettime(CLOCK_REALTIME, &dead);
    dead.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&points_lock);

    while (!c->returned && !point_holding[point] && waited == 0) {
        waited = pthread_cond_timedwait(&points_cond, &points_lock, &dead);
    }

    ret = c->returned || point_holding[point] ? 0 : -1;
    pthread_mutex_unlock(&points_lock);
    return ret;
}

/*!
 * @brief Whether a case's call has returned
 *
 * @param[in] c  the call
 * @returns 1 where it has
 */
static int case_call_returned(const struct case_call *c)
{
    int returned;
    pthread_mutex_lock(&points_lock);
    returned = c->returned;
    pthread_mutex_unlock(&points_lock);
    return returned;
}

/*!
 * @brief Wait for a volume's pending start, as a foreground stop does
 *
 * @param[in] c  the call
 * @returns 0
 */
static int await_start(struct case_call *c)
{
    afp_volume_await_start(c->volume);
    return 0;
}

/*!
 * @brief Write the call's bytes to its file, as a FUSE write does
 *
 * @param[in] c  the call
 * @returns ml_write()'s result
 */
static int write_bytes(struct case_call *c)
{
    return ml_write(c->volume, c->data, c->size, c->offset, 0, c->fp);
}

/*!
 * @brief Flush the call's file to the server's disk, as fsync(2) does
 *
 * @param[in] c  the call
 * @returns ml_fsync()'s result
 */
static int fsync_file(struct case_call *c)
{
    return ml_fsync(c->volume, c->fp);
}

/*!
 * @brief Send what the call's file holds, as close(2)'s FLUSH does
 *
 * @param[in] c  the call
 * @returns ml_flush()'s result
 */
static int flush_file(struct case_call *c)
{
    return ml_flush(c->fp);
}

/* The bytes read_back() read */
static char read_bytes[16];

/*!
 * @brief Read 16 bytes of the call's file at its offset, as a FUSE read does
 *
 * @param[in] c  the call
 * @returns ml_read()'s result
 */
static int read_back(struct case_call *c)
{
    int eof = 0;
    return ml_read(c->volume, read_bytes, sizeof(read_bytes), c->offset, c->fp,
                   &eof);
}

/*!
 * @brief Connect as a guest and attach the volume, with no file open
 *
 * @param[in]  fake    a listening fake server
 * @param[out] volume  the attached volume
 * @returns the connected server, held for the case
 */
static struct afp_server *open_volume_only(struct afp_fake_server *fake,
                                           struct afp_volume **volume)
{
    struct afp_file_info *fp;
    struct afp_server *server = open_session(fake, volume, &fp);
    ml_close(*volume, fp);
    fork_record_put(fp);
    afp_server_hold(server);
    return server;
}

/*!
 * @brief Remove a case's held server, if still listed, and stop the fake server
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the server, held, which the call releases
 */
static void end_case_session(struct afp_fake_server *fake,
                             struct afp_server *server)
{
    (void) afp_server_remove(server);
    afp_server_release(server);
    afp_fake_server_stop_listening(fake);
}

/* The fake server's file, into which FPWriteExt writes */
static unsigned char file_bytes[512U * 1024U];
/* A held write's bytes, and the quantum of a session that writes behind */
#define HELD_BYTES 4096U
#define WRITE_QUANTUM (32U * 1024U)

/*!
 * @brief Mount the fake server's volume to write behind, and open its file
 *
 * The caller zeroes the fake and sets its other fields first.
 *
 * @param[in,out] fake    the fake server
 * @param[out]    volume  receives the volume
 * @param[out]    fp      receives the file, which writes behind
 * @returns the connected server, held for the case
 */
static struct afp_server *mount_writing(struct afp_fake_server *fake,
                                        struct afp_volume **volume,
                                        struct afp_file_info **fp)
{
    struct afp_server *server;
    memset(file_bytes, 0, sizeof(file_bytes));
    fake->status_flags |= FAKE_FLAGS;
    fake->session_quantum = WRITE_QUANTUM;
    fake->written = file_bytes;
    fake->written_room = sizeof(file_bytes);
    CHECK(afp_fake_server_listen(fake) == 0);
    server = afp_fake_server_mount(fake, 0, 4, 1, "/file", volume, fp);
    CHECK(server != NULL);
    /* An open writes behind only with no locking: the file opens again. */
    ml_close(*volume, *fp);
    fork_record_put(*fp);
    (*volume)->extra_flags |= VOLUME_EXTRA_FLAGS_NO_LOCKING;
    CHECK(ml_open(*volume, "/file", O_RDWR, fp) == 0);
    CHECK((*fp)->writes_behind);
    afp_server_hold(server);
    return server;
}

/*!
 * @brief Hold bytes on a fork whose send the live connection refuses finally
 *
 * @param[in,out] volume  the fork's volume
 * @param[in,out] fp      the fork, which writes behind
 * @param[in]     at      where the bytes go
 * @param[in]     seed    their pattern
 * @returns ml_write()'s result
 */
static int hold_bytes(struct afp_volume *volume, struct afp_file_info *fp,
                      off_t at, unsigned int seed)
{
    char data[HELD_BYTES];
    int ret;

    for (unsigned int i = 0; i < sizeof(data); i++) {
        data[i] = (char)(seed + i * 7U);
    }

    refuse_sends(fp);
    ret = ml_write(volume, data, sizeof(data), at, 0, fp);
    refuse_sends(NULL);
    return ret;
}

/*!
 * @brief Whether the fake server's file holds hold_bytes()'s bytes
 *
 * @param[in] at    where they went
 * @param[in] seed  their pattern
 * @returns 1 where every byte is there
 */
static int held_bytes_landed(off_t at, unsigned int seed)
{
    for (unsigned int i = 0; i < HELD_BYTES; i++) {
        if (file_bytes[at + i] != (unsigned char)(seed + i * 7U)) {
            return 0;
        }
    }

    return 1;
}

/*!
 * @brief The mark's first taker, unmount or suspend, refuses the other at once
 *
 * @param[in] unmount_first  1 to let the unmount go first
 */
static void utest_the_first_take_refuses_the_second(int unmount_first)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call unmounter;
    struct case_call sleeper;
    struct case_call late;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&unmounter, 0, sizeof(unmounter));
    unmounter.server = server;
    unmounter.volume = volume;
    sleeper = unmounter;
    late = unmounter;
    point_arm(AFPC_POINT_UNMOUNT_TAKE);
    CHECK(start_case_call(&unmounter, unmount_refusable) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNT_TAKE, 0) == 0);
    point_arm(AFPC_POINT_SUSPEND_TAKE);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_TAKE, 0) == 0);

    if (unmount_first) {
        point_arm(AFPC_POINT_DETACH_FREED);
        point_release(AFPC_POINT_UNMOUNT_TAKE);
        CHECK(point_await(AFPC_POINT_DETACH_FREED, 0) == 0);
        point_release(AFPC_POINT_SUSPEND_TAKE);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -1);
        CHECK(start_case_call(&late, suspend) == 0);
        CHECK(join_case_call(&late) == 0 && late.result == -1);
        point_release(AFPC_POINT_DETACH_FREED);
        CHECK(join_case_call(&unmounter) == 0 && unmounter.result == 0);
        CHECK(volume->attached == AFP_VOLUME_DETACHED);
        CHECK(afp_fake_server_count(&fake, afpZzzzz) == 0);
    } else {
        point_release(AFPC_POINT_SUSPEND_TAKE);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        point_release(AFPC_POINT_UNMOUNT_TAKE);
        CHECK(join_case_call(&unmounter) == 0
              && unmounter.result == AFP_UNMOUNT_SUSPENDING);
        CHECK(volume->mounted == AFP_VOLUME_MOUNTED
              && volume->attached == AFP_VOLUME_ATTACHED);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
        CHECK(afp_server_is_suspended(server) && !afpc_dsi_is_ending(server));
    }

    end_case_session(&fake, server);
}

/*!
 * @brief Beside a suspend or an unmount, an unmount command fails, saying which
 *
 * @param[in] under_way  1 for the leg beside an unmount held after its swap
 */
static void utest_an_unmount_beside_a_suspend(int under_way)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call command;
    struct case_call final;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&command, 0, sizeof(command));
    command.server = server;
    command.volume = volume;
    final = command;
    sleeper = command;

    if (under_way) {
        point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(start_case_call(&final, unmount_final) == 0);
        CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
        CHECK(start_case_call(&command, unmount_refusable) == 0);
        CHECK(join_case_call(&command) == 0
              && command.result == AFP_UNMOUNT_UNDER_WAY);
        point_release(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(join_case_call(&final) == 0 && final.result == 0);
    } else {
        CHECK(start_case_call(&sleeper, suspend) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(start_case_call(&command, unmount_refusable) == 0);
        CHECK(join_case_call(&command) == 0
              && command.result == AFP_UNMOUNT_SUSPENDING);
        CHECK(volume->mounted == AFP_VOLUME_MOUNTED);
        CHECK(start_case_call(&final, unmount_final) == 0);
        CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
        CHECK(!case_call_returned(&final));
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
        CHECK(join_case_call(&final) == 0 && final.result == 0);
        CHECK(afp_server_is_suspended(server));
    }

    CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED
          && volume->attached == AFP_VOLUME_DETACHED);
    end_case_session(&fake, server);
}

/*!
 * @brief A refusable unmount that FUSE's destroy met unmounts as unrefusable
 */
static void utest_a_refused_unmount_fuse_left_unmounts(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call command;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&command, 0, sizeof(command));
    command.server = server;
    command.volume = volume;
    sleeper = command;
    point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
    CHECK(start_case_call(&command, unmount_refusable) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    /* As afp_destroy() does where it meets UNMOUNTING */
    pthread_mutex_lock(&volume->startup_mutex);
    volume->destroyed_while_unmounting = 1;
    pthread_mutex_unlock(&volume->startup_mutex);
    point_release(AFPC_POINT_UNMOUNT_SWAPPED);
    CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(join_case_call(&command) == 0 && command.result == 0);
    CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED
          && volume->attached == AFP_VOLUME_DETACHED);
    end_case_session(&fake, server);
}

/*!
 * @brief A stop that loses its swap to a refusable unmount command is not lost
 *
 * @param[in] restore_first  1 for the leg whose stop is held at its lost swap
 *                           until the command has restored and returned
 */
static void utest_a_stop_beside_a_refused_unmount_unmounts(int restore_first)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call command;
    struct case_call sleeper;
    struct case_call stop;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&command, 0, sizeof(command));
    command.server = server;
    command.volume = volume;
    sleeper = command;
    stop = command;
    point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
    CHECK(start_case_call(&command, unmount_refusable) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);

    if (restore_first) {
        point_arm(AFPC_POINT_UNMOUNT_LOST);
        CHECK(start_case_call(&stop, unmount_final) == 0);
        CHECK(point_await(AFPC_POINT_UNMOUNT_LOST, 0) == 0);
        point_release(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(join_case_call(&command) == 0
              && command.result == AFP_UNMOUNT_SUSPENDING);
        CHECK(volume->mounted == AFP_VOLUME_MOUNTED);
        point_release(AFPC_POINT_UNMOUNT_LOST);
        CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
        CHECK(!case_call_returned(&stop));
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
        CHECK(join_case_call(&stop) == 0 && stop.result == 0);
    } else {
        CHECK(start_case_call(&stop, unmount_final) == 0);
        CHECK(join_case_call(&stop) == 0
              && stop.result == AFP_UNMOUNT_UNDER_WAY);
        point_release(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
        CHECK(join_case_call(&command) == 0 && command.result == 0);
    }

    CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED
          && volume->attached == AFP_VOLUME_DETACHED);
    end_case_session(&fake, server);
}

#ifdef HAVE_LIBFUSE
/*!
 * @brief End the call's volume as FUSE's destroy callback does
 *
 * @param[in] c  the call
 * @returns 0
 */
static int destroy_fuse(struct case_call *c)
{
    afp_destroy(c->volume);
    return 0;
}

/*!
 * @brief FUSE's end beside a refused unmount command is not lost, in each order
 *
 * @param[in] order  0: the command swaps first; 1: the destroy's swap is lost
 *                   to it; 2: lost, and the command's restore comes first
 */
static void utest_fuse_end_beside_a_refused_unmount(int order)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call command;
    struct case_call destroy;
    struct case_call sleeper;
    struct case_call *last;
    int busy;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&command, 0, sizeof(command));
    command.server = server;
    command.volume = volume;
    destroy = command;
    sleeper = command;
    last = order == 2 ? &destroy : &command;
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);

    if (order == 0) {
        point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(start_case_call(&command, unmount_refusable) == 0);
        CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
        point_arm(AFPC_POINT_DESTROY_CLEARED);
        CHECK(start_case_call(&destroy, destroy_fuse) == 0);
        CHECK(point_await(AFPC_POINT_DESTROY_CLEARED, 0) == 0);
        busy = pthread_mutex_trylock(&volume->startup_mutex);

        if (busy == 0) {
            pthread_mutex_unlock(&volume->startup_mutex);
        }

        CHECK(busy == EBUSY);
        point_release(AFPC_POINT_DESTROY_CLEARED);
        CHECK(join_case_call(&destroy) == 0);
        /* No swap: the command's unmount is left to end FUSE's. */
        CHECK(point_count(AFPC_POINT_UNMOUNT_LOST) == 0);
        point_release(AFPC_POINT_UNMOUNT_SWAPPED);
    } else {
        point_arm(AFPC_POINT_UNMOUNT_SWAP);
        CHECK(start_case_call(&destroy, destroy_fuse) == 0);
        CHECK(point_await(AFPC_POINT_UNMOUNT_SWAP, 0) == 0);
        point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
        CHECK(start_case_call(&command, unmount_refusable) == 0);
        CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
        point_arm(AFPC_POINT_UNMOUNT_LOST);
        point_release(AFPC_POINT_UNMOUNT_SWAP);
        CHECK(point_await(AFPC_POINT_UNMOUNT_LOST, 0) == 0);

        if (order == 1) {
            point_release(AFPC_POINT_UNMOUNT_LOST);
            CHECK(join_case_call(&destroy) == 0);
            point_release(AFPC_POINT_UNMOUNT_SWAPPED);
        } else {
            point_release(AFPC_POINT_UNMOUNT_SWAPPED);
            CHECK(join_case_call(&command) == 0
                  && command.result == AFP_UNMOUNT_SUSPENDING);
            point_release(AFPC_POINT_UNMOUNT_LOST);
        }
    }

    CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(join_case_call(last) == 0 && last->result == 0);
    CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED
          && volume->attached == AFP_VOLUME_DETACHED);
    end_case_session(&fake, server);
}
#endif

/* The status text take_status() wrote */
static char status_text[8192];

/*!
 * @brief Take the call's server's status text, as the status command does
 *
 * @param[in] c  the call
 * @returns afp_status_server()'s answer
 */
static int take_status(struct case_call *c)
{
    int len = sizeof(status_text);
    return afp_status_server(c->server, status_text, &len);
}

/*!
 * @brief A status races no store of the mount's counts, and names them once set
 *
 * Nothing orders the status after the stores: ThreadSanitizer sees them meet.
 */
static void utest_a_status_beside_the_mounts_counts(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call status;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    memset(&status, 0, sizeof(status));
    status.server = server;
    CHECK(start_case_call(&status, take_status) == 0);
    CHECK(ml_start_deferred_sender(volume, 4, 2, 1) == 0);
    CHECK(join_case_call(&status) == 0 && status.result > 0);
    CHECK(take_status(&status) > 0
          && strstr(status_text, "    readahead: 4 requests\n")
          && strstr(status_text, "    writebehind: 2 requests\n"));
    end_case_session(&fake, server);
}

/*!
 * @brief FUSE's end waits once for the clear beside a suspend's drain
 *
 * @param[in] full  1 for a ring of two places that two held requests fill: the
 *                  drain's sends wait for places
 */
static void utest_fuse_end_waits_once_beside_a_drain(int full)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *forks[3];
    struct afp_call asks[2];
    struct afp_dirent e[2];
    struct case_call final;
    struct case_call sleeper;
    unsigned int places;
    memset(&fake, 0, sizeof(fake));
    fake.hold = full ? 0 : afpZzzzz;
    fake.replay_cache = (uint8_t) full;
    fake.replay_cache_size = full ? 2 : 0;
    /* Three files of their own: no writer's gate drains another */
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &forks[0]);
    CHECK(ml_open(volume, "/b", O_RDWR, &forks[1]) == 0);
    CHECK(ml_open(volume, "/c", O_RDWR, &forks[2]) == 0);

    for (unsigned int i = 0; i < 3; i++) {
        CHECK(hold_bytes(volume, forks[i], (off_t) i * 65536, 50U + i)
              == (int) HELD_BYTES);
    }

    points_reset();
    hold_acts(1);
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    sleeper.volume = volume;
    final = sleeper;

    if (full) {
        pthread_mutex_lock(&fake.hold_mutex);
        fake.hold = afpGetFileDirParms;
        pthread_mutex_unlock(&fake.hold_mutex);

        for (unsigned int i = 0; i < 2; i++) {
            CHECK(afp_getfiledirparms_ask(volume, AFP_ROOT_DID, kFPNodeIDBit,
                                          kFPNodeIDBit, "file", &asks[i],
                                          &e[i]) == 0);
        }

        CHECK(afp_fake_server_wait_held(&fake) == 0);
        places = point_count(AFPC_POINT_PLACE_WAIT);
        point_arm(AFPC_POINT_SUSPEND_ASLEEP);
        CHECK(start_case_call(&sleeper, suspend) == 0);
        CHECK(point_await(AFPC_POINT_PLACE_WAIT, places + 1) == 0);
        CHECK(start_case_call(&final, unmount_final) == 0);
        CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
        afp_fake_server_release(&fake);
        /* The replies' places woke the drain alone: the clear ends the wait. */
        CHECK(point_await(AFPC_POINT_SUSPEND_ASLEEP, 0) == 0);
        CHECK(point_count(AFPC_POINT_CLEAR_WAIT) == 1);
        point_release(AFPC_POINT_SUSPEND_ASLEEP);
    } else {
        point_arm(AFPC_POINT_BEHIND_SEND);
        CHECK(start_case_call(&sleeper, suspend) == 0);
        CHECK(point_await(AFPC_POINT_BEHIND_SEND, 0) == 0);
        CHECK(start_case_call(&final, unmount_final) == 0);
        CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
        point_release(AFPC_POINT_BEHIND_SEND);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(point_count(AFPC_POINT_CLEAR_WAIT) == 1);
        afp_fake_server_release(&fake);
    }

    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(join_case_call(&final) == 0 && final.result == 0);

    for (unsigned int i = 0; i < 3; i++) {
        CHECK(held_bytes_landed((off_t) i * 65536, 50U + i));
    }

    for (unsigned int i = 0; full && i < 2; i++) {
        CHECK(afp_call_wait(&asks[i]) == 0);
    }

    hold_acts(0);
    /* The unmount freed the three files' records. */
    end_case_session(&fake, server);
}

/*!
 * @brief The exit's store wakes FUSE's end waiting for a suspend's clear
 */
static void utest_the_exits_store_wakes_an_unmount(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call exiter;
    struct case_call final;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    exiter.volume = volume;
    final = exiter;
    sleeper = exiter;
    point_arm(AFPC_POINT_EXIT_STORE);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORE, 0) == 0);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(start_case_call(&final, unmount_final) == 0);
    CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
    point_release(AFPC_POINT_EXIT_STORE);
    CHECK(point_await(AFPC_POINT_UNMOUNT_TOOK, 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(join_case_call(&final) == 0 && final.result == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief A refused suspend clears only its own name: the mark stays the exit's
 */
static void utest_a_suspends_clear_leaves_the_exits_name(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call exiter;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpZzzzz;
    fake.refuse = afpZzzzz;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    sleeper = exiter;
    point_arm(AFPC_POINT_EXIT_STORE);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORE, 0) == 0);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    point_release(AFPC_POINT_EXIT_STORE);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -1);
    CHECK(afpc_dsi_is_ending(server)
          && afpc_dsi_ending_name(server) == DSI_ENDING_EXIT);
    end_case_session(&fake, server);
}

/*!
 * @brief The exit hook's second wait waits for an unmount begun after its first
 */
static void utest_the_second_wait_waits_for_a_later_unmount(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call final;
    struct case_call waiter;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&final, 0, sizeof(final));
    final.server = server;
    final.volume = volume;
    waiter = final;
    afp_server_await_unmounts(server);
    point_arm(AFPC_POINT_UNMOUNT_SWAPPED);
    CHECK(start_case_call(&final, unmount_final) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNT_SWAPPED, 0) == 0);
    CHECK(start_case_call(&waiter, await_unmounts) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNTS_WAIT, 1) == 0);
    CHECK(!case_call_returned(&waiter));
    point_release(AFPC_POINT_UNMOUNT_SWAPPED);
    CHECK(join_case_call(&final) == 0 && final.result == 0);
    CHECK(join_case_call(&waiter) == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief A pending start's end wakes each of two waits for it once
 */
static void utest_a_starts_end_wakes_every_wait(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call waiters[2];
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    pthread_mutex_lock(&volume->startup_mutex);
    afp_volume_start_begun(volume);
    pthread_mutex_unlock(&volume->startup_mutex);

    for (int i = 0; i < 2; i++) {
        memset(&waiters[i], 0, sizeof(waiters[i]));
        waiters[i].volume = volume;
        CHECK(start_case_call(&waiters[i], await_start) == 0);
    }

    CHECK(point_await(AFPC_POINT_START_WAIT, 2) == 0);
    /* As both signallers do, inside their hold of startup_mutex */
    pthread_mutex_lock(&volume->startup_mutex);
    afp_volume_start_ended(volume);
    pthread_mutex_unlock(&volume->startup_mutex);

    for (int i = 0; i < 2; i++) {
        CHECK(join_case_call(&waiters[i]) == 0);
    }

    CHECK(point_count(AFPC_POINT_START_WAIT) == 2);
    end_case_session(&fake, server);
}

/*!
 * @brief Under the exit's name, the hook's unmount detaches and logs out
 */
static void utest_the_hooks_unmount_goes_on_after_the_exit(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    CHECK(afp_server_exit_drain(server) == 0);
    CHECK(afp_unmount_volume(volume, 0) == 0);
    CHECK(volume->attached == AFP_VOLUME_DETACHED);
    /* The logout's half-close returned once the server ended the connection,
     * after its read of FPLogout. */
    CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit on a sleeping session names itself in the ending mark
 */
static void utest_an_exit_names_itself_on_a_sleeping_session(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    CHECK(afp_server_suspend(server) == 0);
    CHECK(afp_server_exit_drain(server) == 0);
    CHECK(afpc_dsi_ending_name(server) == DSI_ENDING_EXIT);
    end_case_session(&fake, server);
}

/*!
 * @brief A resume another overtakes finds it awake, leaving no reconnect taken
 */
static void utest_a_resume_beside_another_finds_it_awake(void)
{
    struct case_call late;
    struct case_call writer;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    memset(&late, 0, sizeof(late));
    late.server = server;
    writer = late;
    writer.volume = volume;
    writer.fp = fp;
    point_arm(AFPC_POINT_RESUME_READ);
    CHECK(start_case_call(&late, resume) == 0);
    CHECK(point_await(AFPC_POINT_RESUME_READ, 0) == 0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    point_release(AFPC_POINT_RESUME_READ);
    CHECK(join_case_call(&late) == 0 && late.result == -1);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(!afp_server_reconnect_is_in_progress(server));
    CHECK(drop_live_session(&fake) == 0);
    CHECK(start_case_call(&writer, write_16) == 0);
    CHECK(join_case_call(&writer) == 0 && writer.result == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief A resume of a live session holds no write beside it
 */
static void utest_a_resume_of_a_live_session_holds_no_send(void)
{
    struct case_call r;
    struct case_call writer;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    points_reset();
    memset(&r, 0, sizeof(r));
    r.server = server;
    writer = r;
    writer.volume = volume;
    writer.fp = fp;
    point_arm(AFPC_POINT_RESUME_READ);
    CHECK(start_case_call(&r, resume) == 0);
    CHECK(point_await_or_return(AFPC_POINT_RESUME_READ, &r) == 0);
    CHECK(start_case_call(&writer, write_16) == 0);
    CHECK(join_case_call(&writer) == 0 && writer.result == 0);
    CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
    point_release(AFPC_POINT_RESUME_READ);
    CHECK(join_case_call(&r) == 0 && r.result == -1);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief Of two resumes at once, the second fails, the flag left to the first
 *
 * @param[in] between  1 to hold the second between its flag's read and its
 *                     try-begin, the first's login refused
 */
static void utest_two_resumes_at_once(int between)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call first;
    struct case_call second;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpLogin;
    fake.hold_skip = 1;

    if (between) {
        fake.refuse = afpLogin;
        fake.refuse_skip = 1;
    }

    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    memset(&first, 0, sizeof(first));
    first.server = server;
    second = first;

    if (between) {
        point_arm(AFPC_POINT_RESUME_READ);
        CHECK(start_case_call(&second, resume) == 0);
        CHECK(point_await(AFPC_POINT_RESUME_READ, 0) == 0);
    }

    CHECK(start_case_call(&first, resume) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);

    if (between) {
        point_release(AFPC_POINT_RESUME_READ);
    } else {
        CHECK(start_case_call(&second, resume) == 0);
    }

    CHECK(join_case_call(&second) == 0 && second.result == -1);
    CHECK(!afp_server_is_suspended(server));
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&first) == 0 && first.result == between);
    CHECK(afp_server_is_suspended(server) == between);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    end_case_session(&fake, server);
}

/*!
 * @brief A resume in a suspend's tail fails with no login, the session asleep
 */
static void utest_a_resume_in_a_suspends_tail_fails(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call sleeper;
    struct case_call reader;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    points_reset();
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    reader = sleeper;
    reader.volume = volume;
    reader.fp = fp;
    point_arm(AFPC_POINT_SUSPEND_ASLEEP);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_ASLEEP, 0) == 0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 1);
    CHECK(afp_server_is_suspended(server));
    CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
    point_release(AFPC_POINT_SUSPEND_ASLEEP);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(afp_server_is_suspended(server));
    CHECK(start_case_call(&reader, read_16) == 0);
    CHECK(join_case_call(&reader) == 0 && reader.result == -EIO);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
    len = 0;
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief A resume under the exit's name is refused, the session left asleep
 */
static void utest_a_resume_under_the_exits_name_sleeps_on(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call exiter;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    point_arm(AFPC_POINT_EXIT_STORED);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORED, 0) == 0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 1);
    CHECK(afp_server_is_suspended(server));
    CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
    point_release(AFPC_POINT_EXIT_STORED);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit waits for an unmount under way to land its bytes or be refused
 *
 * @param[in] refused  1 for the front end's refusal
 */
static void utest_an_exit_waits_for_an_unmount_under_way(int refused)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call exiter;
    struct case_call final;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();

    if (!refused) {
        CHECK(hold_bytes(volume, fp, 0, 1) == (int) HELD_BYTES);
    }

    set_unmount_answer(refused ? -1 : 0, 1);
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    exiter.volume = volume;
    final = exiter;
    CHECK(start_case_call(&final, unmount_final) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNT_TOOK, 1) == 0);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(join_case_call(&final) == 0 && final.result == (refused ? -1 : 0));
    CHECK(unmount_saw_exit);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    set_unmount_answer(0, 0);

    if (refused) {
        CHECK(volume->mounted == AFP_VOLUME_MOUNTED
              && volume->attached == AFP_VOLUME_ATTACHED);
        ml_close(volume, fp);
        fork_record_put(fp);
    } else {
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        CHECK(held_bytes_landed(0, 1));
    }

    end_case_session(&fake, server);
}

/*!
 * @brief An unmount losing held bytes marks the loss before an exit's wait ends
 */
static void utest_an_unmount_that_lost_bytes_marks_it_first(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call final;
    struct case_call waiter;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    (void) afp_bytes_lost_take();
    CHECK(hold_bytes(volume, fp, 0, 2) == (int) HELD_BYTES);
    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(drop_live_session(&fake) == 0);
    memset(&final, 0, sizeof(final));
    final.server = server;
    final.volume = volume;
    waiter = final;
    point_arm(AFPC_POINT_DETACH_FREED);
    point_arm(AFPC_POINT_DETACHED);
    CHECK(start_case_call(&final, unmount_final) == 0);
    CHECK(point_await(AFPC_POINT_DETACH_FREED, 0) == 0);
    CHECK(start_case_call(&waiter, await_unmounts) == 0);
    CHECK(point_await(AFPC_POINT_UNMOUNTS_WAIT, 1) == 0);
    CHECK(!case_call_returned(&waiter));
    point_release(AFPC_POINT_DETACH_FREED);
    CHECK(join_case_call(&waiter) == 0);
    CHECK(afp_bytes_lost_take() == 1);
    CHECK(point_await(AFPC_POINT_DETACHED, 0) == 0);
    point_release(AFPC_POINT_DETACHED);
    CHECK(join_case_call(&final) == 0 && final.result == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain that a drop after its store fails marks the bytes lost
 */
static void utest_an_exit_that_lost_bytes_marks_it(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call exiter;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    (void) afp_bytes_lost_take();
    CHECK(hold_bytes(volume, fp, 0, 3) == (int) HELD_BYTES);
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    point_arm(AFPC_POINT_EXIT_STORED);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORED, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_EXIT_STORED);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == -EIO);
    CHECK(afp_bytes_lost_take() == 1);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit reconnects a dropped session once for held bytes, else not
 *
 * @param[in] held  1 for bytes held
 */
static void utest_an_exit_reconnects_for_held_bytes(int held)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();

    if (held) {
        CHECK(hold_bytes(volume, fp, 0, 4) == (int) HELD_BYTES);
    }

    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_exit_drain(server) == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 1U + (unsigned int) held);
    CHECK(!held || held_bytes_landed(0, 4));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain errs at a forgotten fork, the file named in the log
 */
static void utest_an_exit_reaches_a_forgotten_fork(void)
{
    static const char lost[] = "File 'file': written bytes not acknowledged "
                               "before the new session";
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    set_unmount_answer(0, 0);
    CHECK(hold_bytes(volume, fp, 0, 5) == (int) HELD_BYTES);
    hold_acts(1);
    /* The server refuses a token it did not give: a new session. */
    server->token.data[0] ^= 1;
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(volume->forgotten_forks == fp);
    CHECK(afp_server_exit_drain(server) == -EIO);
    CHECK(was_logged(lost));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit waiting on a failed suspend reconnects once, landing the bytes
 */
static void utest_an_exit_after_a_failed_suspend_lands_the_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call exiter;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 6) == (int) HELD_BYTES);
    hold_acts(1);
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    sleeper = exiter;
    point_arm(AFPC_POINT_BEHIND_SEND);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_BEHIND_SEND, 0) == 0);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_BEHIND_SEND);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(held_bytes_landed(0, 6));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief FUSE's end waiting on a failed suspend reconnects and lands the bytes
 */
static void utest_an_unmount_after_a_failed_suspend_lands_the_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call final;
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 7) == (int) HELD_BYTES);
    hold_acts(1);
    memset(&final, 0, sizeof(final));
    final.server = server;
    final.volume = volume;
    sleeper = final;
    point_arm(AFPC_POINT_BEHIND_SEND);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_BEHIND_SEND, 0) == 0);
    CHECK(start_case_call(&final, unmount_final) == 0);
    CHECK(point_await(AFPC_POINT_CLEAR_WAIT, 1) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_BEHIND_SEND);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    CHECK(join_case_call(&final) == 0 && final.result == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(held_bytes_landed(0, 7));
    hold_acts(0);
    end_case_session(&fake, server);
}

/*!
 * @brief A writer that takes its turn after the exit's store writes through
 */
static void utest_a_writer_after_the_exits_store_writes_through(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call writer;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    point_arm(AFPC_POINT_BEHIND_TURN);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_BEHIND_TURN, 0) == 0);
    CHECK(afp_server_exit_drain(server) == 0);
    waits = point_count(AFPC_POINT_CALL_WAIT);
    point_release(AFPC_POINT_BEHIND_TURN);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(point_await(AFPC_POINT_CALL_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain that leaves bytes held errs and logs the file
 */
static void utest_an_exit_logs_a_file_left_holding_bytes(void)
{
    static const char left[] = "File 'file': written bytes not sent before "
                               "the exit";
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    set_unmount_answer(0, 0);
    CHECK(hold_bytes(volume, fp, 0, 8) == (int) HELD_BYTES);
    refuse_sends(fp);
    CHECK(afp_server_exit_drain(server) == -EIO);
    CHECK(was_logged(left));
    refuse_sends(NULL);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A suspend's drain at a forgotten fork logs it and gives its entry back
 */
static void utest_a_suspend_reaches_a_forgotten_fork(void)
{
    static const char lost[] = "File 'file': written bytes not acknowledged "
                               "before the new session";
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    set_unmount_answer(0, 0);
    CHECK(hold_bytes(volume, fp, 0, 9) == (int) HELD_BYTES);
    hold_acts(1);
    server->token.data[0] ^= 1;
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(afp_server_suspend(server) == 0);
    CHECK(rings_behind_taken(server) == 0);
    CHECK(was_logged(lost));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A suspend whose drain fails leaves the session awake and unmarked
 */
static void utest_a_failed_suspend_leaves_the_session_awake(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call sleeper;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 10) == (int) HELD_BYTES);
    hold_acts(1);
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    point_arm(AFPC_POINT_BEHIND_SEND);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_BEHIND_SEND, 0) == 0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == -1);
    refuse_sends(fp);
    point_release(AFPC_POINT_BEHIND_SEND);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    refuse_sends(NULL);
    CHECK(!afp_server_is_suspended(server) && !afpc_dsi_is_ending(server));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Close the call's file, as a FUSE release does
 *
 * @param[in] c  the call
 * @returns ml_close()'s result
 */
static int close_file(struct case_call *c)
{
    return ml_close(c->volume, c->fp);
}

/* reconnect_then_read()'s steps: reconnected, and the case's go; under
 * points_lock */
static int reconnected_first;
static int read_may_go;

/*!
 * @brief Reconnect, then read 16 bytes on the same thread once the case says
 *
 * @param[in] c  the call
 * @returns read_16()'s result, or the reconnect's where it fails
 */
static int reconnect_then_read(struct case_call *c)
{
    int rc = reconnect(c);
    pthread_mutex_lock(&points_lock);
    reconnected_first = 1;
    pthread_cond_broadcast(&points_cond);

    while (!read_may_go) {
        pthread_cond_wait(&points_cond, &points_lock);
    }

    pthread_mutex_unlock(&points_lock);
    return rc != 0 ? rc : read_16(c);
}

/*!
 * @brief Keep an unsent close for the next reconnect, as on a sleeping session
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the session's server
 * @param[in,out] volume  the file's volume
 * @param[in,out] fp      the file, which the call releases
 */
static void keep_a_close(struct afp_fake_server *fake,
                         struct afp_server *server, struct afp_volume *volume,
                         struct afp_file_info *fp)
{
    afpc_dsi_store_suspended(server);
    CHECK(drop_live_session(fake) == 0);
    CHECK(ml_close(volume, fp) == -EIO);
    fork_record_put(fp);
    (void) afpc_dsi_take_suspended(server);
    CHECK(server->num_unclosed_forks == 1);
}

/*!
 * @brief A reconnect's kept close at its connection's end is refused at once
 */
static void utest_a_kept_close_waits_for_no_end(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reconnecter;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    afp_server_hold(server);
    keep_a_close(&fake, server, volume, fp);
    points_reset();
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    point_arm(AFPC_POINT_RECONNECT_CLOSES);
    CHECK(start_case_call(&reconnecter, reconnect) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_CLOSES, 0) == 0);
    point_arm_any(AFPC_POINT_END_RING);
    afp_fake_server_drop(&fake);
    CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
    point_release(AFPC_POINT_RECONNECT_CLOSES);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == 0);
    point_release(AFPC_POINT_END_RING);
    CHECK(point_await(AFPC_POINT_END_WOKE, 1) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
    CHECK(server->num_unclosed_forks == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief A reconnect sends its kept closes inside its hold, before its end
 */
static void utest_the_reconnect_sends_its_kept_closes(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reconnecter;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpCloseFork;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    afp_server_hold(server);
    keep_a_close(&fake, server, volume, fp);
    points_reset();
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    CHECK(start_case_call(&reconnecter, reconnect) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(afp_server_reconnect_is_in_progress(server));
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief On a deny-write volume a reopen beside a reconnect meets no kept close
 */
static void utest_a_reopen_meets_no_kept_close(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reconnecter;
    struct case_call opener;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.deny_conflicts = 1;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    afp_server_hold(server);
    keep_a_close(&fake, server, volume, fp);
    volume->extra_flags |= VOLUME_EXTRA_FLAGS_DENY_WRITE;
    points_reset();
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    opener = reconnecter;
    opener.volume = volume;
    opener.path = "/file";
    point_arm(AFPC_POINT_RECONNECT_CLOSES);
    CHECK(start_case_call(&reconnecter, reconnect) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_CLOSES, 0) == 0);
    CHECK(start_case_call(&opener, open_writing) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
    point_arm(AFPC_POINT_RECONNECT_ENDED);
    point_release(AFPC_POINT_RECONNECT_CLOSES);
    CHECK(point_await(AFPC_POINT_RECONNECT_ENDED, 0) == 0);
    CHECK(join_case_call(&opener) == 0 && opener.result == 0);
    point_release(AFPC_POINT_RECONNECT_ENDED);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    ml_close(volume, opener.out);
    fork_record_put(opener.out);
    end_case_session(&fake, server);
}

/*!
 * @brief A gated close kept beside a reconnect goes out at that reconnect's end
 *
 * @param[in] found_up  1 for the reconnect that finds the connection up
 */
static void utest_a_close_kept_beside_a_reconnect_leaves_at_its_end(
    int found_up)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call closer;
    struct case_call reconnecter;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int closes;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    /* The mount's reopen closed the file once. */
    closes = afp_fake_server_count(&fake, afpCloseFork);
    points_reset();
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    afp_fake_server_refuse(&fake, afpLogin);
    /* Its own reconnect fails: the bytes held, its gate set */
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp) == (int) sizeof(data));
    CHECK(fp->gated);
    afp_fake_server_refuse(&fake, 0);
    memset(&closer, 0, sizeof(closer));
    closer.server = server;
    closer.volume = volume;
    closer.fp = fp;
    reconnecter = closer;

    if (found_up) {
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        point_arm(AFPC_POINT_RECONNECT_BEGUN);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(point_await(AFPC_POINT_RECONNECT_BEGUN, 0) == 0);
        CHECK(start_case_call(&closer, close_file) == 0);
        CHECK(join_case_call(&closer) == 0 && closer.result == -EIO);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == closes);
        point_release(AFPC_POINT_RECONNECT_BEGUN);
    } else {
        point_arm(AFPC_POINT_SEND_FIRST_TEST);
        CHECK(start_case_call(&closer, close_file) == 0);
        CHECK(point_await(AFPC_POINT_SEND_FIRST_TEST, 0) == 0);
        point_arm(AFPC_POINT_RECONNECT_CLOSED);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(point_await(AFPC_POINT_RECONNECT_CLOSED, 0) == 0);
        point_release(AFPC_POINT_SEND_FIRST_TEST);
        CHECK(join_case_call(&closer) == 0 && closer.result == -EIO);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == closes);
        point_release(AFPC_POINT_RECONNECT_CLOSED);
    }

    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == closes + 1);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
    fork_record_put(fp);
    hold_acts(0);
    end_case_session(&fake, server);
}

/*!
 * @brief Once its reconnect ends, a thread waits beside the next reconnect
 */
static void utest_a_reconnects_end_clears_its_owner(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reader;
    struct case_call second;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpLogin;
    fake.hold_skip = 2;
    fake.read_file = 1;
    fake.data_length = 16;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    points_reset();
    reconnected_first = 0;
    read_may_go = 0;
    memset(&reader, 0, sizeof(reader));
    reader.server = server;
    reader.volume = volume;
    reader.fp = fp;
    second = reader;
    CHECK(drop_live_session(&fake) == 0);
    CHECK(start_case_call(&reader, reconnect_then_read) == 0);
    pthread_mutex_lock(&points_lock);

    while (!reconnected_first) {
        pthread_cond_wait(&points_cond, &points_lock);
    }

    pthread_mutex_unlock(&points_lock);
    CHECK(start_held_reconnect(&fake, &second) == 0);
    pthread_mutex_lock(&points_lock);
    read_may_go = 1;
    pthread_cond_broadcast(&points_cond);
    pthread_mutex_unlock(&points_lock);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&second) == 0 && second.result == 0);
    CHECK(join_case_call(&reader) == 0 && reader.result == 16);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief A writer's reconnect after the sender's finds the connection up
 *
 * @param[in] after_begin  1 to hold the writer after its try-begin
 */
static void utest_a_writer_finds_the_senders_reconnect_up(int after_begin)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct afp_file_info *third = NULL;
    struct dsi_post *post;
    struct case_call writer;
    struct case_call beside;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &fp);
    CHECK(ml_open(volume, "/other", O_RDWR, &other) == 0);

    if (after_begin) {
        CHECK(ml_open(volume, "/third", O_RDWR, &third) == 0);
    }

    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 14) == (int) HELD_BYTES);
    hold_acts(1);
    post = &fp->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    CHECK(drop_live_session(&fake) == 0);
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = other;
    writer.data = data;
    writer.size = sizeof(data);
    writer.offset = 65536;
    beside = writer;
    beside.fp = third;
    beside.offset = 131072;
    point_arm(AFPC_POINT_SEND_RECONNECTS);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_SEND_RECONNECTS, 0) == 0);
    hold_acts(0);
    /* The deferred sender's reconnect connected and sent the held run. */
    CHECK(afp_fake_server_wait_held(&fake) == 0);

    if (after_begin) {
        unsigned int waits = point_count(AFPC_POINT_AWAIT_WAIT);
        point_arm(AFPC_POINT_RECONNECT_BEGUN);
        point_release(AFPC_POINT_SEND_RECONNECTS);
        CHECK(point_await(AFPC_POINT_RECONNECT_BEGUN, 0) == 0);
        CHECK(start_case_call(&beside, write_bytes) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
        point_release(AFPC_POINT_RECONNECT_BEGUN);
    } else {
        point_release(AFPC_POINT_SEND_RECONNECTS);
    }

    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    afp_fake_server_release(&fake);

    if (after_begin) {
        CHECK(join_case_call(&beside) == 0
              && beside.result == (int) sizeof(data));
        CHECK(!third->gated);
        CHECK(ml_flush(third) == 0);
    }

    CHECK(ml_flush(fp) == 0 && ml_flush(other) == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(fp->failure == 0 && held_bytes_landed(0, 14));
    ml_close(volume, fp);
    fork_record_put(fp);
    ml_close(volume, other);
    fork_record_put(other);

    if (third) {
        ml_close(volume, third);
        fork_record_put(third);
    }

    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain waits for a sender's reconnect begun before its store
 */
static void utest_an_exit_drains_beside_the_senders_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *p;
    struct afp_file_info *q;
    struct dsi_post *post;
    struct case_call exiter;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &p);
    /* Opened after p: at the open list's head */
    CHECK(ml_open(volume, "/q", O_RDWR, &q) == 0);
    points_reset();
    CHECK(hold_bytes(volume, p, 0, 15) == (int) HELD_BYTES);
    CHECK(hold_bytes(volume, q, 65536, 16) == (int) HELD_BYTES);
    hold_acts(1);
    post = &p->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    post = &q->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    point_arm(AFPC_POINT_EXIT_STORE);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORE, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    hold_acts(0);
    /* The deferred sender's reconnect, for p, passed its refusals. */
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    point_release(AFPC_POINT_EXIT_STORE);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&exiter) == 0 && exiter.result == 0);
    CHECK(held_bytes_landed(0, 15) && held_bytes_landed(65536, 16));
    ml_close(volume, p);
    fork_record_put(p);
    ml_close(volume, q);
    fork_record_put(q);
    end_case_session(&fake, server);
}

/*!
 * @brief A shutdown notice writes through before its FPGetSrvrMsg's answer
 */
static void utest_a_notice_with_a_message_writes_through_first(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    /* The login's message is answered. */
    fake.hold = afpGetSrvrMsg;
    fake.hold_skip = 1;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    afp_fake_server_notice(&fake, afpGetSrvrParms,
                           AFPATTN_SHUTDOWN | AFPATTN_MESG);
    CHECK(afp_getsrvrparms(server) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(afp_server_writes_through(server));
    afp_fake_server_release(&fake);
    CHECK(point_await(AFPC_POINT_END_WOKE, 1) == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief A notice's drain reconnects at a drop; its end keeps that connection
 */
static void utest_a_notices_drain_keeps_its_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    unsigned int quiet;
    unsigned int woke;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 17) == (int) HELD_BYTES);
    point_arm_any(AFPC_POINT_NOTICE_DRAIN);
    afp_fake_server_notice(&fake, afpGetSrvrParms, 0);
    CHECK(afp_getsrvrparms(server) == 0);
    CHECK(point_await(AFPC_POINT_NOTICE_DRAIN, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_arm_any(AFPC_POINT_NOTICE_END);
    point_release(AFPC_POINT_NOTICE_DRAIN);
    CHECK(point_await(AFPC_POINT_NOTICE_END, 0) == 0);
    CHECK(held_bytes_landed(0, 17));
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    quiet = point_count(AFPC_POINT_END_QUIET);
    woke = point_count(AFPC_POINT_END_WOKE);
    point_release(AFPC_POINT_NOTICE_END);
    CHECK(point_await(AFPC_POINT_END_QUIET, quiet + 1) == 0);
    CHECK(point_count(AFPC_POINT_END_WOKE) == woke);
    CHECK(server->connect_state == SERVER_STATE_CONNECTED);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A notice in a reconnect's login keeps its gate past the connected end
 */
static void utest_a_notice_during_a_reconnect_keeps_its_gate(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct case_call reconnecter;
    struct case_call writer;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &fp);
    CHECK(ml_open(volume, "/other", O_RDWR, &other) == 0);
    points_reset();
    CHECK(drop_live_session(&fake) == 0);
    afp_fake_server_notice(&fake, afpLogin, 0);
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    writer = reconnecter;
    writer.volume = volume;
    writer.fp = other;
    writer.data = data;
    writer.size = sizeof(data);
    point_arm(AFPC_POINT_RECONNECT_CLOSES);
    point_arm_any(AFPC_POINT_NOTICE_END);
    CHECK(start_case_call(&reconnecter, reconnect) == 0);
    CHECK(point_await(AFPC_POINT_NOTICE_END, 0) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_CLOSES, 0) == 0);
    point_release(AFPC_POINT_RECONNECT_CLOSES);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    point_release(AFPC_POINT_NOTICE_END);
    CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
    CHECK(other->failure == 0);
    afp_fake_server_release(&fake);
    ml_close(volume, fp);
    fork_record_put(fp);
    ml_close(volume, other);
    fork_record_put(other);
    end_case_session(&fake, server);
}

/*!
 * @brief After a notice's end, writes go through until a reconnect connects
 */
static void utest_a_failed_reconnect_after_a_notice_writes_through(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call writer;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    /* As afpd refuses every login from its SIGUSR1 */
    fake.refusal = kFPServerGoingDown;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    /* Held, as the notice's end fails a call still unanswered. */
    point_arm_any(AFPC_POINT_NOTICE_END);
    afp_fake_server_notice(&fake, afpGetSrvrParms, 0);
    CHECK(afp_getsrvrparms(server) == 0);
    CHECK(point_await(AFPC_POINT_NOTICE_END, 0) == 0);
    point_release(AFPC_POINT_NOTICE_END);
    CHECK(point_await(AFPC_POINT_END_WOKE, 1) == 0);
    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 1);
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp) == -EIO);
    afp_fake_server_refuse(&fake, 0);
    len = 0;
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    afp_fake_server_release(&fake);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/* The forks a volume-wide drain takes past its stack's 64 */
#define MANY_FORKS 65

/*!
 * @brief Open many forks, each of its own file, holding bytes at its own offset
 *
 * @param[in,out] volume  the volume, which writes behind
 * @param[out]    forks   receives the forks
 */
static void hold_on_many_forks(struct afp_volume *volume,
                               struct afp_file_info *forks[MANY_FORKS])
{
    for (unsigned int i = 0; i < MANY_FORKS; i++) {
        char path[16];
        snprintf(path, sizeof(path), "/f%u", i);
        CHECK(ml_open(volume, path, O_RDWR, &forks[i]) == 0);
        CHECK(hold_bytes(volume, forks[i], (off_t) i * HELD_BYTES, 20 + i)
              == (int) HELD_BYTES);
    }
}

/*!
 * @brief A suspend's drain lands 65 forks' held bytes before its FPZzzzz
 */
static void utest_a_suspend_drains_past_64_forks(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[MANY_FORKS];
    struct case_call sleeper;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &fp);
    hold_on_many_forks(volume, forks);
    points_reset();
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    /* The record's 64 commands are too few: the drain's sends counted */
    CHECK(point_count(AFPC_POINT_BEHIND_SEND) == MANY_FORKS);

    for (unsigned int i = 0; i < MANY_FORKS; i++) {
        CHECK(held_bytes_landed((off_t) i * HELD_BYTES, 20 + i));
    }

    afp_fake_server_release(&fake);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);

    for (unsigned int i = 0; i < MANY_FORKS; i++) {
        ml_close(volume, forks[i]);
        fork_record_put(forks[i]);
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A drain that has no array for 65 forks counts as bytes held
 *
 * @param[in] leg  0 for the suspend, 1 for the exit, 2 for the unmount
 */
static void utest_a_drain_without_its_array(int leg)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *forks[MANY_FORKS];
    memset(&fake, 0, sizeof(fake));
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    (void) afp_bytes_lost_take();
    hold_on_many_forks(volume, forks);
    pthread_mutex_lock(&points_lock);
    point_failing_arrays = 1;
    pthread_mutex_unlock(&points_lock);

    if (leg == 2) {
        CHECK(afp_unmount_volume(volume, 0) == MANY_FORKS);
        CHECK(volume->open_forks == NULL);
        CHECK(afp_bytes_lost_take() == 1);
    } else {
        if (leg == 0) {
            CHECK(afp_server_suspend(server) == -EIO);
            CHECK(!afp_server_is_suspended(server));
        } else {
            CHECK(afp_server_exit_drain(server) == -EIO);
            CHECK(afp_bytes_lost_take() == 1);
        }

        refuse_sends(NULL);
        pthread_mutex_lock(&points_lock);
        point_failing_arrays = 0;
        pthread_mutex_unlock(&points_lock);

        for (unsigned int i = 0; i < MANY_FORKS; i++) {
            ml_close(volume, forks[i]);
            fork_record_put(forks[i]);
        }

        ml_close(volume, fp);
        fork_record_put(fp);
    }

    (void) afp_bytes_lost_take();
    end_case_session(&fake, server);
}

/*!
 * @brief An exit counts each failed fork: an error, the loss marked
 *
 * @param[in] forgotten  1 for the fork a new session forgot holding bytes
 */
static void utest_an_exit_counts_failed_forks(int forgotten)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    (void) afp_bytes_lost_take();
    hold_acts(1);

    if (forgotten) {
        CHECK(hold_bytes(volume, fp, 0, 18) == (int) HELD_BYTES);
        server->token.data[0] ^= 1;
        CHECK(drop_live_session(&fake) == 0);
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(ml_write(volume, data, sizeof(data), HELD_BYTES, 0, fp) == -EIO);
    } else {
        afp_fake_server_refuse(&fake, afpWriteExt);
        CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp)
              == (int) sizeof(data));
        CHECK(ml_flush(fp) == -EACCES);
        afp_fake_server_refuse(&fake, 0);
        CHECK(afp_server_suspend(server) == 0);
    }

    CHECK(afp_server_exit_drain(server) == -EIO);
    CHECK(afp_bytes_lost_take() == 1);
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A forgotten fork whose writes were all answered loses nothing
 *
 * @param[in] exits  1 for the exit in place of the unmount
 */
static void utest_an_answered_forgotten_fork_loses_nothing(int exits)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    (void) afp_bytes_lost_take();
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp) == (int) sizeof(data));
    CHECK(ml_flush(fp) == 0);
    hold_acts(1);
    server->token.data[0] ^= 1;
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp) == -EIO);

    if (exits) {
        CHECK(afp_server_exit_drain(server) == 0);
        ml_close(volume, fp);
        fork_record_put(fp);
    } else {
        CHECK(afp_unmount_volume(volume, 0) == 0);
    }

    CHECK(afp_bytes_lost_take() == 0);
    hold_acts(0);
    end_case_session(&fake, server);
}

/*!
 * @brief Writes beside a notice that returned their count land; after it, EIO
 */
static void utest_a_stream_beside_a_notice_lands_what_returned(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    unsigned int woke;
    unsigned int returned = 0;
    memset(&fake, 0, sizeof(fake));
    fake.refusal = kFPServerGoingDown;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    point_arm_any(AFPC_POINT_NOTICE_END);
    afp_fake_server_notice(&fake, afpWriteExt, 0);

    for (unsigned int i = 0; i < 8; i++) {
        memset(data, (int)(0x30 + i), sizeof(data));

        if (ml_write(volume, data, sizeof(data), (off_t) i * HELD_BYTES, 0, fp)
                == (int) sizeof(data)) {
            returned |= 1U << i;
        }
    }

    CHECK(point_await(AFPC_POINT_NOTICE_END, 0) == 0);
    CHECK(ml_flush(fp) == 0);
    afp_fake_server_refuse(&fake, afpLogin);
    woke = point_count(AFPC_POINT_END_WOKE);
    point_release(AFPC_POINT_NOTICE_END);
    CHECK(point_await(AFPC_POINT_END_WOKE, woke + 1) == 0);

    for (unsigned int i = 0; i < 8; i++) {
        CHECK(!(returned & (1U << i))
              || file_bytes[i * HELD_BYTES] == (unsigned char)(0x30 + i));
    }

    CHECK(ml_write(volume, data, sizeof(data), 8 * HELD_BYTES, 0, fp) == -EIO);
    afp_fake_server_refuse(&fake, 0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief The server's port's posts so far
 *
 * @param[in] server  the server
 * @returns the posts linked
 */
static uint64_t port_posts(struct afp_server *server)
{
    uint64_t posts;
    pthread_mutex_lock(&server->ring.lock);
    posts = server->port.posts;
    pthread_mutex_unlock(&server->ring.lock);
    return posts;
}

/*!
 * @brief A write beside a failed resume returns its count, landing at the next
 */
static void utest_a_write_beside_a_failed_resume_lands_later(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call waker;
    struct case_call writer;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int answers;
    uint64_t posts;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_writing(&fake, &volume, &fp);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    afp_fake_server_refuse(&fake, afpLogin);
    memset(&waker, 0, sizeof(waker));
    waker.server = server;
    writer = waker;
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    memset(data, 0x5a, sizeof(data));
    CHECK(start_case_call(&waker, resume) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    posts = port_posts(server);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&waker) == 0 && waker.result == 1);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(port_posts(server) == posts);
    CHECK(afp_server_is_suspended(server));
    afp_fake_server_refuse(&fake, 0);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(file_bytes[0] == 0x5a && file_bytes[HELD_BYTES - 1] == 0x5a);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A writer that saw a suspend's mark writes through: EIO once asleep
 */
static void utest_a_writer_that_saw_the_mark_writes_through(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call sleeper;
    struct case_call writer;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpZzzzz;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    writer = sleeper;
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    point_arm(AFPC_POINT_WRITES_THROUGH);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_WRITES_THROUGH, 0) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(!afpc_dsi_is_ending(server) && afp_server_is_suspended(server));
    point_release(AFPC_POINT_WRITES_THROUGH);
    CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A drain waits for a writer held before its fork's first entry
 *
 * @param[in] exits  1 for the exit in place of the suspend
 */
static void utest_a_drain_waits_for_a_writer_with_no_entry(int exits)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call drainer;
    struct case_call writer;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(&drainer, 0, sizeof(drainer));
    drainer.server = server;
    writer = drainer;
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    memset(data, 0x6b, sizeof(data));
    point_arm(AFPC_POINT_WRITES_THROUGH);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_WRITES_THROUGH, 0) == 0);
    CHECK(start_case_call(&drainer, exits ? exit_drain : suspend) == 0);
    CHECK(point_await(AFPC_POINT_TURN_WAIT, 1) == 0);
    point_release(AFPC_POINT_WRITES_THROUGH);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(join_case_call(&drainer) == 0 && drainer.result == 0);
    CHECK(file_bytes[0] == 0x6b && file_bytes[HELD_BYTES - 1] == 0x6b);

    if (!exits) {
        unsigned int written = UINT32_MAX;
        unsigned int zzz = UINT32_MAX;
        pthread_mutex_lock(&fake.lock);

        for (unsigned int i = 0; i < fake.ncommands; i++) {
            written = fake.commands[i] == afpWriteExt ? i : written;
            zzz = fake.commands[i] == afpZzzzz ? i : zzz;
        }

        pthread_mutex_unlock(&fake.lock);
        CHECK(written < zzz && zzz != UINT32_MAX);
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Where a command first comes in the fake server's record
 *
 * @param[in] fake     the fake server
 * @param[in] command  the command
 * @returns its index, or UINT32_MAX where it is not there or the record of 64
 *          has filled
 */
static unsigned int first_recorded(struct afp_fake_server *fake,
                                   uint8_t command)
{
    unsigned int at = UINT32_MAX;
    pthread_mutex_lock(&fake->lock);

    for (unsigned int i = 0; fake->ncommands < sizeof(fake->commands)
            && at == UINT32_MAX && i < fake->ncommands; i++) {
        at = fake->commands[i] == command ? i : at;
    }

    pthread_mutex_unlock(&fake->lock);
    return at;
}

/*!
 * @brief An unmount beside a failed reconnect retries, then tells of held bytes
 */
static void utest_an_unmount_beside_a_reconnect_tells_of_held_bytes(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reconnecter;
    struct case_call unmounter;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    set_unmount_answer(0, 0);
    CHECK(hold_bytes(volume, fp, 0, 17) == (int) HELD_BYTES);
    afp_fake_server_refuse(&fake, afpLogin);
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    unmounter = reconnecter;
    unmounter.volume = volume;
    CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    CHECK(start_case_call(&unmounter, unmount_refusable) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 1);
    CHECK(join_case_call(&unmounter) == 0 && unmounter.result == 1);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 2);
    end_case_session(&fake, server);
}

/*!
 * @brief Held bytes reconnect once an act; a later reconnect posts what is left
 */
static void utest_held_bytes_reconnect_once_an_act(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *held;
    struct afp_file_info *sent;
    struct dsi_post *post;
    unsigned int attempts;
    unsigned int answers;
    unsigned int takes;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    server = mount_writing(&fake, &volume, &held);
    CHECK(ml_open(volume, "/sent", O_RDWR, &sent) == 0);
    points_reset();
    CHECK(hold_bytes(volume, held, 0, 18) == (int) HELD_BYTES);
    CHECK(ml_write(volume, data, sizeof(data), 65536, 0, sent)
          == (int) sizeof(data));
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    hold_acts(1);
    post = &held->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(drop_live_session(&fake) == 0);
    attempts = point_count(AFPC_POINT_RECONNECT_ATTEMPT);
    takes = point_count(AFPC_POINT_PORT_TAKE);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_PORT_TAKE, takes + 1) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == attempts + 1);
    afp_fake_server_refuse(&fake, 0);
    afp_fake_server_release(&fake);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    CHECK(afp_getsrvrparms(server) == 0);
    /* The second file's failed write and the held bytes' landed one */
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 2) == 0);
    CHECK(held_bytes_landed(0, 18));
    CHECK(ml_close(volume, held) == 0);
    fork_record_put(held);
    /* The second file's write ended with its connection. */
    CHECK(ml_close(volume, sent) == -EIO);
    fork_record_put(sent);
    end_case_session(&fake, server);
}

/*!
 * @brief A suspend reconnects a dropped session, then has the server sleep
 */
static void utest_a_suspend_reconnects_a_dropped_session(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_suspend(server) == 0);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
    CHECK(afp_fake_server_count(&fake, afpZzzzz) == 1);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief A flush for held bytes reconnects past an unanswered continue
 *
 * The new session took the file's fork with its bytes.
 */
static void utest_a_flush_reconnects_past_an_unanswered_continue(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call flusher;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpDisconnectOldSession;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 19) == (int) HELD_BYTES);
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    memset(&flusher, 0, sizeof(flusher));
    flusher.volume = volume;
    flusher.fp = fp;
    CHECK(start_case_call(&flusher, fsync_file) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    /* Once the continue's write has restarted the clock, its wait runs out
     * at once, as at DSI_REPLY_WAIT. */
    CHECK(point_await(AFPC_POINT_SEND_WRITTEN,
                      point_count(AFPC_POINT_SEND_RESERVED)) == 0);
    ring_backdate(server, DSI_REPLY_WAIT);
    signal_main_thread();
    CHECK(join_case_call(&flusher) == 0 && flusher.result == -EIO);
    CHECK(server->stats.commands[afpLogout] == 1);
    CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
    CHECK(__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
          == SERVER_STATE_CONNECTED);
    afp_fake_server_release(&fake);
    hold_acts(0);
    CHECK(ml_close(volume, fp) == -EIO);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A suspend waits out another thread's reconnect, which lands the bytes
 */
static void utest_a_suspend_waits_for_another_threads_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call asker;
    struct case_call sleeper;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    unsigned int waits;
    unsigned int written;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpDisconnectOldSession;
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 20) == (int) HELD_BYTES);
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    memset(&asker, 0, sizeof(asker));
    asker.server = server;
    sleeper = asker;
    CHECK(start_case_call(&asker, ask_params) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    /* Held after its wait: the asker's request goes before the mark */
    point_arm(AFPC_POINT_SUSPEND_TAKE);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&asker) == 0 && asker.result == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_TAKE, 0) == 0);
    point_release(AFPC_POINT_SUSPEND_TAKE);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == 0);
    CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
    CHECK(afp_fake_server_count(&fake, afpZzzzz) == 1);
    written = first_recorded(&fake, afpWriteExt);
    CHECK(first_recorded(&fake, afpDisconnectOldSession) < written
          && written < first_recorded(&fake, afpZzzzz));
    CHECK(held_bytes_landed(0, 20));
    hold_acts(0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(ml_close(volume, fp) == 0);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A suspend beside a failed resume finds it asleep and connects nothing
 */
static void utest_a_suspend_beside_a_failed_resume_finds_it_asleep(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call waker;
    struct case_call sleeper;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    unsigned int logins;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpDisconnectOldSession;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    logins = afp_fake_server_count(&fake, afpLogin);
    memset(&waker, 0, sizeof(waker));
    waker.server = server;
    sleeper = waker;
    CHECK(start_case_call(&waker, resume) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    /* The connection ends under the resume's hand-over. */
    afp_fake_server_drop(&fake);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&waker) == 0 && waker.result == 1);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -1);
    CHECK(__atomic_load_n(&server->connect_state, __ATOMIC_ACQUIRE)
          == SERVER_STATE_DISCONNECTED);
    CHECK(afp_server_is_suspended(server));
    CHECK(afp_fake_server_count(&fake, afpLogin) == logins + 1);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief Mount the volume writing behind, with a second file of its own node ID
 *
 * The caller zeroes the fake and sets its other fields first.
 *
 * @param[in,out] fake    the fake server
 * @param[in]     path    the second file's path
 * @param[out]    volume  receives the volume
 * @param[out]    fp      receives the mount's file
 * @param[out]    other   receives the second file
 * @returns the connected server, held for the case
 */
static struct afp_server *mount_two(struct afp_fake_server *fake,
                                    const char *path,
                                    struct afp_volume **volume,
                                    struct afp_file_info **fp,
                                    struct afp_file_info **other)
{
    struct afp_server *server;
    fake->file_params = 1;
    fake->params_cnid = 7;
    fake->cnid_by_name = 1;
    server = mount_writing(fake, volume, fp);
    CHECK(ml_open(*volume, path, O_RDWR, other) == 0);
    points_reset();
    set_unmount_answer(0, 0);
    return server;
}

/*!
 * @brief An unmount tells of bytes its own reconnect's new session took
 */
static void utest_an_unmount_tells_of_bytes_a_new_session_took(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *held;
    struct case_call unmounter;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpDisconnectOldSession;
    fake.refusal = kFPMiscErr;
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/held", &volume, &fp, &held);
    CHECK(hold_bytes(volume, held, 0, 21) == (int) HELD_BYTES);
    CHECK(drop_live_session(&fake) == 0);
    memset(&unmounter, 0, sizeof(unmounter));
    unmounter.volume = volume;
    CHECK(start_case_call(&unmounter, unmount_refusable) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    afp_fake_server_release(&fake);
    /* The unmount frees both records the new session left. */
    CHECK(join_case_call(&unmounter) == 0 && unmounter.result == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief An unmount tells of a file whose written bytes the server refused
 */
static void utest_an_unmount_tells_of_refused_bytes(void)
{
    static char data[16];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *refused;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpWriteExt;
    server = mount_two(&fake, "/refused", &volume, &fp, &refused);
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, refused)
          == (int) sizeof(data));
    /* The unmount frees the records of both open files. */
    CHECK(afp_unmount_volume(volume, 1) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief An unmount tells of a write its connection failed before a new session
 */
static void utest_an_unmount_tells_of_a_write_its_connection_failed(void)
{
    static char data[16];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *sent;
    const struct afp_file_info *listed;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpWriteExt;
    fake.refuse = afpDisconnectOldSession;
    fake.refusal = kFPMiscErr;
    server = mount_two(&fake, "/sent", &volume, &fp, &sent);
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, sent)
          == (int) sizeof(data));
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    afp_fake_server_release(&fake);
    /* The flush takes the write's failure; the next request makes the new
     * session, and fails as the old one's. */
    CHECK(ml_fsync(volume, sent) == -EIO);
    CHECK(afp_fake_server_count(&fake, afpSyncFork) == 0);
    CHECK(afp_getsrvrparms(server) != 0);
    pthread_mutex_lock(&volume->open_forks_mutex);
    listed = volume->open_forks;
    pthread_mutex_unlock(&volume->open_forks_mutex);
    CHECK(listed == NULL);
    /* Its last unmount's removal ends the deferred sender's hold. */
    CHECK(afp_unmount_volume(volume, 1) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief An unmount tells of no file closed since a new session took it
 */
static void utest_an_unmount_tells_of_no_file_closed_since(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *held;
    const struct afp_file_info *listed;
    struct case_call asker;
    memset(&fake, 0, sizeof(fake));
    fake.refuse = afpDisconnectOldSession;
    fake.refusal = kFPMiscErr;
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/held", &volume, &fp, &held);
    CHECK(hold_bytes(volume, held, 0, 22) == (int) HELD_BYTES);
    CHECK(drop_live_session(&fake) == 0);
    memset(&asker, 0, sizeof(asker));
    asker.server = server;
    CHECK(start_case_call(&asker, ask_params) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    afp_fake_server_release(&fake);
    /* The request that makes the new session fails as the old one's. */
    CHECK(join_case_call(&asker) == 0 && asker.result != 0);
    pthread_mutex_lock(&volume->open_forks_mutex);
    listed = volume->open_forks;
    pthread_mutex_unlock(&volume->open_forks_mutex);
    CHECK(listed == NULL);
    CHECK(ml_close(volume, held) == -EIO);
    fork_record_put(held);
    CHECK(afp_unmount_volume(volume, 1) == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief A read on a failing session asks none ahead, and tries one reconnect
 */
static void utest_a_window_that_cannot_ask_asks_none_ahead(void)
{
    static char bytes[32768];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    unsigned int attempts;
    int eof = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.read_file = 1;
    fake.data_length = 8U << 20;
    fake.file_params = 1;
    fake.params_cnid = 7;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = afp_fake_server_mount(&fake, 4, 0, 1, "/away", &volume, &fp);
    CHECK(server != NULL);
    points_reset();

    /* 64 KiB read in a row: the read after them opens a window. */
    for (int i = 0; i < 2; i++) {
        CHECK(ml_read(volume, bytes, sizeof(bytes),
                      (off_t) i * (off_t) sizeof(bytes), fp, &eof)
              == (int) sizeof(bytes));
    }

    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(drop_live_session(&fake) == 0);
    attempts = point_count(AFPC_POINT_RECONNECT_ATTEMPT);
    CHECK(ml_read(volume, bytes, sizeof(bytes), 2 * (off_t) sizeof(bytes),
                  fp, &eof) == -EIO);
    CHECK(await_port(server) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == attempts + 1);
    afp_fake_server_refuse(&fake, 0);
    CHECK(ml_close(volume, fp) == 0);
    fork_record_put(fp);
    afp_server_remove(server);
    afp_fake_server_stop_listening(&fake);
}

/*!
 * @brief A file a copy reopens in a new session is listed and tended
 */
static void utest_a_file_a_copy_reopens_is_listed_and_tended(void)
{
    static char data[16];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *target;
    const struct afp_file_info *listed;
    struct case_call copier;
    unsigned int answers;
    uint64_t sent;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSupportsCopyfile;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.data_length = SERVER_COPY;
    server = mount_writing(&fake, &volume, &fp);
    CHECK(ml_open(volume, "/target", O_WRONLY | O_CREAT, &target) == 0);
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
    fake.hold = afpCopyFile;
    target->size = 0;
    points_reset();
    memset(&copier, 0, sizeof(copier));
    copier.volume = volume;
    copier.fp = fp;
    copier.out = target;
    CHECK(start_case_call(&copier, copy_source) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    afp_server_next_session_generation(server);
    forget_open_forks(volume);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&copier) == 0 && copier.result == (int) SERVER_COPY);
    CHECK(afp_fake_server_count(&fake, afpCopyFile) == 1);
    pthread_mutex_lock(&volume->open_forks_mutex);
    listed = volume->open_forks;
    pthread_mutex_unlock(&volume->open_forks_mutex);
    CHECK(listed == target && volume->writable_forks == 1);
    hold_again(&fake);
    fake.hold = afpWriteExt;
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, target)
          == (int) sizeof(data));
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(ml_write(volume, data, sizeof(data), sizeof(data), 0, target)
          == (int) sizeof(data));
    pthread_mutex_lock(&server->send_mutex);
    sent = server->stats.commands[afpWriteExt];
    pthread_mutex_unlock(&server->send_mutex);
    /* The second write's bytes are held. */
    CHECK(sent == 1);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    afp_fake_server_release(&fake);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 2) == 0);
    CHECK(afp_fake_server_count(&fake, afpWriteExt) == 2);
    CHECK(ml_close(volume, target) == 0);
    fork_record_put(target);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Hold bytes and have the sender's send reconnect, its login held
 *
 * The caller sets the fake's hold of the login past the mount's.
 *
 * @param[in,out] fake    the fake server
 * @param[in,out] server  the connected server
 * @param[in,out] volume  the file's volume
 * @param[in,out] fp      the file, which writes behind
 * @param[in]     seed    the held bytes' pattern
 */
static void start_senders_reconnect(struct afp_fake_server *fake,
                                    struct afp_server *server,
                                    struct afp_volume *volume,
                                    struct afp_file_info *fp,
                                    unsigned int seed)
{
    struct dsi_post *post;
    CHECK(hold_bytes(volume, fp, 0, seed) == (int) HELD_BYTES);
    hold_acts(1);
    post = &fp->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    CHECK(drop_live_session(fake) == 0);
    hold_acts(0);
    CHECK(afp_fake_server_wait_held(fake) == 0);
}

/*!
 * @brief A read during the sender's reconnect waits, then reads the bytes
 */
static void utest_a_read_waits_for_the_senders_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *reading;
    struct case_call reader;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    fake.read_file = 1;
    fake.read_pattern = 1;
    fake.data_length = 65536;
    server = mount_two(&fake, "/read", &volume, &fp, &reading);
    start_senders_reconnect(&fake, server, volume, fp, 23);
    memset(&reader, 0, sizeof(reader));
    reader.volume = volume;
    reader.fp = reading;
    reader.offset = 4096;
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    CHECK(start_case_call(&reader, read_back) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reader) == 0
          && reader.result == (int) sizeof(read_bytes));

    for (unsigned int i = 0; i < sizeof(read_bytes); i++) {
        CHECK((unsigned char) read_bytes[i] == afp_fake_server_byte(4096 + i));
    }

    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    ml_close(volume, reading);
    fork_record_put(reading);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Reads during a sender's failed reconnect fail, trying none themselves
 */
static void utest_reads_beside_the_senders_failed_reconnect_fail(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *files[10];
    struct case_call readers[10];
    char path[8];
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    fake.read_file = 1;
    fake.data_length = 65536;
    server = mount_two(&fake, "/r0", &volume, &fp, &files[0]);

    for (int i = 1; i < 10; i++) {
        snprintf(path, sizeof(path), "/r%d", i);
        CHECK(ml_open(volume, path, O_RDONLY, &files[i]) == 0);
    }

    afp_fake_server_refuse(&fake, afpLogin);
    start_senders_reconnect(&fake, server, volume, fp, 24);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);

    for (int i = 0; i < 10; i++) {
        memset(&readers[i], 0, sizeof(readers[i]));
        readers[i].volume = volume;
        readers[i].fp = files[i];
        CHECK(start_case_call(&readers[i], read_16) == 0);
    }

    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 10) == 0);
    afp_fake_server_release(&fake);

    for (int i = 0; i < 10; i++) {
        CHECK(join_case_call(&readers[i]) == 0 && readers[i].result == -EIO);
    }

    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);

    for (int i = 0; i < 10; i++) {
        ml_close(volume, files[i]);
        fork_record_put(files[i]);
    }

    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A send refused once the forget zeroed its fork's number fails the fork
 */
static void utest_a_send_after_the_forget_fails_the_fork(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call flusher;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 25) == (int) HELD_BYTES);
    hold_acts(1);
    /* The server refuses a token it did not give, and the new session's
     * volume does not open: the reconnect fails past the forget. */
    server->token.data[0] ^= 1;
    afp_fake_server_refuse(&fake, afpOpenVol);
    CHECK(drop_live_session(&fake) == 0);
    memset(&flusher, 0, sizeof(flusher));
    flusher.volume = volume;
    flusher.fp = fp;
    CHECK(start_case_call(&flusher, fsync_file) == 0);
    CHECK(join_case_call(&flusher) == 0 && flusher.result == -EIO);
    CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED);
    CHECK(__atomic_load_n(&fp->failure, __ATOMIC_ACQUIRE) == EIO
          && !fp->gated);
    afp_fake_server_refuse(&fake, 0);
    hold_acts(0);
    CHECK(ml_close(volume, fp) == -EIO);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A new session's refused volume reopen gives both reasons, in order
 */
static void utest_a_refused_reopen_gives_both_reasons(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    char mesg[MAX_ERROR_LEN] = "";
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    /* The server refuses a token it did not give: a new session. */
    server->token.data[0] ^= 1;
    afp_fake_server_refuse(&fake, afpOpenVol);
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) != 0);
    CHECK(strcmp(mesg, "Incorrect volume password\nCould not mount vol\n")
          == 0);
    end_case_session(&fake, server);
}

/*!
 * @brief Held bytes on an always-busy server take one attempt a call
 */
static void utest_a_busy_server_takes_one_attempt_a_call(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(data, 0x3c, sizeof(data));
    afp_fake_server_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
    CHECK(drop_live_session(&fake) == 0);
    /* The write's own reconnect fails; its bytes stay held. */
    CHECK(ml_write(volume, data, sizeof(data), 0, 0, fp) == (int) sizeof(data));
    CHECK(await_port(server) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    afp_fake_server_busy(&fake, 0);
    CHECK(ml_flush(fp) == 0);
    CHECK(file_bytes[0] == 0x3c && file_bytes[HELD_BYTES - 1] == 0x3c);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 2);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Bytes a suspend left held land after its clear, with no further call
 */
static void utest_bytes_a_suspend_left_held_land_after_its_clear(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call sleeper;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 26) == (int) HELD_BYTES);
    hold_acts(1);
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    point_arm(AFPC_POINT_SUSPEND_TAKE);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_TAKE, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_SUSPEND_TAKE);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(held_bytes_landed(0, 26) && !afp_server_is_suspended(server));
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A writer beside a sender's failed reconnect is gated: one attempt, EIO
 */
static void utest_a_writer_beside_the_senders_failed_reconnect_is_gated(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct dsi_post *post;
    struct case_call writer;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    CHECK(hold_bytes(volume, fp, 0, 27) == (int) HELD_BYTES);
    hold_acts(1);
    post = &fp->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(drop_live_session(&fake) == 0);
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = other;
    writer.data = data;
    writer.size = sizeof(data);
    writer.offset = 65536;
    point_arm(AFPC_POINT_SEND_RECONNECTS);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_SEND_RECONNECTS, 0) == 0);
    hold_acts(0);
    /* The deferred sender's reconnect, its login held */
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    point_release(AFPC_POINT_SEND_RECONNECTS);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED && other->gated);
    CHECK(ml_close(volume, other) == -EIO);
    fork_record_put(other);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    afp_fake_server_refuse(&fake, 0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A send refused at the sender's connection end keeps the server's post
 */
static void utest_a_senders_reconnect_ended_keeps_the_servers_post(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct dsi_post *post;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 28) == (int) HELD_BYTES);
    hold_acts(1);
    post = &fp->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    CHECK(drop_live_session(&fake) == 0);
    point_arm_any(AFPC_POINT_RECONNECT_ENDED);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_RECONNECT_ENDED, 0) == 0);
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_RECONNECT_ENDED);
    /* The send refused, its act's next take is the server's post. */
    CHECK(point_await(AFPC_POINT_PORT_ACT, 2) == 0);
    CHECK(!fp->gated && point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(held_bytes_landed(0, 28));
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A holder the set's act passed over queues its post at its release
 */
static void utest_a_holder_passed_over_queues_its_post(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call writer;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(data, 0x4d, sizeof(data));
    afp_fake_server_refuse(&fake, afpLogin);
    CHECK(drop_live_session(&fake) == 0);
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    point_arm(AFPC_POINT_SEND_REFUSED);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_SEND_REFUSED, 0) == 0);
    afp_fake_server_refuse(&fake, 0);
    CHECK(afp_getsrvrparms(server) == 0);
    /* The set's act tried the held turn and passed the fork over. */
    CHECK(await_port(server) == 0);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    point_release(AFPC_POINT_SEND_REFUSED);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(file_bytes[0] == 0x4d && file_bytes[HELD_BYTES - 1] == 0x4d);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A set's act a mark refuses drops the set; the clear queues it again
 */
static void utest_a_set_a_mark_refused_waits_for_its_clear(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct dsi_post *post;
    struct case_call sleeper;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    CHECK(hold_bytes(volume, fp, 0, 29) == (int) HELD_BYTES);
    CHECK(hold_bytes(volume, other, 65536, 30) == (int) HELD_BYTES);
    hold_acts(1);
    post = &server->post;
    afpc_dsi_post_queue(server, &post, 1);
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    point_arm(AFPC_POINT_SUSPEND_TAKE);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_TAKE, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    /* The suspend held after its take of the mark */
    point_arm(AFPC_POINT_AWAIT);
    point_release(AFPC_POINT_SUSPEND_TAKE);
    CHECK(point_await(AFPC_POINT_AWAIT, 0) == 0);
    hold_acts(0);
    CHECK(await_port(server) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_BEGUN) == 1);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    point_release(AFPC_POINT_AWAIT);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 2) == 0);
    CHECK(held_bytes_landed(0, 29) && held_bytes_landed(65536, 30));
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief On a busy server a writer the sender passes over: two attempts in all
 */
static void utest_a_busy_server_takes_the_senders_one_attempt(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct dsi_post *post;
    struct case_call writer;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    memset(data, 0x5e, sizeof(data));
    afp_fake_server_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
    CHECK(drop_live_session(&fake) == 0);
    memset(&writer, 0, sizeof(writer));
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    point_arm(AFPC_POINT_SEND_REFUSED);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_SEND_REFUSED, 0) == 0);
    post = &fp->behind->post;
    afpc_dsi_post_queue(server, &post, 1);
    /* The deferred sender's try passed the fork over. */
    CHECK(await_port(server) == 0);
    point_release(AFPC_POINT_SEND_REFUSED);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(await_port(server) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 2);
    afp_fake_server_busy(&fake, 0);
    CHECK(ml_flush(fp) == 0);
    CHECK(file_bytes[0] == 0x5e && file_bytes[HELD_BYTES - 1] == 0x5e);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief The server's post a write's reconnect queues outlives a refused act
 */
static void utest_the_servers_post_outlives_a_refused_act(void)
{
    static char data[16];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct afp_file_info *third;
    struct dsi_post *post;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    CHECK(ml_open(volume, "/third", O_RDWR | O_SYNC, &third) == 0);
    CHECK(hold_bytes(volume, fp, 0, 31) == (int) HELD_BYTES);
    CHECK(hold_bytes(volume, other, 65536, 32) == (int) HELD_BYTES);
    hold_acts(1);
    post = &server->post;
    afpc_dsi_post_queue(server, &post, 1);
    afp_fake_server_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
    CHECK(drop_live_session(&fake) == 0);
    point_arm_any(AFPC_POINT_RECONNECT_ENDED);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_RECONNECT_ENDED, 0) == 0);
    afp_fake_server_busy(&fake, 0);
    CHECK(ml_write(volume, data, sizeof(data), 131072, 0, third)
          == (int) sizeof(data));
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    point_release(AFPC_POINT_RECONNECT_ENDED);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 2) == 0);
    CHECK(held_bytes_landed(0, 31) && held_bytes_landed(65536, 32));
    ml_close(volume, third);
    fork_record_put(third);
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Three posts at a lost connection make two reconnect attempts at most
 */
static void utest_three_posts_at_a_lost_connection_try_twice_at_most(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *forks[3];
    struct dsi_post *post;
    memset(&fake, 0, sizeof(fake));
    server = mount_two(&fake, "/b", &volume, &forks[0], &forks[1]);
    CHECK(ml_open(volume, "/c", O_RDWR, &forks[2]) == 0);
    hold_acts(1);

    for (int i = 0; i < 3; i++) {
        CHECK(hold_bytes(volume, forks[i], (off_t) i * 65536, 33U + i)
              == (int) HELD_BYTES);
        post = &forks[i]->behind->post;
        afpc_dsi_post_queue(server, &post, 1);
    }

    afp_fake_server_busy(&fake, AFP_FAKE_SERVER_BUSY_ALWAYS);
    CHECK(drop_live_session(&fake) == 0);
    hold_acts(0);
    CHECK(await_port(server) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) <= 2);
    afp_fake_server_busy(&fake, 0);

    for (int i = 0; i < 3; i++) {
        CHECK(ml_flush(forks[i]) == 0);
        CHECK(held_bytes_landed((off_t) i * 65536, 33U + i));
        ml_close(volume, forks[i]);
        fork_record_put(forks[i]);
    }

    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain on a drop is refused with no reason and queues no post
 */
static void utest_bytes_under_the_exits_name_queue_no_post(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call exiter;
    uint64_t posts;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 36) == (int) HELD_BYTES);
    memset(&exiter, 0, sizeof(exiter));
    exiter.server = server;
    point_arm(AFPC_POINT_EXIT_STORED);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    CHECK(point_await(AFPC_POINT_EXIT_STORED, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    posts = port_posts(server);
    point_release(AFPC_POINT_EXIT_STORED);
    CHECK(join_case_call(&exiter) == 0);
    CHECK(port_posts(server) == posts && point_refusal == DSI_REFUSED_NONE);
    CHECK(exiter.result == -EIO);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A write beside an empty resume starts again: no gate, its bytes land
 */
static void utest_a_write_beside_an_empty_resume_lands(void)
{
    static char data[HELD_BYTES];
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call late;
    struct case_call writer;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    unsigned int waits;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    memset(data, 0x6f, sizeof(data));
    memset(&late, 0, sizeof(late));
    late.server = server;
    writer = late;
    writer.volume = volume;
    writer.fp = fp;
    writer.data = data;
    writer.size = sizeof(data);
    point_arm(AFPC_POINT_RESUME_READ);
    CHECK(start_case_call(&late, resume) == 0);
    CHECK(point_await(AFPC_POINT_RESUME_READ, 0) == 0);
    CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
    point_arm(AFPC_POINT_RESUME_BEGUN);
    point_release(AFPC_POINT_RESUME_READ);
    CHECK(point_await(AFPC_POINT_RESUME_BEGUN, 0) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    CHECK(start_case_call(&writer, write_bytes) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    point_release(AFPC_POINT_RESUME_BEGUN);
    CHECK(join_case_call(&late) == 0 && late.result == -1);
    CHECK(join_case_call(&writer) == 0 && writer.result == (int) sizeof(data));
    CHECK(!fp->gated);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(file_bytes[0] == 0x6f && file_bytes[HELD_BYTES - 1] == 0x6f);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Two senders under a suspend's name gate neither; its clear lands both
 */
static void utest_two_senders_under_the_suspends_name_are_not_gated(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct case_call sleeper;
    struct case_call first;
    struct case_call second;
    unsigned int waits;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    CHECK(hold_bytes(volume, fp, 0, 37) == (int) HELD_BYTES);
    CHECK(hold_bytes(volume, other, 65536, 38) == (int) HELD_BYTES);
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.server = server;
    first = sleeper;
    first.volume = volume;
    first.fp = fp;
    second = first;
    second.fp = other;
    point_arm(AFPC_POINT_SUSPEND_TAKE);
    CHECK(start_case_call(&sleeper, suspend) == 0);
    CHECK(point_await(AFPC_POINT_SUSPEND_TAKE, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    /* The suspend held after its take of the mark */
    point_arm(AFPC_POINT_AWAIT);
    point_release(AFPC_POINT_SUSPEND_TAKE);
    CHECK(point_await(AFPC_POINT_AWAIT, 0) == 0);
    point_arm(AFPC_POINT_RECONNECT_BEGUN);
    CHECK(start_case_call(&first, flush_file) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_BEGUN, 0) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    CHECK(start_case_call(&second, flush_file) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    point_release(AFPC_POINT_RECONNECT_BEGUN);
    CHECK(join_case_call(&first) == 0 && first.result == -EIO);
    CHECK(join_case_call(&second) == 0 && second.result == -EIO);
    CHECK(!fp->gated && !other->gated);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    point_release(AFPC_POINT_AWAIT);
    CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -EIO);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 2) == 0);
    CHECK(held_bytes_landed(0, 37) && held_bytes_landed(65536, 38));
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A cached stat beside a reconnect waits for no other file's bytes
 */
static void utest_a_cached_stat_beside_a_reconnect_waits_for_no_other_file(
    void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct case_call reconnecter;
    struct case_call cached;
    struct stat st;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    volume->mapping = AFP_MAPPING_COMMON;
    CHECK(getattr_path(volume, "/file", &st) == 0);
    CHECK(hold_bytes(volume, other, 0, 39) == (int) HELD_BYTES);
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
    cached = reconnecter;
    cached.volume = volume;
    cached.path = "/file";
    CHECK(start_case_call(&cached, stat_path) == 0);
    CHECK(join_case_call(&cached) == 0 && cached.result >= 0);
    CHECK(point_count(AFPC_POINT_AWAIT_WAIT) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(ml_flush(other) == 0 && held_bytes_landed(0, 39));
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A getattr by node ID the cache answers, of a file no fork holds,
 *        answers at once beside another thread's reconnect held at its login
 */
static void utest_a_cached_getattr_by_node_waits_out_no_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct case_call reconnecter;
    struct case_call cached;
    struct stat st;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    volume->mapping = AFP_MAPPING_COMMON;
    CHECK(getattr_path(volume, "/third", &st) == 0);
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
    cached = reconnecter;
    cached.volume = volume;
    cached.size = dir_cache_node_id(volume, AFP_ROOT_DID, "third");
    CHECK(cached.size != 0);
    CHECK(start_case_call(&cached, getattr_by_node) == 0);
    CHECK(join_case_call(&cached) == 0 && cached.result == 0);
    CHECK(point_count(AFPC_POINT_AWAIT_WAIT) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Rename "/a" over "/b"
 *
 * @param[in] c  the call
 * @returns ml_rename()'s answer
 */
static int rename_a_over_b(struct case_call *c)
{
    return ml_rename(c->volume, "/a", "/b");
}

/*!
 * @brief A rename whose move met the connection's end reads nothing back beside
 *        a reconnect that fails, and logs the hidden name it leaves
 */
static void utest_a_read_back_beside_a_failed_reconnect_reads_nothing(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call reconnecter;
    struct case_call change;
    unsigned int reads;
    unsigned int waits;
    const char *names[] = { "file", "a", "b" };
    memset(&fake, 0, sizeof(fake));

    for (unsigned int i = 0; i < 3; i++) {
        fake.objects[i].did = AFP_ROOT_DID;
        snprintf(fake.objects[i].name, sizeof(fake.objects[i].name), "%s",
                 names[i]);
        fake.objects[i].cnid = 59 + i;
    }

    /* The root, which the volume's connect reads by its own ID */
    fake.objects[3].did = 1;
    snprintf(fake.objects[3].name, sizeof(fake.objects[3].name), "vol");
    fake.objects[3].cnid = AFP_ROOT_DID;
    fake.objects[3].isdir = 1;
    fake.file_params = 1;
    fake.table = 1;
    fake.status_flags |= FAKE_FLAGS;
    /* The reconnect's login is held, then refused. */
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    fake.refuse = afpLogin;
    fake.refuse_skip = 1;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = afp_fake_server_mount(&fake, 0, 0, 0, "/file", &volume, &fp);
    CHECK(server != NULL);
    ml_close(volume, fp);
    fork_record_put(fp);
    afp_server_hold(server);
    points_reset();
    set_unmount_answer(0, 0);
    __atomic_store_n(&case_log_info, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&fake.lock);
    fake.drop = afpMoveAndRename;
    fake.drop_nth = 1;
    pthread_mutex_unlock(&fake.lock);
    memset(&change, 0, sizeof(change));
    change.server = server;
    change.volume = volume;
    reconnecter = change;
    point_arm(AFPC_POINT_READ_BACK);
    CHECK(start_case_call(&change, rename_a_over_b) == 0);
    CHECK(point_await(AFPC_POINT_READ_BACK, 0) == 0);
    /* The change's calls end before the loop stores the connection's end,
     * and a reconnect begun between the two finds it connected. */
    CHECK(point_await(AFPC_POINT_END_WOKE, 1) == 0);
    CHECK(start_case_call(&reconnecter, reconnect) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    reads = afp_fake_server_count(&fake, afpGetFileDirParms);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    point_release(AFPC_POINT_READ_BACK);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result != 0);
    CHECK(join_case_call(&change) == 0 && change.result == -EIO);
    CHECK(afp_fake_server_count(&fake, afpGetFileDirParms) == reads);
    CHECK(was_logged("may be left on the server"));
    __atomic_store_n(&case_log_info, 0, __ATOMIC_RELEASE);
    end_case_session(&fake, server);
}

/*!
 * @brief A change by node ID at an address the cache holds, beside another
 *        thread's reconnect held at its login, waits it out and then goes
 */
static void utest_a_change_by_node_waits_out_a_reconnect(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct case_call reconnecter;
    struct case_call change;
    struct stat st;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    volume->mapping = AFP_MAPPING_COMMON;
    CHECK(getattr_path(volume, "/file", &st) == 0);
    memset(&reconnecter, 0, sizeof(reconnecter));
    reconnecter.server = server;
    CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
    change = reconnecter;
    change.volume = volume;
    change.size = dir_cache_node_id(volume, AFP_ROOT_DID, "file");
    CHECK(change.size != 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    CHECK(start_case_call(&change, set_time_by_node) == 0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(join_case_call(&change) == 0 && change.result == 0);
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief The set's act beside an empty resume starts again, and the bytes land
 */
static void utest_a_set_beside_an_empty_resume_lands(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call late;
    struct case_call first;
    unsigned int waits;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    server = mount_writing(&fake, &volume, &fp);
    CHECK(afp_server_suspend(server) == 0);
    points_reset();
    memset(&late, 0, sizeof(late));
    late.server = server;
    first = late;
    point_arm(AFPC_POINT_RESUME_READ);
    CHECK(start_case_call(&late, resume) == 0);
    CHECK(point_await(AFPC_POINT_RESUME_READ, 0) == 0);
    CHECK(start_case_call(&first, resume) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    CHECK(hold_bytes(volume, fp, 0, 41) == (int) HELD_BYTES);
    hold_acts(1);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&first) == 0 && first.result == 0);
    point_arm(AFPC_POINT_RESUME_BEGUN);
    point_release(AFPC_POINT_RESUME_READ);
    CHECK(point_await(AFPC_POINT_RESUME_BEGUN, 0) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    point_release(AFPC_POINT_RESUME_BEGUN);
    CHECK(join_case_call(&late) == 0 && late.result == -1);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 1) == 0);
    CHECK(held_bytes_landed(0, 41) && !fp->gated);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief An exit's drain behind a held FPCopyFile ends at the ring's 120 s
 *
 * The exit's name gives the copy's head that limit.
 */
static void utest_an_exits_drain_behind_a_held_copy_ends(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *other;
    struct afp_file_info *target;
    struct case_call copier;
    struct case_call exiter;
    unsigned int reserved;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = kSupportsCopyfile;
    fake.data_length = SERVER_COPY;
    server = mount_two(&fake, "/other", &volume, &fp, &other);
    CHECK(ml_open(volume, "/target", O_WRONLY | O_CREAT, &target) == 0);
    CHECK(hold_bytes(volume, other, 0, 42) == (int) HELD_BYTES);
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
    fake.hold = afpCopyFile;
    target->size = 0;
    memset(&copier, 0, sizeof(copier));
    copier.volume = volume;
    copier.fp = fp;
    copier.out = target;
    exiter = copier;
    exiter.server = server;
    points_reset();
    CHECK(start_case_call(&copier, copy_source) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    /* The delete's reply, restarting the clock, can follow the copy's hold. */
    ring_await_out(server, 1);
    reserved = point_count(AFPC_POINT_SEND_RESERVED);
    CHECK(start_case_call(&exiter, exit_drain) == 0);
    /* The drain's write goes out behind the copy, whose write's restart of
     * the clock comes before the backdate. */
    CHECK(point_await(AFPC_POINT_SEND_RESERVED, reserved + 1) == 0);
    CHECK(point_await(AFPC_POINT_SEND_WRITTEN, reserved + 1) == 0);
    ring_backdate(server, DSI_REPLY_WAIT);
    signal_main_thread();
    CHECK(join_case_call(&exiter) == 0 && exiter.result == -EIO);
    CHECK(join_case_call(&copier) == 0 && copier.result < 0);
    afp_fake_server_release(&fake);
    ml_close(volume, target);
    fork_record_put(target);
    ml_close(volume, other);
    fork_record_put(other);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Take the call's server's shutdown notice, as the attention thread does
 *
 * @param[in] c  the call
 * @returns 0
 */
static int take_notice(struct case_call *c)
{
    afp_server_shutdown_notice(c->server);
    return 0;
}

/*!
 * @brief A fsync whose drain's new connection ends fails at once, one attempt
 */
static void utest_a_drains_send_at_its_new_connections_end_fails_at_once(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct case_call flusher;
    memset(&fake, 0, sizeof(fake));
    server = mount_writing(&fake, &volume, &fp);
    points_reset();
    CHECK(hold_bytes(volume, fp, 0, 43) == (int) HELD_BYTES);
    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    memset(&flusher, 0, sizeof(flusher));
    flusher.volume = volume;
    flusher.fp = fp;
    point_arm(AFPC_POINT_RECONNECT_ENDED);
    CHECK(start_case_call(&flusher, fsync_file) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_ENDED, 0) == 0);
    point_arm_any(AFPC_POINT_END_RING);
    afp_fake_server_drop(&fake);
    CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
    point_release(AFPC_POINT_RECONNECT_ENDED);
    CHECK(join_case_call(&flusher) == 0 && flusher.result == -EIO);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    point_release(AFPC_POINT_END_RING);
    CHECK(ml_flush(fp) == 0 && held_bytes_landed(0, 43));
    hold_acts(0);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief A drain of three forks stops at its new connection's end: one attempt
 */
static void utest_a_drain_stops_at_its_new_connections_end(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *forks[3];
    struct case_call noticer;
    unsigned int answers;
    memset(&fake, 0, sizeof(fake));
    server = mount_two(&fake, "/b", &volume, &forks[0], &forks[1]);
    CHECK(ml_open(volume, "/c", O_RDWR, &forks[2]) == 0);

    for (int i = 0; i < 3; i++) {
        CHECK(hold_bytes(volume, forks[i], (off_t) i * 65536, 44U + i)
              == (int) HELD_BYTES);
    }

    hold_acts(1);
    CHECK(drop_live_session(&fake) == 0);
    memset(&noticer, 0, sizeof(noticer));
    noticer.server = server;
    point_arm(AFPC_POINT_RECONNECT_ENDED);
    CHECK(start_case_call(&noticer, take_notice) == 0);
    CHECK(point_await(AFPC_POINT_RECONNECT_ENDED, 0) == 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_RECONNECT_ENDED);
    CHECK(join_case_call(&noticer) == 0);
    CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
    answers = point_count(AFPC_POINT_BEHIND_ANSWER);
    hold_acts(0);
    CHECK(point_await(AFPC_POINT_BEHIND_ANSWER, answers + 3) == 0);

    for (int i = 0; i < 3; i++) {
        CHECK(held_bytes_landed((off_t) i * 65536, 44U + i));
        ml_close(volume, forks[i]);
        fork_record_put(forks[i]);
    }

    end_case_session(&fake, server);
}

/*!
 * @brief Connect to a listening fake server and exchange one DSI request
 *
 * @param[in] fake     the fake server
 * @param[in] command  the request's DSI command
 * @returns the connection once its answer is read, or -1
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
               && afp_fake_server_connect_within(fd, &fake->listen_addr) == 0
               && send(fd, &header, sizeof(header), 0)
               == (ssize_t) sizeof(header)
               && poll(&pfd, 1, AFP_FAKE_SERVER_DEAD_WAIT * 1000) == 1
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
 * @brief The fake's drop ends the session and spares a status accepted after it
 *
 * OpenBSD 8.0 accepts the two in that order.
 */
static void utest_the_fakes_drop_spares_a_later_status(void)
{
    struct afp_fake_server fake;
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
    CHECK(poll(&ended, 1, AFP_FAKE_SERVER_DEAD_WAIT * 1000) == 1
          && recv(ended.fd, &byte, 1, 0) == 0);
    CHECK(recv(status, &byte, 1, MSG_DONTWAIT) == -1
          && (errno == EAGAIN || errno == EWOULDBLOCK));
    close(ended.fd);
    close(status);
    afp_fake_server_stop_listening(&fake);
}

/*!
 * @brief Create /new for reading and writing, with a mode
 *
 * @param[in,out] c  the call, whose out receives the open's record
 * @returns create_open_path()'s result
 */
static int create_new(struct case_call *c)
{
    return create_open_path(c->volume, "/new", O_RDWR | O_CREAT, 0640,
                            &c->out);
}

/*!
 * @brief A connection's end between a create's two sends deletes its file
 */
static void utest_an_end_between_a_creates_sends_deletes_its_file(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call creator;
    unsigned int opens;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    points_reset();
    memset(&creator, 0, sizeof(creator));
    creator.server = server;
    creator.volume = volume;
    opens = afp_fake_server_count(&fake, afpOpenFork);
    point_arm(AFPC_POINT_PAIR_SECOND);
    CHECK(start_case_call(&creator, create_new) == 0);
    CHECK(point_await(AFPC_POINT_PAIR_SECOND, 0) == 0);
    /* The create's answer is in before the end. */
    ring_await_out(server, 0);
    CHECK(drop_live_session(&fake) == 0);
    point_release(AFPC_POINT_PAIR_SECOND);
    CHECK(join_case_call(&creator) == 0 && creator.result == -EIO);
    CHECK(afp_fake_server_count(&fake, afpOpenFork) == opens);
    CHECK(afp_fake_server_count(&fake, afpDelete) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief A created file's delete, its open never sent, waits out a reconnect
 *
 * @param[in] netatalk  whether the server is identified as Netatalk
 */
static void utest_a_created_files_delete_waits_out_a_reconnect(int netatalk)
{
    const enum afpc_point held = netatalk ? AFPC_POINT_PAIR_SECOND
                                 : AFPC_POINT_OPEN_LOCK;
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call creator;
    struct case_call reconnecter;
    unsigned int waits;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.machine_type = netatalk ? NULL : "fake";
    fake.hold = afpLogin;
    fake.hold_skip = 1;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    CHECK(afp_server_runs_requests_in_order(server) == netatalk);
    points_reset();
    memset(&creator, 0, sizeof(creator));
    creator.server = server;
    creator.volume = volume;
    reconnecter = creator;
    point_arm(held);
    CHECK(start_case_call(&creator, create_new) == 0);
    CHECK(point_await(held, 0) == 0);
    ring_await_out(server, 0);
    CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
    waits = point_count(AFPC_POINT_AWAIT_WAIT);
    point_release(held);
    CHECK(point_await(AFPC_POINT_AWAIT_WAIT, waits + 1) == 0);
    /* The delete waits after the open lock's read hold. */
    CHECK(pthread_rwlock_trywrlock(&volume->open_lock) == 0);
    pthread_rwlock_unlock(&volume->open_lock);
    afp_fake_server_release(&fake);
    CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
    CHECK(join_case_call(&creator) == 0 && creator.result == -EIO);
    CHECK(afp_fake_server_count(&fake, afpDelete) == 1);
    end_case_session(&fake, server);
}

/*!
 * @brief Expire the connection at the held request's deadline
 *
 * The backdate follows the writes and their restarts of the clock; the
 * call's next send goes once the connection is down.
 *
 * @param[in,out] server  the server, the held request's call running
 */
static void expire_held_request(struct afp_server *server)
{
    CHECK(point_await(AFPC_POINT_SEND_WRITTEN,
                      point_count(AFPC_POINT_SEND_RESERVED)) == 0);
    point_arm(AFPC_POINT_SEND_FIRST_TEST);
    ring_backdate(server, DSI_REPLY_WAIT);
    signal_main_thread();
    CHECK(point_await(AFPC_POINT_SEND_FIRST_TEST, 0) == 0);
    ring_await_disconnected(server);
    point_release(AFPC_POINT_SEND_FIRST_TEST);
}

/*!
 * @brief A created file whose open times out stays, and takes its mode
 */
static void utest_an_unanswered_create_open_keeps_its_file(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct case_call creator;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS;
    fake.hold = afpOpenFork;
    fake.hold_skip = 1;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_volume_only(&fake, &volume);
    volume->extra_flags |= VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX;
    points_reset();
    memset(&creator, 0, sizeof(creator));
    creator.server = server;
    creator.volume = volume;
    CHECK(start_case_call(&creator, create_new) == 0);
    CHECK(afp_fake_server_wait_held(&fake) == 0);
    ring_await_out(server, 1);
    expire_held_request(server);
    CHECK(join_case_call(&creator) == 0 && creator.result == -ETIMEDOUT);
    CHECK(afp_fake_server_count(&fake, afpDelete) == 0);
    CHECK(afp_fake_server_count(&fake, afpSetFileDirParms) == 1);
    afp_fake_server_release(&fake);
    end_case_session(&fake, server);
}

/*! @brief A server copy into a new target on a listener's session */
struct held_copy {
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *target;
    struct case_call copier;
};

/*!
 * @brief Start a server copy, its delete held and the copy out behind
 *
 * @param[out] h      the copy, its call running
 * @param[in]  moved  whether the fallback's reopen finds a new node
 */
static void start_held_copy(struct held_copy *h, int moved)
{
    memset(h, 0, sizeof(*h));
    h->fake.status_flags = FAKE_FLAGS | kSupportsCopyfile;
    h->fake.file_params = 1;
    h->fake.params_cnid = 7;
    h->fake.cnid_by_name = 1;
    h->fake.data_length = SERVER_COPY;
    /* The fallback's create finds the copy; the target's own is the first. */
    h->fake.refusals[0].command = afpCreateFile;
    h->fake.refusals[0].nth = 1;
    h->fake.refusals[0].code = kFPObjectExists;
    /* The source's open, the target's, then the fallback's reopen */
    h->fake.open_moved = moved ? 3 : 0;
    CHECK(afp_fake_server_listen(&h->fake) == 0);
    h->server = open_session(&h->fake, &h->volume, &h->fp);
    CHECK(ml_open(h->volume, "/target", O_WRONLY | O_CREAT, &h->target) == 0);
    h->fake.params_empty = (uint16_t)(1U << (h->fake.params_answers + 1));
    h->target->size = 0;
    h->fake.hold = afpDelete;
    points_reset();
    h->copier.volume = h->volume;
    h->copier.fp = h->fp;
    h->copier.out = h->target;
    CHECK(start_case_call(&h->copier, copy_source) == 0);
    CHECK(afp_fake_server_wait_held(&h->fake) == 0);
    ring_await_out(h->server, 2);
}

/*!
 * @brief Let a held copy's delete go and end its session
 *
 * @param[in,out] h  the copy, its call returned
 */
static void end_held_copy(struct held_copy *h)
{
    afp_fake_server_release(&h->fake);
    ml_close(h->volume, h->target);
    fork_record_put(h->target);
    close_session(&h->fake, h->server, h->volume, h->fp);
}

/*!
 * @brief A copy's close in a suspended session never leaves: the copy fails,
 *        and the reconnect that continues the session closes the kept fork
 */
static void utest_a_copys_unsent_close_is_kept(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    struct afp_file_info *target;
    struct case_call copier;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    memset(&fake, 0, sizeof(fake));
    fake.status_flags = FAKE_FLAGS | kSupportsCopyfile;
    fake.file_params = 1;
    fake.params_cnid = 7;
    fake.cnid_by_name = 1;
    fake.data_length = SERVER_COPY;
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = open_session(&fake, &volume, &fp);
    CHECK(ml_open(volume, "/target", O_WRONLY | O_CREAT, &target) == 0);
    fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
    target->size = 0;
    points_reset();
    memset(&copier, 0, sizeof(copier));
    copier.server = server;
    copier.volume = volume;
    copier.fp = fp;
    copier.out = target;
    point_arm(AFPC_POINT_COPY_CLOSE);
    CHECK(start_case_call(&copier, copy_source) == 0);
    CHECK(point_await(AFPC_POINT_COPY_CLOSE, 0) == 0);
    afpc_dsi_store_suspended(server);
    drop_session(&fake, server);
    point_release(AFPC_POINT_COPY_CLOSE);
    CHECK(join_case_call(&copier) == 0 && copier.result == -EIO);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == 0);
    CHECK(server->num_unclosed_forks == 1);
    (void) afpc_dsi_take_suspended(server);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
    CHECK(server->num_unclosed_forks == 0);
    (void) ml_close(volume, target);
    fork_record_put(target);
    close_session(&fake, server, volume, fp);
}

/*!
 * @brief At an expiry, a new node of the source's length is kept as the copy
 */
static void utest_a_late_copy_behind_an_unanswered_delete_is_kept(void)
{
    struct held_copy h;
    start_held_copy(&h, 1);
    expire_held_request(h.server);
    CHECK(join_case_call(&h.copier) == 0
          && h.copier.result == (int) SERVER_COPY);
    CHECK(afp_fake_server_count(&h.fake, afpSetFileDirParms) == 1);
    CHECK(h.fake.set_bitmap == kFPModDateBit);
    CHECK(afp_fake_server_count(&h.fake, afpReadExt) == 0);
    end_held_copy(&h);
}

/*!
 * @brief At an expiry, the target found again, its own node, is kept as no copy
 */
static void utest_the_target_found_again_is_no_late_copy(void)
{
    struct held_copy h;
    start_held_copy(&h, 0);
    expire_held_request(h.server);
    CHECK(join_case_call(&h.copier) == 0);
    CHECK(afp_fake_server_count(&h.fake, afpSetFileDirParms) == 0);
    CHECK(afp_fake_server_count(&h.fake, afpReadExt) > 0);
    end_held_copy(&h);
}

/*!
 * @brief A connection's end loses the copy's fork, though the server made it
 */
static void utest_a_copy_the_end_leaves_unanswered_loses_its_fork(void)
{
    struct held_copy h;
    start_held_copy(&h, 1);
    /* The fallback's create goes once the end is stored. */
    point_arm(AFPC_POINT_SEND_FIRST_TEST);
    CHECK(drop_live_session(&h.fake) == 0);
    CHECK(point_await(AFPC_POINT_SEND_FIRST_TEST, 0) == 0);
    point_release(AFPC_POINT_SEND_FIRST_TEST);
    CHECK(join_case_call(&h.copier) == 0 && h.copier.result == -EIO);
    CHECK(h.target->forkid == 0);
    CHECK(afp_fake_server_count(&h.fake, afpSetFileDirParms) == 0);
    CHECK(afp_fake_server_count(&h.fake, afpReadExt) == 0);
    end_held_copy(&h);
}

/*!
 * @brief A resume clears the server's time, so an open after it settles
 *        nothing where the same open before it settled
 */
static void utest_a_resume_leaves_no_server_time(void)
{
    struct afp_fake_server fake;
    struct afp_server *server;
    struct afp_volume *volume;
    struct afp_file_info *fp;
    char mesg[MAX_ERROR_LEN];
    unsigned int len = 0;
    time_t now = time(NULL);
    memset(&fake, 0, sizeof(fake));
    fake.server_time = afp_date_from_unix(NULL, now);
    fake.params_date = afp_date_from_unix(NULL, now - 100);
    CHECK(afp_fake_server_listen(&fake) == 0);
    server = afp_fake_server_mount(&fake, 0, 0, 0, "/file", &volume, &fp);
    CHECK(server != NULL);
    afp_server_hold(server);
    points_reset();
    ml_close(volume, fp);
    fork_record_put(fp);
    volume->extra_flags |= VOLUME_EXTRA_FLAGS_KEEPCACHE;
    CHECK(ml_open(volume, "/file", O_RDONLY, &fp) == 0);
    CHECK(fp->stamped && fp->open_settled);
    ml_close(volume, fp);
    fork_record_put(fp);
    CHECK(drop_live_session(&fake) == 0);
    CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
    CHECK(__atomic_load_n(&server->time_sample, __ATOMIC_ACQUIRE) == 0);
    CHECK(ml_open(volume, "/file", O_RDONLY, &fp) == 0);
    CHECK(fp->stamped && !fp->open_settled);
    ml_close(volume, fp);
    fork_record_put(fp);
    end_case_session(&fake, server);
}

/*!
 * @brief Check the reconnect of a session against the fake AFP server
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
    unsigned int wakes;
    test_tap_init(argc, argv);
    afpc_set_test_point(case_points);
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
        points_reset();
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(written == sizeof(data));
        /* A send before CONNECTED wakes the loop, which no tickle bounds. */
        CHECK(point_count(AFPC_POINT_SEND_WAKE) > 0);
        CHECK(point_count(AFPC_POINT_SEND_WAKE) == unconnected_sends());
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
        wakes = point_count(AFPC_POINT_SEND_WAKE);

        for (int i = 0; i < 16; i++) {
            CHECK(afp_getsrvrparms(server) == 0);
        }

        CHECK(point_count(AFPC_POINT_SEND_WAKE) == wakes);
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
        /* A reconnect cut off before its continue is answered fails, keeping
         * the token and fork; a write meanwhile waits and fails with it. */
        struct case_call first;
        struct case_call meanwhile;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        points_reset();
        memset(&first, 0, sizeof(first));
        first.volume = volume;
        first.fp = fp;
        meanwhile = first;
        CHECK(start_case_call(&first, write_16) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(start_case_call(&meanwhile, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        afp_fake_server_drop(&fake);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&first) == 0);
        CHECK(join_case_call(&meanwhile) == 0);
        CHECK(first.result == -EIO && meanwhile.result == -EIO);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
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
        /* The volume keeps the record the new session left, for its close or
         * the unmount to free. */
        CHECK(fork_is_listed(volume, fp) && volume->forgotten_forks == fp);
        CHECK(ml_open(volume, "/file", O_RDWR, &again) == 0);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, again, &written) == 0);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        CHECK(ml_close(volume, again) == 0);
        fork_record_put(again);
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
        fork_record_put(fp);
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
        __atomic_store_n(&fake.refuse, afpOpenVol, __ATOMIC_RELEASE);
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(server->token.length == 0);
        CHECK(wait_for_logout(&fake) == 1);
        __atomic_store_n(&fake.refuse, 0, __ATOMIC_RELEASE);
        CHECK(afp_getsrvrparms(server) != 0);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 3);
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A new session's reopen stops at the first volume that fails */
        struct afp_volume *other;
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.second_volume = 1;
        /* Both volumes open; the reopen's first open is refused. */
        fake.refuse = afpOpenVol;
        fake.refuse_skip = 2;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        other = find_volume_by_name(server, "vol2");
        CHECK(other != NULL);
        CHECK(afp_connect_volume(other, server, mesg, &len, sizeof(mesg))
              == 0);
        other->dtrefnum = 1;
        drop_session(&fake, server);
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 3);
        CHECK(other->dtrefnum == 0);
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
        __atomic_store_n(&fake.refuse, afpLogin, __ATOMIC_RELEASE);
        errno = 0;
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(errno == EACCES);
        __atomic_store_n(&fake.refuse, 0, __ATOMIC_RELEASE);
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
        struct params_in_thread p;
        pthread_t reconnecter;
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 2;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        __atomic_store_n(&fake.refuse, afpLogin, __ATOMIC_RELEASE);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == -1);
        CHECK(!afp_server_is_suspended(server));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        afpc_dsi_store_suspended(server);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(afp_server_is_suspended(server));
        /* So does one beside another thread's reconnect, which it leaves. */
        p.server = server;
        CHECK(pthread_create(&reconnecter, NULL, reconnect_once, &p) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == -1);
        CHECK(afp_server_is_suspended(server));
        CHECK(afp_server_reconnect_is_in_progress(server));
        afp_fake_server_release(&fake);
        pthread_join(reconnecter, NULL);
        CHECK(p.result == 1);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 3);
        __atomic_store_n(&fake.refuse, 0, __ATOMIC_RELEASE);
        len = 0;
        CHECK(afp_server_resume(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(!afp_server_is_suspended(server));
        CHECK(server->connect_state == SERVER_STATE_CONNECTED);
        close_session(&fake, server, volume, fp);
    }
    {
        struct params_in_thread p;
        pthread_t sleeper;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.refuse = afpZzzzz;
        fake.hold = afpZzzzz;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        p.server = server;
        CHECK(pthread_create(&sleeper, NULL, suspend_once, &p) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(afpc_dsi_is_ending(server));
        afp_fake_server_release(&fake);
        pthread_join(sleeper, NULL);
        CHECK(p.result == -1);
        CHECK(!afpc_dsi_is_ending(server));
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A suspend with no fork open reconnects a dropped connection first */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        fork_record_put(fp);
        drop_session(&fake, server);
        CHECK(afp_server_suspend(server) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpZzzzz) == 1);
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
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
        struct case_call asker;
        struct case_call reconnecter;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&asker, 0, sizeof(asker));
        memset(&reconnecter, 0, sizeof(reconnecter));
        asker.server = server;
        reconnecter.server = server;
        point_arm(AFPC_POINT_SEND_FIRST_TEST);
        CHECK(start_case_call(&asker, ask_params) == 0);
        CHECK(point_await(AFPC_POINT_SEND_FIRST_TEST, 0) == 0);
        CHECK(drop_live_session(&fake) == 0);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        point_release(AFPC_POINT_SEND_FIRST_TEST);
        CHECK(join_case_call(&asker) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0);
        CHECK(asker.result == AFP_NEVER_LEFT);
        CHECK(reconnecter.result == 0);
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
        afpc_dsi_store_suspended(server);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        fork_record_put(fp);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 0);
        CHECK(server->num_unclosed_forks == 1);
        (void) afpc_dsi_take_suspended(server);
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(afp_fake_server_count(&fake, afpDisconnectOldSession) == 1);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        CHECK(server->num_unclosed_forks == 0);
        afp_logout(server);
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A reconnect's sweep keeps only the kept close that never left. */
        struct params_in_thread p;
        struct afp_file_info *second;
        pthread_t reconnecter;
        uint16_t closed = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpCloseFork;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(ml_open(volume, "/file", O_RDWR, &second) == 0);
        /* The fake server numbers every fork alike. */
        second->forkid = AFP_FAKE_SERVER_FORK + 1;
        afpc_dsi_store_suspended(server);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        CHECK(ml_close(volume, second) == -EIO);
        fork_record_put(fp);
        fork_record_put(second);
        CHECK(server->num_unclosed_forks == 2);
        (void) afpc_dsi_take_suspended(server);
        p.server = server;
        CHECK(pthread_create(&reconnecter, NULL, reconnect_once, &p) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        afpc_dsi_store_suspended(server);
        drop_session(&fake, server);
        afp_fake_server_release(&fake);
        pthread_join(reconnecter, NULL);
        CHECK(p.result == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        CHECK(server->num_unclosed_forks == 1);
        CHECK(server->unclosed_forks[0].forkid == AFP_FAKE_SERVER_FORK + 1);
        pthread_mutex_lock(&fake.lock);

        for (unsigned int k = 0; k < fake.ncommands; k++) {
            if (fake.commands[k] == afpCloseFork) {
                memcpy(&closed, fake.requests[k] + 2, sizeof(closed));
            }
        }

        pthread_mutex_unlock(&fake.lock);
        CHECK(ntohs(closed) == AFP_FAKE_SERVER_FORK);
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
        afpc_dsi_store_suspended(server);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        fork_record_put(fp);
        volume->attached = AFP_VOLUME_DETACHED;
        volume->mounted = AFP_VOLUME_UNMOUNTED;
        memset(&parms_reply, 0, sizeof(parms_reply));
        parms_reply.numvolumes = 1;
        memcpy(parms_reply.name, "\x03vol", 4);
        CHECK(afp_getsrvrparms_reply(server, (char *) &parms_reply,
                                     sizeof(parms_reply), NULL) == 0);
        CHECK(server->volumes != volume);
        (void) afpc_dsi_take_suspended(server);
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        afp_logout(server);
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
        /* A continue given up at DSI_REPLY_WAIT, 120 s, counts as refused: its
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
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        CHECK(afp_logout(server) == AFP_NEVER_LEFT);
        CHECK(!afp_server_reconnect_is_in_progress(server));
        CHECK(server->connect_state == SERVER_STATE_DISCONNECTED);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 0);
        CHECK(server->stats.commands[afpLogout] == 0);
        CHECK(fake.accepted == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A logout returns once the server has ended the connection. */
        struct logout_in_thread l;
        pthread_t logging_out;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold_close = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        fork_record_put(fp);
        l.server = server;
        l.returned = 0;
        CHECK(pthread_create(&logging_out, NULL, logout_once, &l) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
        sleep_ms(100);
        CHECK(!__atomic_load_n(&l.returned, __ATOMIC_ACQUIRE));
        afp_fake_server_release(&fake);
        pthread_join(logging_out, NULL);
        CHECK(l.result == 0);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
        afp_fake_server_stop_listening(&fake);
    }
    {
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        unsigned char found;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        drop_session(&fake, server);
        CHECK(afpc_dsi_take_ending(server, DSI_ENDING_UNMOUNT, &found));
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        errno = 0;
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg))
              == AFP_RECONNECT_ENDING);
        CHECK(errno == ECONNABORTED);
        CHECK(!afp_server_reconnect_is_in_progress(server));
        CHECK(fake.accepted == 2);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(afpc_dsi_clear_ending(server, DSI_ENDING_UNMOUNT));
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(written == sizeof(data));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* Until the FUSE daemon puts a wiped password back, no reconnect. */
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session_with(&fake, login_password(), &volume, &fp);
        CHECK(server->password[0] == '\0');
        drop_session(&fake, server);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == -EIO);
        errno = 0;
        CHECK(afp_server_reconnect(server, mesg, &len, sizeof(mesg)) == 1);
        CHECK(errno == EACCES);
        CHECK(!afp_server_reconnect_is_in_progress(server));
        CHECK(fake.accepted == 2);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        snprintf(server->password, sizeof(server->password), "%s",
                 login_password());
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(written == sizeof(data));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A session whose login sent an empty password still reconnects */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session_with(&fake, "", &volume, &fp);
        CHECK(server->using_uam == UAM_CLEARTXTPASSWRD);
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0
              && afp_fake_server_count(&fake, afpLogin) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A guest session whose connect wiped a password still reconnects */
        struct afp_connection_request request;
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        memset(&request, 0, sizeof(request));
        afp_default_url(&request.url);
        snprintf(request.url.servername, sizeof(request.url.servername),
                 "127.0.0.1");
        request.url.port = ntohs(fake.listen_addr.sin_port);
        snprintf(request.url.username, sizeof(request.url.username), "nobody");
        snprintf(request.url.password, sizeof(request.url.password), "%s",
                 login_password());
        request.uam_mask = UAM_NOUSERAUTHENT | UAM_CLEARTXTPASSWRD;
        server = afp_server_full_connect(NULL, &request);
        CHECK(server != NULL);
        CHECK(server->using_uam == UAM_NOUSERAUTHENT);
        CHECK(server->password[0] == '\0');
        volume = find_volume_by_name(server, "vol");
        CHECK(volume != NULL);
        CHECK(afp_connect_volume(volume, server, mesg, &len, sizeof(mesg))
              == 0);
        CHECK(ml_open(volume, "/file", O_RDWR, &fp) == 0);
        drop_session(&fake, server);
        written = 0;
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        CHECK(written == sizeof(data));
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A new session that forgets a copy's target while the server copies
         * finds the target listed again, with the fork the copy reopens. */
        struct copy_in_thread c;
        pthread_t copier;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS | kSupportsCopyfile;
        fake.file_params = 1;
        fake.params_cnid = 7;
        /* The source and the target are two files, of two node IDs. */
        fake.cnid_by_name = 1;
        fake.data_length = SERVER_COPY;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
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
        ml_close(volume, again);
        fork_record_put(again);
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
        /* An unmount's claim outlives a reconnect into a new session: FUSE's
         * destroy during the unmount starts no second teardown. */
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
        CHECK(afp_unmount_volume(volume, 1) == AFP_UNMOUNT_UNDER_WAY);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A last volume's unmount with no fork open starts no reconnect. */
        __atomic_store_n(&front_end_unmounts, 1, __ATOMIC_RELEASE);

        for (int refused = 0; refused <= 1; refused++) {
            memset(&fake, 0, sizeof(fake));
            fake.status_flags = FAKE_FLAGS;
            CHECK(afp_fake_server_listen(&fake) == 0);
            server = open_session(&fake, &volume, &fp);
            ml_close(volume, fp);
            fork_record_put(fp);
            afp_server_hold(server);
            drop_session(&fake, server);
            unmount_seen.answer = refused ? -1 : 0;
            unmount_seen.ending = -1;
            unmount_seen.attached = -1;
            CHECK(afp_unmount_volume(volume, 1) == unmount_seen.answer);
            CHECK(unmount_seen.ending == 1);
            CHECK(unmount_seen.attached == AFP_VOLUME_DETACHING);
            CHECK(afp_fake_server_count(&fake, afpLogin) == 1);

            if (refused) {
                CHECK(!afpc_dsi_is_ending(server));
                CHECK(volume->attached == AFP_VOLUME_ATTACHED);
                CHECK(volume->mounted == AFP_VOLUME_MOUNTED);
                afp_logout(server);
                afp_server_remove(server);
            }

            afp_server_release(server);
            afp_fake_server_stop_listening(&fake);
        }

        __atomic_store_n(&front_end_unmounts, 0, __ATOMIC_RELEASE);
    }
    {
        /* Only the unmount of a session's last volume ends the session */
        struct afp_volume *other;
        char mesg[MAX_ERROR_LEN];
        unsigned int len = 0;
        __atomic_store_n(&front_end_unmounts, 1, __ATOMIC_RELEASE);
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.second_volume = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        fork_record_put(fp);
        other = find_volume_by_name(server, "vol2");
        CHECK(other != NULL);
        CHECK(afp_connect_volume(other, server, mesg, &len, sizeof(mesg))
              == 0);
        afp_server_hold(server);
        unmount_seen.answer = 0;
        unmount_seen.ending = -1;
        CHECK(afp_unmount_volume(volume, 1) == 0);
        CHECK(unmount_seen.ending == 0);
        CHECK(other->attached == AFP_VOLUME_ATTACHED);
        CHECK(!afpc_dsi_is_ending(server));
        CHECK(afp_fake_server_count(&fake, afpLogout) == 0);
        CHECK(afp_unmount_volume(other, 1) == 0);
        CHECK(unmount_seen.ending == 1);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
        __atomic_store_n(&front_end_unmounts, 0, __ATOMIC_RELEASE);
    }
    {
        /* afpsld's disconnect detaches the volumes it marked, then logs out */
        afp_set_auto_disconnect_on_unmount(0);
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_hold(server);
        CHECK(afp_server_prepare_end(server, 0) == AFP_END_TOOK);
        CHECK(volume->attached == AFP_VOLUME_DETACHING);
        CHECK(afp_unmount_all_volumes(server) == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        CHECK(volume->attached == AFP_VOLUME_DETACHED);
        CHECK(volume->open_forks == NULL);
        CHECK(afp_server_logout(server) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
        afp_set_auto_disconnect_on_unmount(1);
    }
    {
        /* afpsld's disconnect closes a file one client opened on a volume
         * another client had detached. */
        afp_set_auto_disconnect_on_unmount(0);
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        fork_record_put(fp);
        afp_server_hold(server);
        CHECK(afp_detach_volume(volume) == 0);
        CHECK(ml_open(volume, "/file", O_RDWR, &fp) == 0);
        CHECK(afp_unmount_all_volumes(server) == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 2);
        CHECK(volume->open_forks == NULL);
        CHECK(afp_server_logout(server) == 0);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
        afp_set_auto_disconnect_on_unmount(1);
    }
    {
        /* An unmount with a fork open reconnects first, reopening the volume
         * it marks after, and leaves no record of the file on its lists. */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        snprintf(volume->mountpoint, sizeof(volume->mountpoint), "/mnt/afp");
        afp_server_hold(server);
        drop_session(&fake, server);
        __atomic_store_n(&server->token_ended, 1, __ATOMIC_RELEASE);
        CHECK(afp_unmount_volume(volume, 1) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpOpenVol) == 2);
        CHECK(volume->mounted == AFP_VOLUME_UNMOUNTED);
        CHECK(volume->attached == AFP_VOLUME_DETACHED);
        CHECK(volume->open_forks == NULL && volume->forgotten_forks == NULL);
        CHECK(afp_unmount_volume(volume, 1) == AFP_UNMOUNT_NOT_MOUNTED);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* An unmount waits for a running reconnect, redoing one that fails. */
        struct params_in_thread p;
        struct unmount_in_thread u;
        pthread_t reconnecter;
        pthread_t unmounter;

        for (int fails = 0; fails <= 1; fails++) {
            memset(&fake, 0, sizeof(fake));
            fake.status_flags = FAKE_FLAGS;
            fake.hold = afpLogin;
            fake.hold_skip = 1;

            if (fails) {
                fake.refuse = afpLogin;
                fake.refuse_skip = 1;
            }

            CHECK(afp_fake_server_listen(&fake) == 0);
            server = open_session(&fake, &volume, &fp);
            afp_server_hold(server);
            drop_session(&fake, server);
            p.server = server;
            CHECK(pthread_create(&reconnecter, NULL, reconnect_once, &p) == 0);
            CHECK(afp_fake_server_wait_held(&fake) == 0);
            u.volume = volume;
            CHECK(pthread_create(&unmounter, NULL, unmount_once, &u) == 0);

            /* The unmount has begun once it marks the volume unmounting. */
            while (__atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
                    == AFP_VOLUME_MOUNTED) {
                sleep_ms(1);
            }

            afp_fake_server_release(&fake);
            pthread_join(reconnecter, NULL);
            pthread_join(unmounter, NULL);
            CHECK(afp_fake_server_count(&fake, afpLogin) == (fails ? 3U : 2U));
            CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
            CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
            CHECK(p.result == fails && u.result == 0);
            afp_server_release(server);
            afp_fake_server_stop_listening(&fake);
        }
    }
    {
        /* An unmount of a session left asleep, as a failed resume leaves it,
         * waits for a running reconnect. */
        struct params_in_thread p;
        struct unmount_in_thread u;
        pthread_t reconnecter;
        pthread_t unmounter;
        __atomic_store_n(&front_end_unmounts, 1, __ATOMIC_RELEASE);
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_hold(server);
        drop_session(&fake, server);
        p.server = server;
        CHECK(pthread_create(&reconnecter, NULL, reconnect_once, &p) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        afpc_dsi_store_suspended(server);
        unmount_seen.answer = 0;
        unmount_seen.reconnecting = -1;
        u.volume = volume;
        CHECK(pthread_create(&unmounter, NULL, unmount_once, &u) == 0);

        while (__atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
                == AFP_VOLUME_MOUNTED) {
            sleep_ms(1);
        }

        for (int i = 0; i < 5000 && !afpc_dsi_is_ending(server); i++) {
            sleep_ms(1);
        }

        CHECK(afpc_dsi_is_ending(server));
        afp_fake_server_release(&fake);
        pthread_join(reconnecter, NULL);
        pthread_join(unmounter, NULL);
        CHECK(unmount_seen.reconnecting == 0);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        CHECK(afp_fake_server_count(&fake, afpLogout) == 1);
        CHECK(p.result == 0 && u.result == 0);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
        __atomic_store_n(&front_end_unmounts, 0, __ATOMIC_RELEASE);
    }
    {
        /* A suspend of a session left asleep fails at once beside a running
         * reconnect, whose login the server holds, and sends no FPZzzzz. */
        struct params_in_thread p;
        struct case_call sleeper;
        pthread_t reconnecter;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        ml_close(volume, fp);
        fork_record_put(fp);
        drop_session(&fake, server);
        p.server = server;
        CHECK(pthread_create(&reconnecter, NULL, reconnect_once, &p) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        afpc_dsi_store_suspended(server);
        memset(&sleeper, 0, sizeof(sleeper));
        sleeper.server = server;
        CHECK(start_case_call(&sleeper, suspend) == 0);
        CHECK(join_case_call(&sleeper) == 0 && sleeper.result == -1);
        CHECK(!afpc_dsi_is_ending(server));
        afp_fake_server_release(&fake);
        pthread_join(reconnecter, NULL);
        CHECK(p.result == 0);
        CHECK(afp_fake_server_count(&fake, afpZzzzz) == 0);
        CHECK(afp_server_is_suspended(server));
        afp_server_remove(server);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A kept close, its fork's record gone, makes an unmount reconnect */
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afpc_dsi_store_suspended(server);
        drop_session(&fake, server);
        CHECK(ml_close(volume, fp) == -EIO);
        fork_record_put(fp);
        (void) afpc_dsi_take_suspended(server);
        CHECK(afp_unmount_volume(volume, 1) == 0);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 2);
        CHECK(afp_fake_server_count(&fake, afpCloseFork) == 1);
        afp_fake_server_stop_listening(&fake);
    }
    {
        /* A write that meets its connection's end waits for the end's store,
         * the last reconnect's outcome connected, then reconnects and lands. */
        struct case_call ender;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        CHECK(drop_live_session(&fake) == 0);
        CHECK(ll_write(volume, data, sizeof(data), 0, 0, fp, &written) == 0);
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_END_RING);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_release(AFPC_POINT_END_RING);
        CHECK(join_case_call(&ender) == 0);
        CHECK(join_case_call(&writer) == 0);
        CHECK(writer.result == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 2);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 2);
        close_session(&fake, server, volume, fp);
    }
    {
        /* A write refused at the descriptor of a connection whose end is under
         * way waits for the end's store, then reconnects. */
        struct case_call ender;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_SEND_STATE);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_SEND_STATE, 0) == 0);
        point_arm(AFPC_POINT_END_DESCRIPTOR);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_DESCRIPTOR, 0) == 0);
        point_release(AFPC_POINT_SEND_STATE);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_release(AFPC_POINT_END_DESCRIPTOR);
        CHECK(join_case_call(&ender) == 0);
        CHECK(join_case_call(&writer) == 0);
        CHECK(writer.result == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        close_session(&fake, server, volume, fp);
    }

    for (int fails = 0; fails <= 1; fails++) {
        /* A write refused at the descriptor of a connect under way waits beside
         * its reconnect: it lands, or fails with it, one attempt in all. */
        struct case_call reconnecter;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;

        if (fails) {
            fake.refuse = afpLogin;
            fake.refuse_skip = 1;
        }

        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        writer = reconnecter;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_SEND_STATE);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_SEND_STATE, 0) == 0);
        CHECK(drop_live_session(&fake) == 0);
        point_arm(AFPC_POINT_CONNECT_GENERATION);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(point_await(AFPC_POINT_CONNECT_GENERATION, 0) == 0);
        point_arm(AFPC_POINT_AWAIT);
        point_release(AFPC_POINT_SEND_STATE);
        CHECK(point_await(AFPC_POINT_AWAIT, 0) == 0);
        point_release(AFPC_POINT_CONNECT_GENERATION);
        CHECK(join_case_call(&reconnecter) == 0);
        CHECK(reconnecter.result == fails);
        point_release(AFPC_POINT_AWAIT);
        CHECK(join_case_call(&writer) == 0);
        CHECK(writer.result == (fails ? -EIO : 0));
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == (fails ? 0U : 1U));
        close_session(&fake, server, volume, fp);
    }

    for (int past_first_test = 0; past_first_test <= 1; past_first_test++) {
        /* A read beside another thread's reconnect, refused at the first test
         * or at the slot's, waits for its end and reads the server's bytes. */
        struct case_call reconnecter;
        struct case_call reader;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.read_file = 1;
        fake.data_length = 16;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        reader = reconnecter;
        reader.volume = volume;
        reader.fp = fp;

        if (past_first_test) {
            point_arm(AFPC_POINT_SEND_FIRST_TEST);
            CHECK(start_case_call(&reader, read_16) == 0);
            CHECK(point_await(AFPC_POINT_SEND_FIRST_TEST, 0) == 0);
            CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
            point_release(AFPC_POINT_SEND_FIRST_TEST);
        } else {
            CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
            CHECK(start_case_call(&reader, read_16) == 0);
        }

        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(join_case_call(&reader) == 0 && reader.result == 16);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        close_session(&fake, server, volume, fp);
    }

    {
        /* Reads beside another thread's reconnect that fails answer EIO at
         * its end, with its reason and no attempt of their own. */
        struct case_call reconnecter;
        struct case_call readers[10];
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.refuse = afpLogin;
        fake.refuse_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);

        for (int i = 0; i < 10; i++) {
            readers[i] = reconnecter;
            readers[i].volume = volume;
            readers[i].fp = fp;
            CHECK(start_case_call(&readers[i], read_16) == 0);
        }

        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 10) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 1);

        for (int i = 0; i < 10; i++) {
            CHECK(join_case_call(&readers[i]) == 0
                  && readers[i].result == -EIO);
        }

        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED);
        CHECK(afp_fake_server_count(&fake, afpReadExt) == 0);
        close_session(&fake, server, volume, fp);
    }

    for (int outcome = 0; outcome <= 2; outcome++) {
        /* A stat the cache cannot answer waits beside a reconnect before it
         * resolves: it names the session's volume ID, or fails with it. */
        struct case_call reconnecter;
        struct case_call stat;
        unsigned int asked;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.hold = afpLogin;
        fake.hold_skip = 1;

        if (outcome == 1) {
            fake.refuse = afpDisconnectOldSession;
        } else if (outcome == 2) {
            fake.refuse = afpLogin;
            fake.refuse_skip = 1;
        }

        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->mapping = AFP_MAPPING_COMMON;
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        stat = reconnecter;
        stat.volume = volume;
        stat.path = "/other";
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        CHECK(start_case_call(&stat, stat_path) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        fake.volume_id = 2;
        asked = afp_fake_server_count(&fake, afpGetFileDirParms);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0);
        CHECK(reconnecter.result == (outcome == 2));
        CHECK(join_case_call(&stat) == 0);
        CHECK(stat.result == (outcome == 2 ? -EIO : 0));
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);

        if (outcome == 1) {
            CHECK(volume->volid == 2);
        }

        pthread_mutex_lock(&fake.lock);

        for (unsigned int i = 0; i < fake.ncommands; i++) {
            if (fake.commands[i] == afpGetFileDirParms && asked-- == 0) {
                CHECK(fake.requests[i][3] == (outcome == 1 ? 2 : 1));
            }
        }

        pthread_mutex_unlock(&fake.lock);
        close_session(&fake, server, volume, fp);
    }

    for (int fails = 0; fails <= 1; fails++) {
        /* Beside a reconnect, stats the cache answers whole answer at once; one
         * of a resource fork the record shows, or of a comment, waits. */
        static const char *const cached[2] = {
            "/file", "/.AppleDouble/file.finderinfo"
        };
        static const char *const waiting[2] = {
            "/.AppleDouble/file", "/.AppleDouble/file.comment"
        };
        struct case_call reconnecter;
        struct case_call stats[2];
        struct stat st;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.resource_length = 100;
        fake.hold = afpLogin;
        fake.hold_skip = 1;

        if (fails) {
            fake.refuse = afpLogin;
            fake.refuse_skip = 1;
        }

        memcpy(fake.comment, "note", 4);
        fake.comment_len = 4;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->mapping = AFP_MAPPING_COMMON;
        volume->extra_flags |= VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE;
        volume->dtrefnum = 1;
        CHECK(getattr_path(volume, "/file", &st) == 0);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);

        for (int i = 0; i < 2; i++) {
            stats[i] = reconnecter;
            stats[i].volume = volume;
            stats[i].path = cached[i];
            CHECK(start_case_call(&stats[i], stat_path) == 0);
            CHECK(join_case_call(&stats[i]) == 0 && stats[i].result >= 0);
        }

        CHECK(point_count(AFPC_POINT_AWAIT_WAIT) == 0);

        for (int i = 0; i < 2; i++) {
            stats[i] = reconnecter;
            stats[i].volume = volume;
            stats[i].path = waiting[i];
            CHECK(start_case_call(&stats[i], stat_path) == 0);
            CHECK(point_await(AFPC_POINT_AWAIT_WAIT, (unsigned int) i + 1)
                  == 0);
        }

        fake.resource_length = 200;
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0);
        CHECK(reconnecter.result == fails);
        CHECK(join_case_call(&stats[0]) == 0);
        CHECK(stats[0].result == (fails ? -EIO : 200));
        CHECK(join_case_call(&stats[1]) == 0);
        CHECK(stats[1].result == (fails ? -EIO : 4));
        stats[0] = reconnecter;
        stats[0].volume = volume;
        stats[0].path = cached[0];
        CHECK(start_case_call(&stats[0], stat_path) == 0);
        CHECK(join_case_call(&stats[0]) == 0 && stats[0].result >= 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        close_session(&fake, server, volume, fp);
    }

    for (int call = 0; call <= 1; call++) {
        /* An unlink of a cached file and a statfs, beside another thread's
         * reconnect, wait for its end, then send. */
        const uint8_t command = call ? afpGetVolParms : afpDelete;
        struct case_call reconnecter;
        struct case_call waiter;
        struct stat st;
        unsigned int sent;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        volume->mapping = AFP_MAPPING_COMMON;
        CHECK(getattr_path(volume, "/gone", &st) == 0);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        waiter = reconnecter;
        waiter.volume = volume;
        waiter.path = "/gone";
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        CHECK(start_case_call(&waiter, call ? stat_volume : unlink_path) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        sent = afp_fake_server_count(&fake, command);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(join_case_call(&waiter) == 0);
        CHECK(call || waiter.result == 0);
        CHECK(afp_fake_server_count(&fake, command) == sent + 1);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write beside another thread's reconnect into a new session
         * answers EIO by its fork's tie, sending nothing on the new one. */
        struct case_call reconnecter;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.refuse = afpDisconnectOldSession;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        writer = reconnecter;
        writer.volume = volume;
        writer.fp = fp;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        fake.volume_id = 2;
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
        CHECK(fp->forkid == 0 && volume->volid == 2);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 0);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write whose own reconnect loses its try-begin waits beside the
         * winner's and is handed its failure: one attempt in all. */
        struct case_call first;
        struct case_call second;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.refuse = afpLogin;
        fake.refuse_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        CHECK(drop_live_session(&fake) == 0);
        memset(&first, 0, sizeof(first));
        first.volume = volume;
        first.fp = fp;
        second = first;
        point_arm(AFPC_POINT_SEND_RECONNECTS);
        CHECK(start_case_call(&second, write_16) == 0);
        CHECK(point_await(AFPC_POINT_SEND_RECONNECTS, 0) == 0);
        CHECK(start_case_call(&first, write_16) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        point_arm(AFPC_POINT_AWAIT);
        point_release(AFPC_POINT_SEND_RECONNECTS);
        CHECK(point_await(AFPC_POINT_AWAIT, 0) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&first) == 0 && first.result == -EIO);
        point_release(AFPC_POINT_AWAIT);
        CHECK(join_case_call(&second) == 0 && second.result == -EIO);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write whose frame fails on a connection this side shut waits for
         * the loop's end of it, the loop held in a handler, then reconnects. */
        struct case_call writer;
        struct loop_hold h;
        struct dsi_call held;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&h, 0, sizeof(h));
        pthread_mutex_init(&h.lock, NULL);
        pthread_cond_init(&h.cond, NULL);
        CHECK(ring_ask(server, &held, afpGetSrvrParms, DSI_REPLY_WAIT,
                       hold_the_loop, &h) == 0);
        CHECK(await_held_loop(&h) == 0);
        shutdown(__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE), SHUT_WR);
        memset(&writer, 0, sizeof(writer));
        writer.volume = volume;
        writer.fp = fp;
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        release_loop(&h);
        CHECK(afpc_dsi_call_wait(server, &held) == 0);
        CHECK(join_case_call(&writer) == 0 && writer.result == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        pthread_cond_destroy(&h.cond);
        pthread_mutex_destroy(&h.lock);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A long write's frame the server leaves unread past its header, part
         * written at its connection's end, lands after one reconnect, once. */
        struct case_call writer;
        int size = 4096;
        unsigned int firsts = 0;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.session_quantum = LONG_WRITE;
        fake.max_request = LONG_WRITE + 64;
        CHECK(afp_fake_server_listen(&fake) == 0);
        CHECK(setsockopt(fake.listener, SOL_SOCKET, SO_RCVBUF, &size,
                         sizeof(size)) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(setsockopt(__atomic_load_n(&server->fd, __ATOMIC_ACQUIRE),
                         SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0);
        points_reset();
        memset(&writer, 0, sizeof(writer));
        writer.volume = volume;
        writer.fp = fp;
        fake.hold_unread = (uint32_t) size;
        CHECK(start_case_call(&writer, write_long) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        afp_fake_server_drop(&fake);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&writer) == 0 && writer.result == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        pthread_mutex_lock(&fake.lock);

        for (unsigned int i = 0; i < fake.ncommands; i++) {
            uint64_t offset;
            memcpy(&offset, fake.requests[i] + 4, sizeof(offset));
            firsts += fake.commands[i] == afpWriteExt && offset == 0;
        }

        pthread_mutex_unlock(&fake.lock);
        CHECK(firsts == 1);
        CHECK(fake.data_length == LONG_WRITE);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write that waited out an end, then beside a reconnect that
         * connected, is refused at once with no reason at that one's end. */
        struct case_call ender;
        struct case_call reconnecter;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        reconnecter = ender;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_END_RING);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_arm(AFPC_POINT_SEND_HANDED);
        point_release(AFPC_POINT_END_RING);
        CHECK(join_case_call(&ender) == 0);
        CHECK(point_await(AFPC_POINT_SEND_HANDED, 0) == 0);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        point_release(AFPC_POINT_SEND_HANDED);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 2) == 0);
        point_arm(AFPC_POINT_SEND_HANDED);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(point_await(AFPC_POINT_SEND_HANDED, 0) == 0);
        CHECK(drop_live_session(&fake) == 0);
        point_release(AFPC_POINT_SEND_HANDED);
        CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
        CHECK(point_refusal == DSI_REFUSED_NONE);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        close_session(&fake, server, volume, fp);
    }

    for (int second = 0; second <= 1; second++) {
        /* A write handed connected is refused at once, with no wait or reason,
         * at that connection's end or beside a second reconnect. */
        struct case_call reconnecter;
        struct case_call another;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        another = reconnecter;
        writer = reconnecter;
        writer.volume = volume;
        writer.fp = fp;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_arm(AFPC_POINT_SEND_HANDED);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(point_await(AFPC_POINT_SEND_HANDED, 0) == 0);

        if (second) {
            hold_again(&fake);
            CHECK(start_held_reconnect(&fake, &another) == 0);
        } else {
            CHECK(drop_live_session(&fake) == 0);
        }

        point_release(AFPC_POINT_SEND_HANDED);
        CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
        CHECK(point_refusal == DSI_REFUSED_NONE);
        CHECK(point_count(AFPC_POINT_AWAIT_WAIT) == 1);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT)
              == 1U + (unsigned int) second);

        if (second) {
            afp_fake_server_release(&fake);
            CHECK(join_case_call(&another) == 0 && another.result == 0);
        }

        close_session(&fake, server, volume, fp);
    }

    {
        /* A write that waited out an end, refused at the next one beside a
         * reconnect, waits for it and lands, with no attempt of its own. */
        struct case_call ender;
        struct case_call first;
        struct case_call second;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 2;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        first = ender;
        second = ender;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_END_RING);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_arm(AFPC_POINT_SEND_HANDED);
        point_release(AFPC_POINT_END_RING);
        CHECK(join_case_call(&ender) == 0);
        CHECK(point_await(AFPC_POINT_SEND_HANDED, 0) == 0);
        CHECK(start_case_call(&first, reconnect) == 0);
        CHECK(join_case_call(&first) == 0 && first.result == 0);
        point_arm(AFPC_POINT_SEND_RESERVED);
        point_release(AFPC_POINT_SEND_HANDED);
        CHECK(point_await(AFPC_POINT_SEND_RESERVED, 0) == 0);
        CHECK(start_held_reconnect(&fake, &second) == 0);
        point_release(AFPC_POINT_SEND_RESERVED);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 2) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&second) == 0 && second.result == 0);
        CHECK(join_case_call(&writer) == 0 && writer.result == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 2);
        CHECK(afp_fake_server_count(&fake, afpWriteExt) == 1);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write refused at the slot, its connection ended beside a reconnect,
         * is handed that reconnect's failure: one attempt in all. */
        struct case_call reconnecter;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.refuse = afpLogin;
        fake.refuse_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        writer = reconnecter;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_SEND_RESERVED);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_SEND_RESERVED, 0) == 0);
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        point_arm(AFPC_POINT_AWAIT);
        point_release(AFPC_POINT_SEND_RESERVED);
        CHECK(point_await(AFPC_POINT_AWAIT, 0) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 1);
        point_release(AFPC_POINT_AWAIT);
        CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A read waiting beside a reconnect begun before the session's ending
         * mark reads the server's bytes once that reconnect connects. */
        struct case_call reconnecter;
        struct case_call reader;
        unsigned char found;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.read_file = 1;
        fake.data_length = 16;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        reader = reconnecter;
        reader.volume = volume;
        reader.fp = fp;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        CHECK(start_case_call(&reader, read_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        CHECK(afpc_dsi_take_ending(server, DSI_ENDING_SUSPEND, &found));
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(join_case_call(&reader) == 0 && reader.result == 16);
        CHECK(afpc_dsi_clear_ending(server, DSI_ENDING_SUSPEND));
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write waiting out its connection's end returns at the server's
         * removal. */
        struct case_call ender;
        struct case_call remover;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        afp_server_hold(server);
        points_reset();
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        remover = ender;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_END_RING);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        CHECK(start_case_call(&remover, remove_server) == 0);
        CHECK(join_case_call(&remover) == 0 && remover.result == 0);
        CHECK(join_case_call(&writer) == 0 && writer.result < 0);
        point_release(AFPC_POINT_END_RING);
        CHECK(join_case_call(&ender) == 0);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 0);
        ml_close(volume, fp);
        fork_record_put(fp);
        afp_server_release(server);
        afp_fake_server_stop_listening(&fake);
    }

    {
        /* A reconnect's connecting connection's end wakes none of the reads
         * beside it; the reconnect's own end hands them its failure. */
        struct case_call reconnecter;
        struct case_call readers[10];
        unsigned int woke;
        unsigned int quiet;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);

        for (int i = 0; i < 10; i++) {
            readers[i] = reconnecter;
            readers[i].volume = volume;
            readers[i].fp = fp;
            CHECK(start_case_call(&readers[i], read_16) == 0);
        }

        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 10) == 0);
        woke = point_count(AFPC_POINT_END_WOKE);
        quiet = point_count(AFPC_POINT_END_QUIET);
        point_arm(AFPC_POINT_RECONNECT_ENDS);
        afp_fake_server_drop(&fake);
        afp_fake_server_release(&fake);
        CHECK(point_await(AFPC_POINT_RECONNECT_ENDS, 0) == 0);
        CHECK(point_count(AFPC_POINT_END_QUIET) > quiet);
        CHECK(point_count(AFPC_POINT_END_WOKE) == woke);
        CHECK(point_count(AFPC_POINT_AWAIT_WAIT) == 10);
        point_release(AFPC_POINT_RECONNECT_ENDS);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 1);

        for (int i = 0; i < 10; i++) {
            CHECK(join_case_call(&readers[i]) == 0
                  && readers[i].result == -EIO);
        }

        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A write whose end's wake comes once another reconnect has begun waits
         * again beside it and is handed its failure: one attempt in all. */
        struct case_call ender;
        struct case_call reconnecter;
        struct case_call writer;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        fake.refuse = afpLogin;
        fake.refuse_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        points_reset();
        memset(&ender, 0, sizeof(ender));
        ender.server = server;
        reconnecter = ender;
        writer = ender;
        writer.volume = volume;
        writer.fp = fp;
        point_arm(AFPC_POINT_END_RING);
        CHECK(start_case_call(&ender, disconnect) == 0);
        CHECK(point_await(AFPC_POINT_END_RING, 0) == 0);
        CHECK(start_case_call(&writer, write_16) == 0);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        point_arm(AFPC_POINT_END_WAKE);
        point_release(AFPC_POINT_END_RING);
        CHECK(point_await(AFPC_POINT_END_WAKE, 0) == 0);
        CHECK(start_case_call(&reconnecter, reconnect) == 0);
        CHECK(afp_fake_server_wait_held(&fake) == 0);
        point_release(AFPC_POINT_END_WAKE);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 2) == 0);
        CHECK(join_case_call(&ender) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 1);
        CHECK(join_case_call(&writer) == 0 && writer.result == -EIO);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        CHECK(point_refusal == DSI_REFUSED_RECONNECT_FAILED);
        close_session(&fake, server, volume, fp);
    }

    {
        /* A server copy's close waits beside a reconnect under the open lock,
         * an open waiting for that lock: both go on once it connects. */
        struct case_call copier;
        struct case_call opener;
        struct case_call reconnecter;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS | kSupportsCopyfile;
        fake.file_params = 1;
        fake.params_cnid = 7;
        fake.cnid_by_name = 1;
        fake.data_length = SERVER_COPY;
        fake.hold = afpLogin;
        fake.hold_skip = 1;
        CHECK(afp_fake_server_listen(&fake) == 0);
        server = open_session(&fake, &volume, &fp);
        CHECK(ml_open(volume, "/target", O_WRONLY | O_CREAT, &again) == 0);
        fake.params_empty = (uint16_t)(1U << (fake.params_answers + 1));
        again->size = 0;
        points_reset();
        memset(&reconnecter, 0, sizeof(reconnecter));
        reconnecter.server = server;
        copier = reconnecter;
        copier.volume = volume;
        copier.fp = fp;
        copier.out = again;
        opener = reconnecter;
        opener.volume = volume;
        opener.path = "/other";
        point_arm(AFPC_POINT_COPY_CLOSE);
        CHECK(start_case_call(&copier, copy_source) == 0);
        CHECK(point_await(AFPC_POINT_COPY_CLOSE, 0) == 0);
        CHECK(start_case_call(&opener, open_path) == 0);
        CHECK(point_await(AFPC_POINT_OPEN_LOCK, 1) == 0);
        CHECK(start_held_reconnect(&fake, &reconnecter) == 0);
        point_release(AFPC_POINT_COPY_CLOSE);
        CHECK(point_await(AFPC_POINT_AWAIT_WAIT, 1) == 0);
        afp_fake_server_release(&fake);
        CHECK(join_case_call(&reconnecter) == 0 && reconnecter.result == 0);
        CHECK(join_case_call(&copier) == 0
              && copier.result == (int) SERVER_COPY);
        CHECK(join_case_call(&opener) == 0 && opener.result == 0);
        CHECK(afp_fake_server_count(&fake, afpCopyFile) == 1);
        CHECK(point_count(AFPC_POINT_RECONNECT_ATTEMPT) == 1);
        ml_close(volume, opener.out);
        fork_record_put(opener.out);
        ml_close(volume, again);
        fork_record_put(again);
        close_session(&fake, server, volume, fp);
    }

    utest_the_first_take_refuses_the_second(1);
    utest_the_first_take_refuses_the_second(0);
    utest_an_unmount_beside_a_suspend(0);
    utest_an_unmount_beside_a_suspend(1);
    utest_a_refused_unmount_fuse_left_unmounts();
    utest_a_stop_beside_a_refused_unmount_unmounts(0);
    utest_a_stop_beside_a_refused_unmount_unmounts(1);
#ifdef HAVE_LIBFUSE
    utest_fuse_end_beside_a_refused_unmount(0);
    utest_fuse_end_beside_a_refused_unmount(1);
    utest_fuse_end_beside_a_refused_unmount(2);
#endif
    utest_a_status_beside_the_mounts_counts();
    utest_fuse_end_waits_once_beside_a_drain(0);
    utest_fuse_end_waits_once_beside_a_drain(1);
    utest_the_exits_store_wakes_an_unmount();
    utest_a_suspends_clear_leaves_the_exits_name();
    utest_the_second_wait_waits_for_a_later_unmount();
    utest_a_starts_end_wakes_every_wait();
    utest_the_hooks_unmount_goes_on_after_the_exit();
    utest_an_exit_names_itself_on_a_sleeping_session();
    utest_a_resume_beside_another_finds_it_awake();
    utest_a_resume_of_a_live_session_holds_no_send();
    utest_two_resumes_at_once(0);
    utest_two_resumes_at_once(1);
    utest_a_resume_in_a_suspends_tail_fails();
    utest_a_resume_under_the_exits_name_sleeps_on();
    utest_an_exit_waits_for_an_unmount_under_way(0);
    utest_an_exit_waits_for_an_unmount_under_way(1);
    utest_an_unmount_that_lost_bytes_marks_it_first();
    utest_an_exit_that_lost_bytes_marks_it();
    utest_an_exit_reconnects_for_held_bytes(1);
    utest_an_exit_reconnects_for_held_bytes(0);
    utest_an_exit_reaches_a_forgotten_fork();
    utest_an_exit_after_a_failed_suspend_lands_the_bytes();
    utest_an_unmount_after_a_failed_suspend_lands_the_bytes();
    utest_a_writer_after_the_exits_store_writes_through();
    utest_an_exit_logs_a_file_left_holding_bytes();
    utest_a_suspend_reaches_a_forgotten_fork();
    utest_a_failed_suspend_leaves_the_session_awake();
    utest_a_kept_close_waits_for_no_end();
    utest_the_reconnect_sends_its_kept_closes();
    utest_a_reopen_meets_no_kept_close();
    utest_a_close_kept_beside_a_reconnect_leaves_at_its_end(0);
    utest_a_close_kept_beside_a_reconnect_leaves_at_its_end(1);
    utest_a_reconnects_end_clears_its_owner();
    utest_a_writer_finds_the_senders_reconnect_up(0);
    utest_a_writer_finds_the_senders_reconnect_up(1);
    utest_an_exit_drains_beside_the_senders_reconnect();
    utest_a_notice_with_a_message_writes_through_first();
    utest_a_notices_drain_keeps_its_reconnect();
    utest_a_notice_during_a_reconnect_keeps_its_gate();
    utest_a_failed_reconnect_after_a_notice_writes_through();
    utest_a_suspend_drains_past_64_forks();
    utest_a_drain_without_its_array(0);
    utest_a_drain_without_its_array(1);
    utest_a_drain_without_its_array(2);
    utest_an_exit_counts_failed_forks(1);
    utest_an_exit_counts_failed_forks(0);
    utest_an_answered_forgotten_fork_loses_nothing(0);
    utest_an_answered_forgotten_fork_loses_nothing(1);
    utest_a_stream_beside_a_notice_lands_what_returned();
    utest_a_write_beside_a_failed_resume_lands_later();
    utest_a_writer_that_saw_the_mark_writes_through();
    utest_a_drain_waits_for_a_writer_with_no_entry(0);
    utest_a_drain_waits_for_a_writer_with_no_entry(1);
    utest_an_unmount_beside_a_reconnect_tells_of_held_bytes();
    utest_held_bytes_reconnect_once_an_act();
    utest_a_suspend_reconnects_a_dropped_session();
    utest_a_flush_reconnects_past_an_unanswered_continue();
    utest_a_suspend_waits_for_another_threads_reconnect();
    utest_a_suspend_beside_a_failed_resume_finds_it_asleep();
    utest_an_unmount_tells_of_bytes_a_new_session_took();
    utest_an_unmount_tells_of_refused_bytes();
    utest_an_unmount_tells_of_a_write_its_connection_failed();
    utest_an_unmount_tells_of_no_file_closed_since();
    utest_a_window_that_cannot_ask_asks_none_ahead();
    utest_a_file_a_copy_reopens_is_listed_and_tended();
    utest_the_fakes_drop_spares_a_later_status();
    utest_a_read_waits_for_the_senders_reconnect();
    utest_reads_beside_the_senders_failed_reconnect_fail();
    utest_a_send_after_the_forget_fails_the_fork();
    utest_a_refused_reopen_gives_both_reasons();
    utest_a_busy_server_takes_one_attempt_a_call();
    utest_bytes_a_suspend_left_held_land_after_its_clear();
    utest_a_writer_beside_the_senders_failed_reconnect_is_gated();
    utest_a_senders_reconnect_ended_keeps_the_servers_post();
    utest_a_holder_passed_over_queues_its_post();
    utest_a_set_a_mark_refused_waits_for_its_clear();
    utest_a_busy_server_takes_the_senders_one_attempt();
    utest_the_servers_post_outlives_a_refused_act();
    utest_three_posts_at_a_lost_connection_try_twice_at_most();
    utest_bytes_under_the_exits_name_queue_no_post();
    utest_a_write_beside_an_empty_resume_lands();
    utest_two_senders_under_the_suspends_name_are_not_gated();
    utest_a_cached_stat_beside_a_reconnect_waits_for_no_other_file();
    utest_a_change_by_node_waits_out_a_reconnect();
    utest_a_cached_getattr_by_node_waits_out_no_reconnect();
    utest_a_read_back_beside_a_failed_reconnect_reads_nothing();
    utest_a_set_beside_an_empty_resume_lands();
    utest_an_exits_drain_behind_a_held_copy_ends();
    utest_a_drains_send_at_its_new_connections_end_fails_at_once();
    utest_a_drain_stops_at_its_new_connections_end();
    utest_an_end_between_a_creates_sends_deletes_its_file();
    utest_a_created_files_delete_waits_out_a_reconnect(1);
    utest_a_created_files_delete_waits_out_a_reconnect(0);
    utest_an_unanswered_create_open_keeps_its_file();
    utest_a_copys_unsent_close_is_kept();
    utest_a_late_copy_behind_an_unanswered_delete_is_kept();
    utest_the_target_found_again_is_no_late_copy();
    utest_a_copy_the_end_leaves_unanswered_loses_its_fork();
    utest_a_resume_leaves_no_server_time();
    return test_tap_finish();
}
