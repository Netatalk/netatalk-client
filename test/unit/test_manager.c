/*
 *  test_manager.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Unit test of afpfsd's manager: the exit's answer from its daemons'
 *        exit statuses, and an unmount forwarded whole
 */

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "fuse/fuse_ipc.h"
#include "fuse/manager.h"
#include "lib/client.h"
#include "lib/testpoint.h"
#include "tap.h"

/* The end of a hung case's wait, never a pace */
#define DEAD_WAIT_MS 60000

/* The children the manager records: how each ends once told */
enum { CLEAN, LOSES, KILLED, UNMOUNTED, STAYS, CHILDREN };

struct child {
    pid_t pid;
    int release;    /*!< the write end of the pipe the child waits on */
    int listener;   /*!< the case's listener on the child's socket */
    char socket[PATH_MAX];
    char mountpoint[AFPFSD_IPC_MOUNTPOINT_LEN];
};

static pthread_mutex_t points_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t points_cond = PTHREAD_COND_INITIALIZER;
static unsigned int manager_waits;
/* The mount points whose dead mounts the reap cannot release */
static const char *staying_mounts[2];

/*!
 * @brief Count the manager's waits for a command, and keep one dead mount
 *
 * @param[in] point   the point
 * @param[in] object  the reaped daemon's mount point at the release
 * @returns 1 at the release of a staying mount, else 0
 */
static int count_point(enum afpc_point point, void *object)
{
    if (point == AFPC_POINT_MANAGER_RELEASE) {
        return strcmp(object, staying_mounts[0]) == 0
               || strcmp(object, staying_mounts[1]) == 0;
    }

    if (point == AFPC_POINT_MANAGER_WAIT) {
        pthread_mutex_lock(&points_mutex);
        manager_waits++;
        pthread_cond_broadcast(&points_cond);
        pthread_mutex_unlock(&points_mutex);
    }

    return 0;
}

/*!
 * @brief Wait until the manager has waited for a command, so it listens
 *
 * @returns 0, or -1 at the dead wait
 */
static int await_listening(void)
{
    struct timespec deadline;
    int ret = 0;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += DEAD_WAIT_MS / 1000;
    pthread_mutex_lock(&points_mutex);

    while (manager_waits == 0 && ret == 0) {
        ret = pthread_cond_timedwait(&points_cond, &points_mutex, &deadline);
    }

    pthread_mutex_unlock(&points_mutex);
    return ret == 0 ? 0 : -1;
}

/*!
 * @brief Drop the manager's log lines, which would land in the TAP stream
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused
 * @param[in] message   unused
 */
static void discard_log(void *priv, enum logtypes logtype, int loglevel,
                        const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;
    (void) message;
}

static struct libafpclient quiet_client = {
    .log_for_client = discard_log,
};

/*!
 * @brief Read a whole message, each read waiting up to the dead wait
 *
 * @param[in]  fd      the socket
 * @param[out] buffer  receives the bytes
 * @param[in]  length  bytes to read
 * @returns 0, or -1 at the dead wait, an error or the peer's end
 */
static int read_within(int fd, void *buffer, size_t length)
{
    char *cursor = buffer;

    while (length > 0) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        ssize_t got;

        if (poll(&pfd, 1, DEAD_WAIT_MS) != 1
                || (got = read(fd, cursor, length)) <= 0) {
            return -1;
        }

        cursor += got;
        length -= (size_t) got;
    }

    return 0;
}

/*!
 * @brief Take a connection on a listener, waiting up to the dead wait
 *
 * @param[in] listener  the listener
 * @returns the connection, or -1
 */
static int accept_within(int listener)
{
    struct pollfd pfd = { listener, POLLIN, 0 };
    return poll(&pfd, 1, DEAD_WAIT_MS) == 1 ? accept(listener, NULL, NULL)
           : -1;
}

/*!
 * @brief Make a socket's address
 *
 * @param[out] sa    receives the address
 * @param[in]  path  the socket's path
 */
static void address_of(struct sockaddr_un *sa, const char *path)
{
    memset(sa, 0, sizeof(*sa));
    sa->sun_family = AF_UNIX;
    snprintf(sa->sun_path, sizeof(sa->sun_path), "%s", path);
}

/*!
 * @brief Connect to a listening socket
 *
 * @param[in] path  the socket's path
 * @returns the connection, or -1
 */
static int connect_to(const char *path)
{
    struct sockaddr_un sa;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    address_of(&sa, path);

    if (fd >= 0 && connect(fd, (struct sockaddr *) &sa, sizeof(sa)) != 0) {
        close(fd);
        fd = -1;
    }

    return fd;
}

/*!
 * @brief Fork a child the manager records, with the case's listener on its
 *        socket, which ends with a status once released or the case has ended
 *
 * @param[in,out] children  the children, those before i started
 * @param[in]     i         the child's index, its socket and mount point named
 * @param[in]     status    its exit status
 * @returns 0, or -1 when the listener, the pipe or the fork fails
 */
static int start_child(struct child *children, int i, int status)
{
    struct child *c = &children[i];
    struct sockaddr_un sa;
    int release[2];
    address_of(&sa, c->socket);

    if ((c->listener = socket(AF_UNIX, SOCK_STREAM, 0)) < 0
            || bind(c->listener, (struct sockaddr *) &sa, sizeof(sa)) != 0
            || listen(c->listener, 5) != 0 || pipe(release) != 0) {
        return -1;
    }

    if ((c->pid = fork()) < 0) {
        return -1;
    }

    if (c->pid == 0) {
        char byte;
        close(release[1]);

        /* The case's end then releases every child. */
        for (int j = 0; j < i; j++) {
            close(children[j].release);
        }

        while (read(release[0], &byte, 1) < 0 && errno == EINTR) {
            continue;
        }

        _exit(status);
    }

    close(release[0]);
    c->release = release[1];
    add_child(c->pid, c->socket, c->mountpoint, "", -1);
    return 0;
}

/*!
 * @brief Run the manager on its own thread
 *
 * @param[in] socket_name  the manager's socket
 * @returns run_manager_daemon()'s answer, cast
 */
static void *run_manager(void *socket_name)
{
    return (void *)(intptr_t) run_manager_daemon(socket_name,
                                                 LOG_METHOD_STDOUT,
                                                 LOG_NOTICE);
}

/*!
 * @brief An unmount whose request asks for no refusal reaches the mount's
 *        daemon whole, and its answer the asker
 *
 * @param[in] manager_socket  the manager's socket
 * @param[in] c               the recorded child whose mount is unmounted
 * @returns 0, or the step that failed
 */
static int utest_an_unmount_is_forwarded_whole(const char *manager_socket,
                                               const struct child *c)
{
    struct afpfsd_ipc_unmount_request req;
    struct afpfsd_ipc_response answer = { AFPFSD_IPC_RESULT_OK, 0 };
    struct afpfsd_ipc_response got;
    char command[1 + sizeof(req)];
    char forwarded[sizeof(command)];
    int asker;
    int daemon;
    int ret = 0;
    memset(&req, 0, sizeof(req));
    snprintf(req.mountpoint, sizeof(req.mountpoint), "%s", c->mountpoint);
    req.unrefusable = 1;
    command[0] = AFPFSD_IPC_COMMAND_UNMOUNT;
    memcpy(command + 1, &req, sizeof(req));

    if ((asker = connect_to(manager_socket)) < 0) {
        return 1;
    }

    if (afpfsd_ipc_write_all(asker, command, sizeof(command)) != 0) {
        ret = 2;
    } else if ((daemon = accept_within(c->listener)) < 0) {
        ret = 3;
    } else {
        if (read_within(daemon, forwarded, sizeof(forwarded)) != 0) {
            ret = 4;
        } else if (memcmp(forwarded, command, sizeof(command)) != 0) {
            ret = 5;
        } else if (afpfsd_ipc_write_all(daemon, &answer, sizeof(answer)) != 0) {
            ret = 6;
        } else if (read_within(asker, &got, sizeof(got)) != 0
                   || got.result != AFPFSD_IPC_RESULT_OK) {
            ret = 7;
        }

        close(daemon);
    }

    close(asker);
    return ret;
}

/*!
 * @brief The exit answers once its daemons have ended: an error naming in
 *        one line the one that exited 1 and the mount it left, the one a
 *        signal ended and the other mount that stays, and no other
 *
 * @param[in]     manager_socket  the manager's socket
 * @param[in,out] children        the recorded children, all running
 * @param[in]     manager         the manager's thread
 * @returns 0, or the step that failed
 */
static int utest_the_exit_answers_from_the_statuses(
    const char *manager_socket, struct child *children, pthread_t manager)
{
    char text[AFPFSD_IPC_MAX_RESPONSE + 1];
    char line[PATH_MAX + 64];
    char twice[PATH_MAX + 64];
    unsigned char exit_byte = AFPFSD_IPC_COMMAND_EXIT;
    struct afpfsd_ipc_response got;
    void *returned;
    int asker;
    int ret = 0;

    if ((asker = connect_to(manager_socket)) < 0) {
        return 1;
    }

    if (afpfsd_ipc_write_all(asker, &exit_byte, 1) != 0) {
        close(asker);
        return 2;
    }

    /* Each tell is taken before any child ends. */
    for (int i = 0; i < CHILDREN && ret == 0; i++) {
        unsigned char told = 0;
        int fd = accept_within(children[i].listener);

        if (fd < 0 || read_within(fd, &told, 1) != 0
                || told != AFPFSD_IPC_COMMAND_EXIT) {
            ret = 3;
        }

        if (fd >= 0) {
            close(fd);
        }
    }

    for (int i = 0; i < CHILDREN && ret == 0; i++) {
        if (i == KILLED ? kill(children[i].pid, SIGKILL) != 0
                : write(children[i].release, "", 1) != 1) {
            ret = 4;
        }
    }

    if (ret == 0 && (read_within(asker, &got, sizeof(got)) != 0
                     || got.len > AFPFSD_IPC_MAX_RESPONSE
                     || read_within(asker, text, got.len) != 0)) {
        ret = 5;
    }

    close(asker);

    if (ret != 0) {
        return ret;
    }

    text[got.len] = '\0';

    if (got.result != AFPFSD_IPC_RESULT_ERROR) {
        return 6;
    }

    snprintf(line, sizeof(line),
             "The daemon of %s exited with status 1, and its mount could not "
             "be released\n", children[LOSES].mountpoint);

    if (strstr(text, line) == NULL) {
        return 7;
    }

    snprintf(line, sizeof(line), "The daemon of %s ended with signal %d\n",
             children[KILLED].mountpoint, SIGKILL);

    if (strstr(text, line) == NULL) {
        return 8;
    }

    snprintf(line, sizeof(line), "The mount at %s could not be released\n",
             children[STAYS].mountpoint);

    if (strstr(text, line) == NULL) {
        return 9;
    }

    snprintf(line, sizeof(line), "The daemon of %s ",
             children[STAYS].mountpoint);
    snprintf(twice, sizeof(twice), "The mount at %s ",
             children[LOSES].mountpoint);

    if (strstr(text, children[CLEAN].mountpoint) != NULL
            || strstr(text, children[UNMOUNTED].mountpoint) != NULL
            || strstr(text, line) != NULL || strstr(text, twice) != NULL) {
        return 10;
    }

    if (pthread_join(manager, &returned) != 0 || returned != NULL) {
        return 11;
    }

    return 0;
}

/*!
 * @brief Check the manager's exit and an unmount it forwards
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    static const int statuses[CHILDREN] = { 0, 1, 0, 0, 0 };
    char dir[] = "/tmp/test_manager.XXXXXX"; //NOSONAR c:S5443: mkdtemp() makes it, with a random name and mode 0700
    char manager_socket[PATH_MAX];
    struct child children[CHILDREN];
    sigset_t taken;
    pthread_t manager;
    test_tap_init(argc, argv);
    /* As afpfsd's main(): the exit's write to a closed asker answers EPIPE. */
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&quiet_client);
    afpc_set_test_point(count_point);
    /* Only the manager's thread, which unblocks them, takes its signals. */
    sigemptyset(&taken);
    sigaddset(&taken, SIGCHLD);
    sigaddset(&taken, SIGINT);
    sigaddset(&taken, SIGTERM);
    CHECK(pthread_sigmask(SIG_BLOCK, &taken, NULL) == 0);
    CHECK(mkdtemp(dir) != NULL);
    snprintf(manager_socket, sizeof(manager_socket), "%s/m", dir);
    memset(children, 0, sizeof(children));

    /* Recorded before the manager's thread starts, which orders the list. */
    for (int i = 0; i < CHILDREN; i++) {
        snprintf(children[i].socket, sizeof(children[i].socket), "%s/m-%d",
                 dir, i);
        snprintf(children[i].mountpoint, sizeof(children[i].mountpoint),
                 "%s/mnt-%d", dir, i);
        CHECK(start_child(children, i, statuses[i]) == 0);
    }

    staying_mounts[0] = children[STAYS].mountpoint;
    staying_mounts[1] = children[LOSES].mountpoint;
    CHECK(pthread_create(&manager, NULL, run_manager, manager_socket) == 0);
    CHECK(await_listening() == 0);
    /* On macOS the manager's sigprocmask() unblocks them in every thread. */
    CHECK(pthread_sigmask(SIG_BLOCK, &taken, NULL) == 0);
    TEST_int(utest_an_unmount_is_forwarded_whole(manager_socket,
                                                 &children[UNMOUNTED]), 0,
             "an unmount that may not be refused reaches the daemon whole, "
             "and its answer the asker");
    TEST_int(utest_the_exit_answers_from_the_statuses(manager_socket,
                                                      children, manager), 0,
             "the exit answers once its daemons have ended, naming in one "
             "line the one that exited 1 and the mount it left, the one a "
             "signal ended and the other mount that stays, and no other");

    for (int i = 0; i < CHILDREN; i++) {
        close(children[i].listener);
        close(children[i].release);
        unlink(children[i].socket);
    }

    rmdir(dir);
    return test_tap_finish();
}
