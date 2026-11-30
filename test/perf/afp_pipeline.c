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
 * @brief Benchmark of lookups with a window of requests waiting
 */

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/dsi.h"
#include "vfs_common.h"

/* The most requests the benchmark keeps waiting at once */
#define MAX_WINDOW 128

/* A lookup's place in the window */
struct lookup {
    struct dsi_request request;
    struct afp_dirent entry;
};

/* The signal that asked the run to stop, or 0 */
static volatile sig_atomic_t stopped;

/*!
 * @brief Print the library's errors
 *
 * @param[in] priv      unused
 * @param[in] logtype   unused
 * @param[in] loglevel  the line's level
 * @param[in] message   the line
 */
static void log_errors(void *priv, enum logtypes logtype, int loglevel,
                       const char *message)
{
    (void) priv;
    (void) logtype;

    if (loglevel <= LOG_ERR) {
        fprintf(stderr, "%s\n", message);
    }
}

static struct libafpclient client = {
    .log_for_client = log_errors,
};

/*!
 * @brief Send the lookup of a directory's file, from the volume's root
 *
 * @param[in]     volume  the volume
 * @param[in]     dir     the directory, a path from the volume's root
 * @param[in]     file    the file's number
 * @param[in,out] l       the lookup's place in the window
 * @returns what afp_getfiledirparms_ask() returns, or -ENAMETOOLONG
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
                                   kFPNodeIDBit, path, &l->request, &l->entry);
}

/*!
 * @brief Look up count files, with up to window requests waiting at once
 *
 * A lookup the replay cache has no place for goes out after the next reply.
 *
 * @param[in]  volume   the volume
 * @param[in]  dir      the directory of the files
 * @param[in]  files    how many files the directory holds
 * @param[in]  count    lookups to make
 * @param[in]  window   requests waiting at once, 1 to MAX_WINDOW
 * @param[out] seconds  the run's time
 * @returns 0, or the first failed lookup's result
 */
static int run(struct afp_volume *volume, const char *dir, int files,
               int count, int window, double *seconds)
{
    static struct lookup lookups[MAX_WINDOW];
    struct timespec start;
    struct timespec end;
    int sent = 0;
    int done = 0;
    int given_up = 0;
    int rc = 0;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (done < count) {
        struct lookup *l;
        int result;

        while (rc == 0 && !stopped && sent < count && sent - done < window) {
            int sending = send_lookup(volume, dir, sent % files,
                                      &lookups[sent % window]);

            if (sending == -EAGAIN && done < sent) {
                break;
            }

            rc = sending;

            if (rc == 0) {
                sent++;
            }
        }

        if (done == sent) {
            break;
        }

        l = &lookups[done % window];
        given_up = given_up || stopped;
        result = given_up ? afpc_dsi_abandon(volume->server, &l->request)
                 : afpc_dsi_wait(volume->server, &l->request);
        given_up = given_up || afpc_dsi_unanswered(result);

        if (rc == 0 && result != 0) {
            rc = result;
        }

        done++;
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    *seconds = (double)(end.tv_sec - start.tv_sec)
               + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
    return rc;
}

/*!
 * @brief Ask the run to stop on SIGINT or SIGTERM, and end on the next one
 *
 * @param[in] signum  the signal
 */
static void stop(int signum)
{
    if (stopped) {
        _exit(128 + signum);
    }

    stopped = signum;
}

/*!
 * @brief Print the usage and exit
 */
static void usage(void)
{
    fprintf(stderr,
            "usage: %s [-n LOOKUPS] [-k FILES] [-w WINDOW[,WINDOW...]] "
            "[-P PORT] -u USER -p PASSWORD HOST VOLUME DIR\n"
            "  LOOKUPS  lookups to time per window, 0 for none "
            "(default: 1024)\n"
            "  FILES    the files f0 to f<FILES-1> in DIR (default: 64)\n"
            "  WINDOW   requests waiting at once, 1 to %d (default: 1)\n"
            "  PORT     the server's port (default: 548)\n"
            "  DIR      a directory of the volume, from its root\n",
            vfs_progname, MAX_WINDOW);
    exit(2);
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
 * @brief Log in, attach the volume, and print a CSV row per window
 *
 * @param[in] argc  the number of arguments
 * @param[in] argv  the arguments, as usage() prints them
 * @returns 0, 1 for a failed lookup, 2 for a bad argument, login or volume,
 *          or 128 plus the signal's number for a run a signal stopped
 */
int main(int argc, char **argv)
{
    struct afp_connection_request request;
    struct afp_server *server;
    struct afp_volume *volume;
    char mesg[MAX_ERROR_LEN];
    unsigned int l = 0;
    const char *windows = "1";
    const char *user = NULL;
    const char *password = NULL;
    const char *w;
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

    while ((opt = getopt(argc, argv, "n:k:w:P:u:p:")) != -1) {
        switch (opt) {
        case 'n':
            count = (int) vfs_opt_number(optarg, 0, INT_MAX, usage);
            break;

        case 'k':
            files = (int) vfs_opt_number(optarg, 1, INT_MAX, usage);
            break;

        case 'w':
            windows = optarg;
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
            fprintf(stderr, "A window runs from 1 to %d\n", MAX_WINDOW);
            return 2;
        }
    } while (*w != '\0');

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
        return 2;
    }

    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    server = afp_server_full_connect(NULL, &request);

    if (!server) {
        fprintf(stderr, "Cannot connect to %s: %s\n", argv[optind],
                strerror(errno));
        return 2;
    }

    /* A refused volume's detach frees a server that nothing else holds. */
    afp_server_hold(server);
    volume = find_volume_by_name(server, request.url.volumename);
    memset(mesg, 0, sizeof(mesg));

    if (!volume) {
        fprintf(stderr, "%s has no volume %s\n", argv[optind],
                argv[optind + 1]);
        ret = 2;
    } else if (afp_connect_volume(volume, server, mesg, &l,
                                  sizeof(mesg)) != 0) {
        fprintf(stderr, "Cannot attach %s: %s\n", argv[optind + 1], mesg);
        ret = 2;
    } else {
        rc = run(volume, dir, files, files, 1, &seconds);

        if (rc != 0 && !stopped) {
            fprintf(stderr, "Cannot look up the files of %s: %d\n", dir, rc);
            ret = 1;
        } else if (!stopped) {
            printf("window,lookups,seconds,lookups_per_second\n");
        }
    }

    for (w = windows; ret == 0 && !stopped && count > 0 && *w != '\0';) {
        int window = next_window(&w);
        rc = run(volume, dir, files, count, window, &seconds);

        if (stopped) {
            break;
        }

        if (rc != 0) {
            fprintf(stderr, "A lookup with a window of %d failed: %d\n",
                    window, rc);
            ret = 1;
        } else {
            printf("%d,%d,%.6f,%.1f\n", window, count, seconds,
                   (double) count / seconds);
        }
    }

    /* afpd keeps a session whose connection only closes. */
    if (server_still_valid(server)) {
        (void) afp_logout(server, DSI_DEFAULT_TIMEOUT);
    }

    afp_server_release(server);
    return stopped ? 128 + stopped : ret;
}
