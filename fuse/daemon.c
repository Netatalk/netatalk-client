/*
 *  daemon.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2025 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The FUSE manager daemon and a mount's daemon
 *
 * The top of afpfsd, the FUSE front end: the manager and a mount's daemon.
 * Lane: control.
 * Northbound: the command line of client.c, over a UNIX socket.
 * Southbound: libafpclient's event loop and session layer.
 */

#include <sys/param.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fuse.h>

#include "lib/afp_internal.h"
#include "lib/utils.h"
#include "common/daemon_socket.h"

#include "commands.h"
#include "daemon.h"
#include "fuse_ipc.h"
#include "manager.h"

static int debug_mode = 0;
static char commandfilename[PATH_MAX];
static int current_log_method = LOG_METHOD_SYSLOG;
static int current_log_level = LOG_NOTICE;
static int command_fd_global = -1;

/* Forward declarations */
void close_commands(int command_fd);

static void wake_signal_handler(int signum)
{
    (void)signum;
}

static int install_fuse_wake_signal_handler(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = wake_signal_handler;
    sigemptyset(&sa.sa_mask);
    return sigaction(SIGPIPE, &sa, NULL);
}

int get_debug_mode(void)
{
    return debug_mode;
}

void fuse_stop_listener(void)
{
    /* Unlink only once: a replacement daemon may already own this path
     * when the main loop completes its shutdown. The command thread and the
     * FUSE thread can stop it at once, and one takes the descriptor. */
    int fd = __atomic_exchange_n(&command_fd_global, -1, __ATOMIC_ACQ_REL);

    if (fd >= 0) {
        close_commands(fd);
        rm_fd_and_signal(fd);
    }
}

/*!
 * @brief Stop the listener and unmount every connected server's volumes
 *
 * Each server stays held: an unmount, here or on a mount's own thread, can
 * log its session out and remove it. It returns once each has detached.
 */
void fuse_forced_ending_hook(void)
{
    struct afp_volume * volume;
    struct afp_server **held;
    size_t count;
    /* Close and unlink the command listener socket before unmounting */
    fuse_stop_listener();
    held = afp_server_hold_listed(&count);

    if (held == NULL) {
        return;
    }

    for (size_t n = 0; n < count; n++) {
        struct afp_server *s = held[n];

        if (__atomic_load_n(&s->connect_state, __ATOMIC_ACQUIRE)
                == SERVER_STATE_CONNECTED) {
            for (int i = 0; i < s->num_volumes; i++) {
                volume = &s->volumes[i];
#if defined(__APPLE__) || FUSE_USE_VERSION < 30
                int running;
                pthread_mutex_lock(&volume->startup_mutex);
                running = volume->priv != NULL;
                pthread_mutex_unlock(&volume->startup_mutex);

                /* Its FUSE unmount would be refused: no reconnect or mark
                 * starts for a logout that cannot follow. */
                if (running) {
                    char safe_mountpoint[PATH_MAX * 4];
                    sanitize_text(volume->mountpoint, safe_mountpoint,
                                  sizeof(safe_mountpoint));
                    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                                   "%s stays mounted: this build cannot unmount it",
                                   safe_mountpoint);
                    continue;
                }

#endif

                if (__atomic_load_n(&volume->mounted, __ATOMIC_ACQUIRE)
                        == AFP_VOLUME_MOUNTED) {
                    char safe_mountpoint[PATH_MAX * 4];
                    sanitize_text(volume->mountpoint,
                                  safe_mountpoint,
                                  sizeof(safe_mountpoint));
                    log_for_client(NULL, AFPFSD, LOG_NOTICE,
                                   "Unmounting %s", safe_mountpoint);
                }

                afp_unmount_volume(volume, 0);
            }
        }
    }

    /* FUSE's own end of a mount can still be unmounting. */
    for (size_t n = 0; n < count; n++) {
        afp_server_await_unmounts(held[n]);
        afp_server_release(held[n]);
    }

    free(held);
}

/*!
 * @brief Stop a volume's FUSE mount, for the library's unmount of it
 *
 * The handle stays valid while startup_mutex is held: afp_destroy(), which
 * libfuse calls before it frees the handle, clears it under the lock.
 *
 * @param[in,out] volume  the volume, which is unmounting
 * @returns 0, or -1 for no volume or mount point, or for a FUSE mount that
 *          this build cannot stop
 */
int fuse_unmount_volume(struct afp_volume * volume)
{
    char safe_mountpoint[PATH_MAX * 4];
    struct fuse *fuse;
    int destroyed;

    if (!volume || !volume->mountpoint[0]) {
        return -1;
    }

    sanitize_text(volume->mountpoint, safe_mountpoint,
                  sizeof(safe_mountpoint));
    pthread_mutex_lock(&volume->startup_mutex);
    fuse = volume->priv;

    if (fuse == NULL) {
        destroyed = volume->destroyed_while_unmounting;
        pthread_mutex_unlock(&volume->startup_mutex);
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "FUSE handle already cleared for %s - skipping unmount",
                       safe_mountpoint);

        /* FUSE's destroy came during this unmount: its thread is ending. */
        if (destroyed && !pthread_equal(pthread_self(), volume->thread)) {
            pthread_join(volume->thread, NULL);
        }

        return 0;
    }

#if !defined(__APPLE__) && FUSE_USE_VERSION >= 30
    pthread_t self = pthread_self();
    pthread_t vol_thread = volume->thread;
    int is_same_thread = pthread_equal(self, vol_thread);
    int wake_rc = 0;
    fuse_exit(fuse);

    /* fuse_exit() only marks the session as exiting.  Wake the FUSE thread
     * with SIGPIPE, matching libfuse's documented wake path, while main()
     * ensures SIGPIPE cannot terminate the daemon if libfuse has not installed
     * its handler yet.  The FUSE thread owns fuse_main() cleanup. */
    if (!is_same_thread && vol_thread) {
        wake_rc = pthread_kill(vol_thread, SIGPIPE);
    }

    pthread_mutex_unlock(&volume->startup_mutex);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Stopping FUSE filesystem at %s", safe_mountpoint);

    if (wake_rc != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not wake FUSE thread for %s: %s",
                       safe_mountpoint, strerror(wake_rc));
    }

    if (!is_same_thread && vol_thread) {
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "Waiting for FUSE thread to complete");
        pthread_join(vol_thread, NULL);
        log_for_client(NULL, AFPFSD, LOG_DEBUG,
                       "FUSE thread completed for %s", safe_mountpoint);
    }

    return 0;
#else
    pthread_mutex_unlock(&volume->startup_mutex);
    log_for_client(NULL, AFPFSD, LOG_DEBUG,
                   "Programmatic unmount not supported on this platform");
    return -1;
#endif
}


static int startup_listener(void)
{
    return daemon_socket_create(commandfilename, 5); /* Just one at a time */
}

void close_commands(int command_fd)
{
    daemon_socket_close(command_fd, commandfilename);
}

static void usage(void)
{
    printf("Netatalk Client %s - AFP client FUSE daemon\n"
           "Usage: afpfsd [OPTION]\n"
           "  -l, --logmethod    Either 'syslog' or 'stdout'\n"
           "  -v, --loglevel     LOG_DEBUG|LOG_INFO|LOG_NOTICE|LOG_WARNING|LOG_ERR\n"
           "  -f, --foreground   Do not fork\n"
           "  -d, --debug        Do not fork, debug loglevel, log to stdout\n"
           "  -m, --manager      Run as a manager daemon\n"
           "  -r, --ready-fd     Descriptor to write once listening\n"
           "  -s, --socket-id    Socket filename (for per-mount daemon support)\n",
           NETATALK_CLIENT_VERSION);
}


static int remove_other_daemon(void)
{
    int ret = daemon_socket_cleanup_stale(commandfilename);

    if (ret < 0) {
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Daemon is already running and alive\n");
    }

    return ret;
}

/*!
 * @brief Fork into the background, in a session of its own
 *
 * A terminal's signals then miss the daemon, and unless it logs to stdout, a
 * pipe that $(mount_afpfs ...) reads to its end does not stay open.
 *
 * @returns 1 in the child, 0 in the parent or when the fork fails
 */
static int go_background(void)
{
    int null;

    if (fork() != 0) {
        return 0;
    }

    setsid();

    if ((null = open("/dev/null", O_RDWR)) >= 0) {
        dup2(null, STDIN_FILENO);

        if (current_log_method & LOG_METHOD_STDOUT) {
            dup2(STDOUT_FILENO, STDERR_FILENO);
        } else {
            dup2(null, STDOUT_FILENO);
            dup2(null, STDERR_FILENO);
        }

        if (null > STDERR_FILENO) {
            close(null);
        }
    }

    return 1;
}

/*!
 * @brief Start afpfsd as the manager or as the daemon of a mount
 *
 * A background start returns 0 even if fork() fails.
 *
 * @param[in] argc  argument count
 * @param[in] argv  the options
 * @returns 0; 1 for a mount's daemon a signal ended or that lost written bytes;
 *          -1 for a bad option, a failed start or another daemon on the socket
 */
int main(int argc, char *argv[])
{
    int option_index = 0;
    struct option long_options[] = {
        {"logmethod", 1, 0, 'l'},
        {"loglevel", 1, 0, 'v'},
        {"foreground", 0, 0, 'f'},
        {"debug", 0, 0, 'd'},
        {"socket-id", 1, 0, 's'},
        {"manager", 0, 0, 'm'},
        {"ready-fd", 1, 0, 'r'},
        {0, 0, 0, 0},
    };
    int new_log_method = LOG_METHOD_SYSLOG;
    int log_method_set = 0;
    int log_level = LOG_NOTICE;
    int dofork = 1;
    int manager_mode = 0;
    int ready_fd = -1;
    /* getopt_long()'s return is int; specifying the variable to contain
     * this return value as char depends on endian-specific behavior,
     * breaking utterly on big endian (i.e., PowerPC)
     */
    int c;
    int command_fd = -1;
    const char *socket_id = NULL;

    while (1) {
        c = getopt_long(argc, argv, "dfhl:mr:s:v:",
                        long_options, &option_index);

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
                return -1;
            }

            log_method_set = 1;
            break;

        case 'f':
            dofork = 0;
            break;

        case 'd':
            dofork = 0;
            debug_mode = 1;
            new_log_method = LOG_METHOD_STDOUT;
            log_level = LOG_DEBUG;
            break;

        case 'm':
            manager_mode = 1;
            break;

        case 's':
            socket_id = optarg;
            break;

        case 'r': {
            char *end;
            long fd = strtol(optarg, &end, 10);

            if (*optarg == '\0' || *end != '\0' || fd < 0 || fd > INT_MAX) {
                printf("Unknown ready descriptor %s\n", optarg);
                usage();
                return -1;
            }

            ready_fd = (int) fd;
            break;
        }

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

        case 'h':
        default:
            usage();
            return -1;
        }
    }

    /* If running in foreground and log method wasn't explicitly set, use stdout */
    if (dofork == 0 && !log_method_set) {
        new_log_method = LOG_METHOD_STDOUT;
    }

    /* Apply log settings early, before any daemon code or fork */
    fuse_set_log_method(new_log_method);
    fuse_set_log_level(log_level);
    current_log_method = new_log_method;
    current_log_level = log_level;

    if (new_log_method & LOG_METHOD_SYSLOG) {
        openlog("afpfsd", LOG_PID | LOG_CONS, LOG_DAEMON);
    }

    /* If logging to stdout, enable line buffering for timely output */
    if (new_log_method & LOG_METHOD_STDOUT) {
        setvbuf(stdout, NULL, _IOLBF, 0);
    }

    if (install_fuse_wake_signal_handler() != 0) {
        log_for_client(NULL, AFPFSD, LOG_WARNING,
                       "Could not install FUSE wake signal handler: %s",
                       strerror(errno));
    }

    /* Now register the client callback and initialize UAMs with logging ready */
    fuse_register_afpclient();

    if (init_uams() < 0) {
        return -1;
    }

    if (socket_id != NULL) {
        snprintf(commandfilename, sizeof(commandfilename), "%s", socket_id);
    } else {
        snprintf(commandfilename, sizeof(commandfilename), "%s-%d",
                 AFPFSD_IPC_SOCKET_PATH, geteuid());
    }

    /* Mount daemons (not manager) should auto-shutdown when last volume unmounts */
    if (socket_id != NULL && !manager_mode) {
        afp_set_auto_shutdown_on_unmount(1);
    }

    if (remove_other_daemon() < 0) {
        return -1;
    }

    if ((!dofork) || go_background()) {
        if (manager_mode) {
            return run_manager_daemon(commandfilename, current_log_method,
                                      current_log_level);
        }

        /* Run mount daemon */
        if ((command_fd = startup_listener()) < 0) {
            goto error;
        }

        /* The daemon's starter, afpc or the manager, waits for this byte. */
        if (ready_fd >= 0) {
            if (write(ready_fd, "", 1) != 1) {
                log_for_client(NULL, AFPFSD, LOG_WARNING,
                               "Could not tell the starter the daemon listens: %s",
                               strerror(errno));
            }

            close(ready_fd);
        }

        command_fd_global = command_fd;
        log_for_client(NULL, AFPFSD, LOG_NOTICE,
                       "Starting up AFP FUSE controller daemon version %s", NETATALK_CLIENT_VERSION);
        afp_main_loop(command_fd);
        fuse_stop_listener();
        return afp_bytes_lost_take() || !loop_hook_returned();
    }

    return 0;
error:
    printf("Could not start afpfsd\n");
    return -1;
}
