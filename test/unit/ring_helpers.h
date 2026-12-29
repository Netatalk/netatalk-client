/*!
 * @file
 * @brief The unit tests' calls on a server's request ring
 */

#ifndef NETATALK_CLIENT_TEST_RING_HELPERS_H_
#define NETATALK_CLIENT_TEST_RING_HELPERS_H_

#include <pthread.h>
#include <stdint.h>
#include <time.h>

#include "lib/afp_internal.h"

/* A reply handler's hold on the loop's thread, which its case lets go */
struct loop_hold {
    pthread_mutex_t lock;
    pthread_cond_t cond;  /*!< signalled as either flag rises */
    int entered;          /*!< whether the loop runs the handler */
    int released;         /*!< whether the case has let it go */
};

uint64_t ring_out(struct afp_server *server);
unsigned int ring_reserved(struct afp_server *server);
uint64_t ring_place_waits(struct afp_server *server);
unsigned int ring_length(struct afp_server *server);
void ring_restarted(struct afp_server *server, struct timespec *restarted);
void ring_backdate(struct afp_server *server, unsigned int seconds);
uint64_t ring_tail(struct afp_server *server);
int ring_lead_wait(struct afp_server *server);
unsigned int ring_called(struct afp_server *server);
int ring_slot_state(struct afp_server *server, uint64_t turn);
int ring_ended(struct afp_server *server, unsigned int generation);
int ring_ended_current(struct afp_server *server);
void ring_await_out(struct afp_server *server, uint64_t count);
void ring_await_reserved(struct afp_server *server, unsigned int count);
void ring_await_place_waits(struct afp_server *server, uint64_t count);
void ring_await_disconnected(struct afp_server *server);
int ring_ask(struct afp_server *server, struct dsi_call *call,
             unsigned char command, unsigned short wait,
             afpc_dsi_reply_handler handler, void *other);
int ring_ask_flags(struct afp_server *server, struct dsi_call *call,
                   unsigned char command, unsigned short wait,
                   afpc_dsi_reply_handler handler, void *other,
                   unsigned char flags);
int hold_the_loop(struct afp_server *server, char *buf, unsigned int size,
                  void *other);
int await_held_loop(struct loop_hold *h);
void release_loop(struct loop_hold *h);
void note_port_take(const struct afp_server *server);
void note_sender_stop(void);
unsigned int noted_take_pops(void);
int await_port(struct afp_server *server);

#endif
