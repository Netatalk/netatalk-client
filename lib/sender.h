/*!
 * @file
 * @brief A server's deferred sender: its make and its stop
 *
 * The deferred sender's interface, part of the low level.
 * Lane: data.
 * Northbound: the mid level.
 */

#ifndef AFPCLIENT_SENDER_H
#define AFPCLIENT_SENDER_H

struct afp_sender;
struct afp_server;

struct afp_sender *sender_make(struct afp_server *server);
void sender_stop(void *arg);

#endif
