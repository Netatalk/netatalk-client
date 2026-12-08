/*
 * test_server_free.c: a server's free and the address list it owns, and
 * the free of a volume's file records
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit test of a server's free, its address list and a volume's file
 *        records
 */

#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "lib/afp_internal.h"
#include "lib/forklist.h"
#include "tap.h"

/* The library's sources build into this test, so this is their
 * freeaddrinfo(): it records each list and frees none, so a list may lie on
 * the test's stack. */
static const struct addrinfo *freed;
static unsigned int frees;

/* Each free() in them calls watched_free(), which counts the frees of the
 * block a case watches. */
static const void *watched;
static unsigned int watched_frees;

void watched_free(void *ptr);

/*!
 * @brief Record a list the library frees
 *
 * @param[in] list  the list
 */
void freeaddrinfo(struct addrinfo *list)
{
    freed = list;
    frees++;
}

/*!
 * @brief Count a free of the watched block, and free the block
 *
 * @param[in] ptr  the block, or NULL
 */
void watched_free(void *ptr)
{
    if (ptr != NULL && ptr == watched) {
        watched_frees++;
    }

    free(ptr);
}

/*!
 * @brief Run the server-free checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    struct sockaddr_in addr;
    struct addrinfo list;
    struct afp_server *server;
    struct afp_volume volume;
    struct afp_file_info *left;
    test_tap_init(argc, argv);
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    memset(&list, 0, sizeof(list));
    list.ai_family = AF_INET;
    list.ai_socktype = SOCK_STREAM;
    list.ai_addr = (struct sockaddr *) &addr;
    list.ai_addrlen = sizeof(addr);
    /* The server owns the list it is given, and frees it with itself. */
    server = afp_server_init(&list);
    CHECK(server != NULL);
    afp_server_release(server);
    CHECK(frees == 1 && freed == &list);
    /* A server given no list frees none. */
    frees = 0;
    server = afp_server_init(NULL);
    CHECK(server != NULL);
    afp_server_release(server);
    CHECK(frees == 0);
    /* An unmount frees the record of a file a new session left without its
     * fork. */
    server = afp_server_init(NULL);
    CHECK(server != NULL);
    memset(&volume, 0, sizeof(volume));
    volume.server = server;
    CHECK(pthread_mutex_init(&volume.open_forks_mutex, NULL) == 0);
    left = calloc(1, sizeof(*left));
    CHECK(left != NULL);
    left->session = afp_server_session_generation(server);
    CHECK(add_opened_fork(&volume, left) == 0);
    forget_open_forks(&volume);
    CHECK(volume.forgotten_forks == left);
    watched = left;
    remove_fork_list(&volume);
    watched = NULL;
    CHECK(watched_frees == 1 && volume.forgotten_forks == NULL);
    pthread_mutex_destroy(&volume.open_forks_mutex);
    afp_server_release(server);
    return test_tap_finish();
}
