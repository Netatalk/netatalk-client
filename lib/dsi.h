/*!
 * @file
 * @brief DSI requests, the request ring and the reply clock of a session
 *
 * The DSI layer's interface; dsi_call.h holds its call interface.
 * Lane: DSI.
 * Northbound: the protocol layer, session layer, event loop and status text.
 */

#ifndef AFPCLIENT_DSI_H
#define AFPCLIENT_DSI_H

#include "afp_internal.h"

/* The seconds a connection's last frame ages before the loop tickles it */
#define DSI_TICKLE_WAIT 30

/*! @brief What the loop's walk reads of a connection, under its state lock */
struct dsi_watch {
    unsigned int generation;  /*!< the connection read: the current one */
    int live;                 /*!< 1 while it is newer than the ring's ended */
    int half_closed;          /*!< 1 once its session end shut its write side */
    int due;                  /*!< 1 when the rule derives a deadline */
    struct timespec deadline; /*!< then its time, on CLOCK_MONOTONIC */
    unsigned int seconds;     /*!< the length the deadline adds to the clock */
    int head;                 /*!< 1 when an OUT slot of a live one leads */
    uint64_t turn;            /*!< that slot's turn */
    int called;               /*!< 1 while that slot holds a call */
    unsigned short requestid; /*!< that slot's request ID */
    /*! that slot's AFP command, or the DSI command of DSI's own exchanges */
    unsigned char command;
    int64_t last_frame;       /*!< CLOCK_MONOTONIC seconds of its last frame */
};

void afpc_dsi_ring_init(struct afp_server *server);
void afpc_dsi_ring_free(struct afp_server *server);
unsigned int afpc_dsi_next_generation(struct afp_server *server);

int afpc_dsi_parse_status(const char *buf, size_t len,
                          struct afp_server_status *status);
int afpc_dsi_getstatus(int fd, struct afp_server_status *status);
void afpc_dsi_sendtickle(struct afp_server *server);
void afpc_dsi_end_sends(struct afp_server *server, int fd);
int afpc_dsi_failed_send_ends_connection(size_t counted, int err);
int afpc_dsi_may_hold(int fd);

/* The loop's walk of a connection, and the ring's part of its end */
void afpc_dsi_watch(struct afp_server *server, struct dsi_watch *watch);
int afpc_dsi_give_up_head(struct afp_server *server, unsigned int generation,
                          uint64_t turn);
int afpc_dsi_end_ring(struct afp_server *server, unsigned int generation,
                      int error);

/* The ending mark's names: the setter of a session end or suspend */
#define DSI_ENDING_NONE 0
#define DSI_ENDING_UNMOUNT 1
#define DSI_ENDING_SUSPEND 2
#define DSI_ENDING_EXIT 3

/* A session's end or suspend: the ending mark, the sleeping flag and the
 * logout's half-close */
int afpc_dsi_take_ending(struct afp_server *server, unsigned char name,
                         unsigned char *found);
void afpc_dsi_store_exit(struct afp_server *server);
int afpc_dsi_clear_ending(struct afp_server *server, unsigned char name);
void afpc_dsi_end_suspend(struct afp_server *server);
int afpc_dsi_take_suspended(struct afp_server *server);
void afpc_dsi_store_suspended(struct afp_server *server);
void afpc_dsi_await_suspend_clear(struct afp_server *server);
int afpc_dsi_is_ending(struct afp_server *server);
void afpc_dsi_half_close(struct afp_server *server);

int afpc_dsi_status(struct afp_server *server, char *text, size_t size);

int afpc_dsi_opensession(struct afp_server *server);

/* The sends; all but afpc_dsi_send_no_reply() wait for their reply */
int afpc_dsi_send(struct afp_server *server, char *msg, int size,
                  unsigned char subcommand, void *other);
int afpc_dsi_send_with_reply(struct afp_server *server, char *msg, int size,
                             unsigned char subcommand, void *other,
                             afpc_dsi_reply_handler reply_handler,
                             struct afp_rx_buffer *stream_buffer);
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size,
                       const char *data, size_t data_len,
                       unsigned char subcommand, void *other);
int afpc_dsi_send_no_reply(struct afp_server *server, char *msg, int size,
                           unsigned char subcommand);
int afpc_dsi_recv(struct afp_server *server);
void afpc_dsi_incoming_closesession(struct afp_server *server);

#endif
