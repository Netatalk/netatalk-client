/*
 *  sender.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief A server's deferred sender: the one thread that takes its port's
 *        posts
 *
 * Part of libafpclient's low level: the deferred sender.
 * Lane: data.
 * Northbound: the mid level.
 * Southbound: the DSI layer, shared lane, reads ahead and writes behind.
 */

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>

#include "afp_internal.h"
#include "ahead.h"
#include "behind.h"
#include "rings.h"
#include "sender.h"

/*! @brief A server's deferred sender: its thread and the server it serves */
struct afp_sender {
    pthread_t thread;
    struct afp_server *server;
};

/*!
 * @brief Take the port's posts in their order until the port closes
 *
 * @param[in] arg  the sender
 * @returns NULL
 */
static void *take_posts(void *arg)
{
    const struct afp_sender *sender = arg;
    int number;

    while ((number = afpc_dsi_port_take(sender->server)) >= 0) {
        afpc_point(AFPC_POINT_PORT_ACT, sender->server);

        if ((unsigned int) number < AFP_POST_BEHIND) {
            ahead_ask(sender->server, (unsigned int) number);
        } else if ((unsigned int) number < AFP_POST_SERVER) {
            behind_act(sender->server, (unsigned int) number);
        } else {
            rings_queue_behind(sender->server);
        }
    }

    return NULL;
}

/*!
 * @brief Make a server's deferred sender: its record and its thread
 *
 * @param[in,out] server  the server, whose mount has not run
 * @returns the sender, or NULL with errno set
 */
struct afp_sender *sender_make(struct afp_server *server)
{
    struct afp_sender *sender = malloc(sizeof(*sender));
    int rc;

    if (!sender) {
        return NULL;
    }

    sender->server = server;
    rc = afpc_point(AFPC_POINT_SENDER_MAKE, server);

    if (rc == 0) {
        rc = pthread_create(&sender->thread, NULL, take_posts, sender);
    }

    if (rc != 0) {
        free(sender);
        errno = rc;
        return NULL;
    }

    return sender;
}

/*!
 * @brief Stop a server's deferred sender: close its port, join its thread
 *        and free its record
 *
 * The server's stop hook, which its removal runs once.
 *
 * @param[in,out] arg  the sender
 */
void sender_stop(void *arg)
{
    struct afp_sender *sender = arg;
    afpc_dsi_port_close(sender->server);
    afpc_point(AFPC_POINT_SENDER_STOP, sender->server);
    pthread_join(sender->thread, NULL);
    free(sender);
}
