/*
 *  daemon.c - Stateless daemon main loop
 *
 *  This is the main loop for afpsld (stateless daemon).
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
 * @brief afpsld's entry point: its options, its fork, its listener and its log
 *
 * The top of afpsld, the daemon of the stateless front end.
 * Lane: control.
 * Northbound: libafpsl, over a UNIX socket.
 * Southbound: libafpclient's event loop, which it runs.
 */

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "lib/afp_internal.h"
#include "lib/compat.h"
#include "lib/utils.h"
#include "common/daemon_socket.h"

#include "commands.h"
#include "daemon.h"
#include "stateless_ipc.h"

#define MAX_ERROR_LEN 1024
#define STATUS_LEN 1024

void afp_set_auto_disconnect_on_unmount(int enabled);

static int daemon_log_method = LOG_METHOD_SYSLOG;
static int daemon_log_min_rank = 2; /* Default rank: notice */

static int debug_mode = 0;
static char commandfilename[PATH_MAX];

int get_debug_mode(void)
{
    return debug_mode;
}

static void daemon_set_log_method(int new_method)
{
    daemon_log_method = new_method;
}

static void daemon_set_log_level(int loglevel)
{
    daemon_log_min_rank = loglevel_to_rank(loglevel);
}

/*!
 * @brief Test whether afpsld keeps a message at a level
 *
 * A client's message goes to the client at every level, which its own
 * front end filters.
 *
 * @param[in] priv      the client the message is for, or NULL
 * @param[in] loglevel  the message's level
 * @returns 1 for a client's message, and for a level at or above the
 *          daemon's, 0 otherwise
 */
static int daemon_log_enabled(void *priv, int loglevel)
{
    return priv != NULL || loglevel_to_rank(loglevel) >= daemon_log_min_rank;
}

/*!
 * @brief Add a message to its client's reply, or write it to afpsld's log
 *
 * @param[in] priv      the client the message is for, or NULL
 * @param[in] logtype   the message's type, unused
 * @param[in] loglevel  the message's level
 * @param[in] message   the message
 */
static void daemon_log_for_client(void *priv,
                                  enum logtypes logtype _U_,
                                  int loglevel, const char *message)
{
    struct daemon_client * c = priv;

    if (c) {
        struct afpsl_ipc_log_record record;
        size_t message_len = strlen(message);
        /* Thread-safe access to outgoing_string */
        pthread_mutex_lock(&c->command_string_mutex);

        /* Defensive check: ensure outgoing_string_len is within bounds */
        if (c->outgoing_string_len >= sizeof(c->outgoing_string)) {
            c->outgoing_string_len = 0;
            c->outgoing_string[0] = '\0';
        }

        size_t available = sizeof(c->outgoing_string) - c->outgoing_string_len;

        if (message_len > UINT32_MAX) {
            message_len = UINT32_MAX;
        }

        if (available > sizeof(record)) {
            if (message_len > available - sizeof(record)) {
                message_len = available - sizeof(record);
            }

            record.level = loglevel;
            record.message_len = (uint32_t) message_len;
            memcpy(c->outgoing_string + c->outgoing_string_len, &record,
                   sizeof(record));
            c->outgoing_string_len += sizeof(record);
            memcpy(c->outgoing_string + c->outgoing_string_len, message, message_len);
            c->outgoing_string_len += message_len;
        }

        pthread_mutex_unlock(&c->command_string_mutex);
    } else {
        if (daemon_log_method & LOG_METHOD_SYSLOG) {
            syslog(loglevel, "%s", message);
        }

        if (daemon_log_method & LOG_METHOD_STDOUT) {
            printf("%s\n", message);
        }
    }
}

/*!
 * @brief End every connected server's session, then drop every client
 *
 * Each session end's first steps precede the server's lock: they bound the
 * wait of a command that holds it on a stuck server.
 */
void daemon_forced_ending_hook(void)
{
    size_t count;
    struct afp_server **held = afp_server_hold_listed(&count);

    if (held == NULL) {
        remove_all_clients();
        return;
    }

    for (size_t n = 0; n < count; n++) {
        struct afp_server *s = held[n];

        if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
                == SERVER_STATE_CONNECTED) {
            afp_server_prepare_end(s, 0);
            pthread_mutex_lock(&s->op_mutex);

            for (int i = 0; i < s->num_volumes; i++) {
                struct afp_volume * volume = &s->volumes[i];

                /* The first steps marked each attached volume detaching. */
                if (__atomic_load_n(&volume->attached, __ATOMIC_ACQUIRE)
                        != AFP_VOLUME_DETACHED) {
                    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                                   "Disconnecting from volume %s", volume->volume_name);
                    afp_unmount_volume(volume, 0);
                }
            }

            afp_server_logout(s);
            pthread_mutex_unlock(&s->op_mutex);
        }

        afp_server_release(s);
    }

    free(held);
    remove_all_clients();
}

int daemon_unmount_volume(struct afp_volume * volume)
{
    if (!volume) {
        return -1;
    }

    /* For stateless daemon, we just need to mark it as detached.
     * The actual AFP disconnect will be handled elsewhere. */
    return 0;
}

/* The listener, until daemon_stop_listener() retires it */
static int command_fd_global = -1;

static int startup_listener(void)
{
    return daemon_socket_create(commandfilename, DAEMON_NUM_CLIENTS);
}

void close_commands(int command_fd)
{
    daemon_socket_close(command_fd, commandfilename);
}

/*!
 * @brief Unlink and close the listener, once
 *
 * An exit retires it before it answers, so a client that comes after the
 * answer finds no daemon and starts one, where the daemon that is ending
 * would accept it and then drop it.
 */
void daemon_stop_listener(void)
{
    /* An exit's thread and the end of the loop can both get here. */
    int fd = __atomic_exchange_n(&command_fd_global, -1, __ATOMIC_ACQ_REL);

    if (fd >= 0) {
        rm_fd_and_signal(fd);
        close_commands(fd);
    }
}

static void usage(void)
{
    printf("Netatalk Client %s - AFP Stateless client daemon\n"
           "Usage: afpsld [OPTION]\n"
           "  -l, --logmethod    Either 'syslog' or 'stdout'\n"
           "  -v, --loglevel     LOG_DEBUG|LOG_INFO|LOG_NOTICE|LOG_WARNING|LOG_ERR\n"
           "  -f, --foreground   Do not fork\n"
           "  -d, --debug        Do not fork, debug loglevel, logs to stdout\n",
           NETATALK_CLIENT_VERSION);
}

static struct libafpclient client = {
    .unmount_volume = daemon_unmount_volume,
    .log_for_client = daemon_log_for_client,
    .forced_ending_hook = daemon_forced_ending_hook,
    .scan_extra_fds = daemon_scan_extra_fds,
    .log_enabled = daemon_log_enabled
};

static int daemon_register_afpclient(void)
{
    libafpclient_register(&client);
    return 0;
}

/*!
 * @brief Start afpsld, the daemon that afpcmd and afpc sl talk to
 *
 * @param[in] argc  argument count
 * @param[in] argv  the options
 * @returns 0 once the daemon ends or has gone into the background, or -1
 *          for -h, an unknown option or log level, or a daemon that cannot
 *          start
 */
int main(int argc, char *argv[])
{
    int option_index = 0;
    struct option long_options[] = {
        {"logmethod", 1, 0, 'l'},
        {"loglevel", 1, 0, 'v'},
        {"foreground", 0, 0, 'f'},
        {"debug", 0, 0, 'd'},
        {0, 0, 0, 0},
    };
    int new_log_method = LOG_METHOD_SYSLOG;
    int log_level = LOG_NOTICE;
    int dofork = 1;
    /* getopt_long()'s return is int; specifying the variable to contain
     * this return value as char depends on endian-specific behavior,
     * breaking utterly on big endian (i.e., PowerPC)
     */
    int c;
    int command_fd = -1;
    daemon_register_afpclient();
    /* Stateless daemon should keep server connections alive after volume detach
     * to allow browsing/attaching other volumes */
    afp_set_auto_disconnect_on_unmount(0);

    if (init_uams() < 0) {
        return -1;
    }

    /* Ignore SIGPIPE to prevent daemon from exiting when client disconnects */
    signal(SIGPIPE, SIG_IGN);

    while (1) {
        c = getopt_long(argc, argv, "dfhl:v:", long_options, &option_index);

        if (c == -1) {
            break;
        }

        switch (c) {
        case 'l':
            if (strncmp(optarg, "stdout", 6) == 0) {
                new_log_method = LOG_METHOD_STDOUT;
            } else if (strncmp(optarg, "syslog", 6) == 0) {
                new_log_method = LOG_METHOD_SYSLOG;
            } else {
                printf("Unknown log method %s\n", optarg);
                usage();
            }

            break;

        case 'v': {
            int parsed_loglevel;

            if (string_to_log_level(optarg, &parsed_loglevel) != 0) {
                printf("Unknown log level %s\n", optarg);
                usage();
                return -1;
            }

            log_level = parsed_loglevel;
            break;
        }

        case 'f':
            dofork = 0;
            break;

        case 'd':
            dofork = 0;
            debug_mode = 1;
            new_log_method = LOG_METHOD_STDOUT;
            log_level = LOG_DEBUG;
            break;

        case 'h':
        default:
            usage();
            return -1;
        }
    }

    daemon_set_log_method(new_log_method);
    daemon_set_log_level(log_level);
    snprintf(commandfilename, sizeof(commandfilename), "%s-%d",
             AFPSL_IPC_SOCKET_PATH, geteuid());
    pid_t pid = dofork ? fork() : 0;

    if (pid < 0) {
        goto error;
    }

    if (pid == 0) {
        if (dofork) {
            /* daemonize */
            setsid();
            signal(SIGHUP, SIG_IGN);
            sigset_t empty_mask;
            sigemptyset(&empty_mask);
            sigprocmask(SIG_SETMASK, &empty_mask, NULL);
            /* Redirect standard streams to /dev/null — inherited pipes
             * from the parent can block writes or cause stalls */
            int devnull = open("/dev/null", O_RDWR);

            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);

                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }

            /* Close all inherited file descriptors from the parent */
            long maxfd = sysconf(_SC_OPEN_MAX);

            if (maxfd < 0) {
                maxfd = 1024;
            }

            for (int i = STDERR_FILENO + 1; i < maxfd; i++) {
                close(i);
            }
        }

        if ((command_fd = startup_listener()) < 0) {
            goto error;
        }

        __atomic_store_n(&command_fd_global, command_fd, __ATOMIC_RELEASE);
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Starting up AFP Stateless daemon version %s",
                       NETATALK_CLIENT_VERSION);

        /* Without heartbeats, a call whose command runs 30 s fails early. */
        if (daemon_client_start_heartbeats() < 0) {
            log_for_client(NULL, AFPFSD, LOG_WARNING,
                           "Cannot start the heartbeats of long commands");
        }

        afp_main_loop(command_fd);
        daemon_stop_listener();
    }

    return 0;
error:
    printf("Could not start afpsld\n");
    return -1;
}
