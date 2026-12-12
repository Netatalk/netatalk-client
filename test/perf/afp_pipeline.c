/*
 * Copyright (c) 2026 Andy Lemin (andylemin)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/*!
 * @file
 * @brief Benchmark of lookups with a window of requests in flight
 *
 * The lookups go through the protocol layer's pipelined FPGetFileDirParms
 * and its call record, as the client's own lookups do.
 */

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/tcp.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "vfs_common.h"

/* The most requests the benchmark keeps in flight: a ring's places */
#define MAX_WINDOW 128

/*! @brief A lookup's place in the window */
struct lookup {
    struct afp_call call;     /*!< its request */
    struct afp_dirent entry;  /*!< its reply's parameters */
};

/*! @brief The session socket's TCP counts at one moment */
struct tcp_counts {
    uint32_t segs_out;        /*!< segments sent, resent ones included */
    uint32_t segs_in;         /*!< segments received */
    uint64_t bytes_sent;      /*!< payload bytes sent, resent ones included */
    uint64_t bytes_received;  /*!< payload bytes received in order */
    uint32_t min_rtt;         /*!< the smallest round trip, microseconds */
};

/* The signal that asked the run to stop, or 0; set on any thread */
static int stopped;

/*!
 * @brief Whether a signal asked the run to stop
 *
 * @returns the signal's number, or 0
 */
static int stop_asked(void)
{
    return __atomic_load_n(&stopped, __ATOMIC_RELAXED);
}

/*!
 * @brief Keep the library's warnings and errors; no other is formatted
 *
 * @param[in] priv      unused
 * @param[in] loglevel  the message's level
 * @returns 1 for a warning or an error, 0 for any other
 */
static int log_wanted(void *priv, int loglevel)
{
    (void) priv;
    return loglevel <= LOG_WARNING;
}

/*!
 * @brief Print a message of the library's
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  unused: log_wanted() picked the levels
 * @param[in] message   the line
 */
static void log_line(void *priv, enum logtypes logtype, int loglevel,
                     const char *message)
{
    (void) priv;
    (void) logtype;
    (void) loglevel;
    fprintf(stderr, "%s\n", message);
}

static struct libafpclient client = {
    .log_for_client = log_line,
    .log_enabled = log_wanted,
};

/*!
 * @brief Ask for the lookup of a directory's file, from the volume's root
 *
 * Waits for a place in the ring when none is free.
 *
 * @param[in]     volume  the volume
 * @param[in]     dir     the directory, a path from the volume's root
 * @param[in]     file    the file's number
 * @param[in,out] l       the lookup's place in the window
 * @returns what afp_getfiledirparms_ask() returns, or -ENAMETOOLONG for a
 *          path the volume's names cannot hold
 */
static int send_lookup(struct afp_volume *volume, const char *dir, int file,
                       struct lookup *l)
{
    char path[PATH_MAX];
    int len = snprintf(path, sizeof(path), "%s/f%d", dir, file);

    if (len < 0 || (size_t) len >= sizeof(path)
            || (volume->path_encoding == kFPLongName && len > UINT8_MAX)) {
        return -ENAMETOOLONG;
    }

    return afp_getfiledirparms_ask(volume, AFP_ROOT_DID, kFPNodeIDBit,
                                   kFPNodeIDBit, path, &l->call, &l->entry);
}

/*!
 * @brief Look up count files, with up to window requests in flight
 *
 * Each next lookup goes as the oldest reply comes.
 *
 * @param[in]  volume   the volume
 * @param[in]  dir      the directory of the files
 * @param[in]  files    how many files the directory holds
 * @param[in]  count    lookups to make
 * @param[in]  window   requests in flight at once, 1 to MAX_WINDOW
 * @param[out] seconds  the run's time
 * @returns 0, or the first failed lookup's result
 */
static int run(struct afp_volume *volume, const char *dir, int files,
               int count, int window, double *seconds)
{
    static struct lookup lookups[MAX_WINDOW];
    int sent = 0;
    int done = 0;
    int rc = 0;
    vfs_timer_start();

    while (done < count) {
        struct lookup *l;

        while (rc == 0 && !stop_asked() && sent < count
                && sent - done < window) {
            rc = send_lookup(volume, dir, sent % files,
                             &lookups[sent % window]);
            sent += rc == 0;
        }

        if (done == sent) {
            break;
        }

        l = &lookups[done % window];

        if (stop_asked()) {
            afp_call_give_up(&l->call);
        } else {
            int result = afp_call_wait(&l->call);

            if (rc == 0) {
                rc = result;
            }
        }

        done++;
    }

    *seconds = (double) vfs_timer_us() / 1e6;
    return rc;
}

/*!
 * @brief Read the session socket's TCP counts
 *
 * @param[in]  server  the server
 * @param[out] counts  receives the counts
 * @returns 0, or -1 with errno set when the session has no socket or the
 *          socket gives none
 */
static int read_tcp(struct afp_server *server, struct tcp_counts *counts)
{
    struct tcp_info info;
    socklen_t len = sizeof(info);
    int fd = __atomic_load_n(&server->fd, __ATOMIC_ACQUIRE);
    memset(&info, 0, sizeof(info));

    if (fd < 0) {
        errno = ENOTCONN;
        return -1;
    }

    if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &len) != 0) {
        return -1;
    }

    counts->segs_out = info.tcpi_segs_out;
    counts->segs_in = info.tcpi_segs_in;
    counts->bytes_sent = info.tcpi_bytes_sent;
    counts->bytes_received = info.tcpi_bytes_received;
    counts->min_rtt = info.tcpi_min_rtt;
    return 0;
}

/*!
 * @brief Write a window's row of the session's TCP counts
 *
 * @param[in,out] net     the network CSV
 * @param[in]     window  the window
 * @param[in]     count   lookups the window made
 * @param[in]     before  the counts at the window's start
 * @param[in]     after   the counts at its end
 */
static void write_counts(FILE *net, int window, int count,
                         const struct tcp_counts *before,
                         const struct tcp_counts *after)
{
    uint32_t segs_out = after->segs_out - before->segs_out;
    uint32_t segs_in = after->segs_in - before->segs_in;
    uint64_t sent = after->bytes_sent - before->bytes_sent;
    uint64_t received = after->bytes_received - before->bytes_received;
    fprintf(net, "%d,%d,%" PRIu32 ",%" PRIu64 ",%" PRIu32 ",%" PRIu64
            ",%.3f,%.3f,%.1f,%.1f,%.3f\n", window, count, segs_out, sent,
            segs_in, received, (double) segs_out / count,
            (double) segs_in / count, (double) sent / count,
            (double) received / count, after->min_rtt / 1000.0);
}

/*!
 * @brief Ask the run to stop on SIGINT or SIGTERM, and end on the next one
 *
 * @param[in] signum  the signal
 */
static void stop(int signum)
{
    if (__atomic_exchange_n(&stopped, signum, __ATOMIC_RELAXED) != 0) {
        _exit(128 + signum);
    }
}

/*!
 * @brief Print the usage and exit
 */
static void usage(void)
{
    fprintf(stderr,
            "usage: %s [-n LOOKUPS] [-k FILES] [-w WINDOW[,WINDOW...]] "
            "[-N NETCSV] [-P PORT] -u USER -p PASSWORD HOST VOLUME DIR\n"
            "  LOOKUPS  lookups to time per window (default: 1024)\n"
            "  FILES    the files f0 to f<FILES-1> in DIR (default: 64)\n"
            "  WINDOW   requests in flight at once, 1 to %d (default: 1)\n"
            "  NETCSV   a file for the session's TCP counts per window\n"
            "  PORT     the server's port (default: 548)\n"
            "  DIR      a directory of the volume, from its root\n",
            vfs_progname, MAX_WINDOW);
    exit(EXIT_USAGE);
}

/*!
 * @brief Read the next window of a comma-separated list
 *
 * @param[in,out] list  the list, moved past the window read
 * @returns the window, or 0 for what is no number from 1 to MAX_WINDOW
 */
static int next_window(const char **list)
{
    char *end;
    long window;
    errno = 0;
    window = strtol(*list, &end, 10);

    if (errno != 0 || end == *list || window < 1 || window > MAX_WINDOW
            || (*end != '\0' && (*end != ',' || end[1] == '\0'))) {
        return 0;
    }

    *list = *end == ',' ? end + 1 : end;
    return (int) window;
}

/*!
 * @brief Log in, attach the volume, and write a CSV row per window
 *
 * @param[in] argc  the number of arguments
 * @param[in] argv  the arguments, as usage() prints them
 * @returns 0, EXIT_USAGE for a bad argument, EXIT_TESTFAIL for a failure, or
 *          128 plus the number of the signal that stopped the run
 */
int main(int argc, char **argv)
{
    struct afp_connection_request request;
    struct tcp_counts before = {0};
    struct tcp_counts after = {0};
    struct afp_server *server;
    struct afp_volume *volume;
    char mesg[MAX_ERROR_LEN];
    unsigned int l = 0;
    const char *windows = "1";
    const char *user = NULL;
    const char *password = NULL;
    const char *netcsv = NULL;
    const char *w;
    FILE *net = NULL;
    char *dir;
    int port = 548;
    int count = 1024;
    int files = 64;
    int opt;
    int rc;
    int ret = 0;
    double seconds;
    vfs_progname = "afp_pipeline";
    /* A signal ends the run with the rows of the windows before it written. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    while ((opt = getopt(argc, argv, "n:k:w:N:P:u:p:")) != -1) {
        switch (opt) {
        case 'n':
            count = (int) vfs_opt_number(optarg, 1, INT_MAX, usage);
            break;

        case 'k':
            files = (int) vfs_opt_number(optarg, 1, INT_MAX, usage);
            break;

        case 'w':
            windows = optarg;
            break;

        case 'N':
            netcsv = optarg;
            break;

        case 'P':
            port = (int) vfs_opt_number(optarg, 1, 65535, usage);
            break;

        case 'u':
            user = optarg;
            break;

        case 'p':
            password = optarg;
            break;

        default:
            usage();
        }
    }

    if (argc - optind != 3 || !user || !password) {
        usage();
    }

    w = windows;

    do {
        if (next_window(&w) == 0) {
            fprintf(stderr, "%s: a window runs from 1 to %d\n", vfs_progname,
                    MAX_WINDOW);
            usage();
        }
    } while (*w != '\0');

    if (netcsv && (net = fopen(netcsv, "w")) == NULL) {
        vfs_fatal("fopen", netcsv);
    }

    if (net) {
        setvbuf(net, NULL, _IOLBF, 0);
    }

    dir = argv[optind + 2];

    /* afpd reads the empty name a trailing slash leaves as the parent. */
    for (size_t n = strlen(dir); n > 0 && dir[n - 1] == '/'; n--) {
        dir[n - 1] = '\0';
    }

    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.username, sizeof(request.url.username), "%s", user);
    snprintf(request.url.password, sizeof(request.url.password), "%s",
             password);
    snprintf(request.url.servername, sizeof(request.url.servername), "%s",
             argv[optind]);
    snprintf(request.url.volumename, sizeof(request.url.volumename), "%s",
             argv[optind + 1]);
    request.url.port = port;
    request.uam_mask = default_uams_mask();
    libafpclient_register(&client);

    if (init_uams() < 0 || afp_main_quick_startup(NULL) != 0) {
        return EXIT_TESTFAIL;
    }

    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    server = afp_server_full_connect(NULL, &request);

    if (!server) {
        fprintf(stderr, "Cannot connect to %s: %s\n", argv[optind],
                strerror(errno));
        return EXIT_TESTFAIL;
    }

    /* A refused volume's detach frees a server that nothing else holds. */
    afp_server_hold(server);
    volume = find_volume_by_name(server, request.url.volumename);
    memset(mesg, 0, sizeof(mesg));

    if (!volume) {
        fprintf(stderr, "%s has no volume %s\n", argv[optind],
                argv[optind + 1]);
        ret = EXIT_TESTFAIL;
    } else if (afp_connect_volume(volume, server, mesg, &l,
                                  sizeof(mesg)) != 0) {
        fprintf(stderr, "Cannot attach %s: %s\n", argv[optind + 1], mesg);
        ret = EXIT_TESTFAIL;
    } else if ((rc = run(volume, dir, files, files, 1, &seconds)) != 0
               && !stop_asked()) {
        fprintf(stderr, "Cannot look up the files of %s: %d\n", dir, rc);
        ret = EXIT_TESTFAIL;
    } else if (!stop_asked()) {
        printf("window,lookups,seconds,lookups_per_second\n");

        if (net) {
            fprintf(net, "window,lookups,tx_segments,tx_bytes,rx_segments,"
                         "rx_bytes,tx_segments_per_lookup,rx_segments_per_lookup,"
                         "tx_bytes_per_lookup,rx_bytes_per_lookup,"
                         "round_trip_ms\n");
        }
    }

    for (w = windows; ret == 0 && !stop_asked() && *w != '\0';) {
        int window = next_window(&w);

        if (net && read_tcp(server, &before) != 0) {
            fprintf(stderr, "Cannot read the session's TCP counts: %s\n",
                    strerror(errno));
            ret = EXIT_TESTFAIL;
            break;
        }

        rc = run(volume, dir, files, count, window, &seconds);

        if (stop_asked()) {
            break;
        }

        if (rc != 0) {
            fprintf(stderr, "A lookup with a window of %d failed: %d\n",
                    window, rc);
            ret = EXIT_TESTFAIL;
        } else if (net && read_tcp(server, &after) != 0) {
            fprintf(stderr, "Cannot read the session's TCP counts: %s\n",
                    strerror(errno));
            ret = EXIT_TESTFAIL;
        } else {
            printf("%d,%d,%.6f,%.1f\n", window, count, seconds,
                   (double) count / seconds);

            if (net) {
                write_counts(net, window, count, &before, &after);
            }
        }
    }

    /* afpd keeps a session whose connection only closes. */
    afp_server_logout(server);
    afp_server_release(server);

    if (net) {
        int failed = ferror(net);

        if (fclose(net) != 0 || failed) {
            fprintf(stderr, "Cannot write %s\n", netcsv);
            ret = EXIT_TESTFAIL;
        }
    }

    return stop_asked() ? 128 + stop_asked() : ret;
}
