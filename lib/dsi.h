/*!
 * @file
 * @brief DSI requests and reply waits of a session
 *
 * The DSI layer's interface.
 * Lane: DSI.
 * Northbound: the protocol layer, the session layer and the event loop.
 */

#ifndef AFPCLIENT_DSI_H
#define AFPCLIENT_DSI_H

#include "afp_internal.h"

typedef int (*afpc_dsi_reply_handler)(struct afp_server *server, char *buffer,
                                      unsigned int size, void *context);

/* Told as a request ends, under the queue's lock: it must not send or wait */
struct dsi_notice {
    void (*ended)(void *context);
    void *context;
};

/* A queued request, in its sender's storage until it is off the queue */
struct dsi_request {
    unsigned short requestid;
    unsigned char subcommand;
    /*! the DSI command of its frame, which its reply repeats */
    unsigned char dsi_command;
    void *other;
    int wait;
    struct timespec deadline;
    int done_waiting;
    /*! its sending thread's number, which no later thread takes */
    uint64_t sender;
    /*! whether the receiver holds the request, which its sender then keeps */
    int receiving;
    /*! whether the receiver has found a reply to be the request's */
    int replying;
    pthread_cond_t waiting_cond;
    pthread_mutex_t waiting_mutex;
    struct dsi_request *next;
    int return_code;
    unsigned int connection_generation;
    afpc_dsi_reply_handler reply_handler;
    struct afp_rx_buffer *stream_buffer;
    /*! what the request tells once it ends, if anything */
    struct dsi_notice notice;
};

int afpc_dsi_parse_status(const char *buf, size_t len,
                          struct afp_server_status *status);
int afpc_dsi_getstatus(int fd, struct afp_server_status *status);
int afpc_dsi_sendtickle(struct afp_server *server);
void afpc_dsi_end_sends(struct afp_server *server, int fd);
int afpc_dsi_failed_send_ends_connection(size_t counted, int err);
void afpc_dsi_flush_request_queue(struct afp_server *server);
void afpc_dsi_fail_request_queue(struct afp_server *server, int error,
                                 unsigned int generation);

int afpc_dsi_opensession(struct afp_server *server);

int afpc_dsi_send(struct afp_server *server, char *msg, int size, int wait,
                  unsigned char subcommand, void *other);
int afpc_dsi_unanswered(int rc);
unsigned short afpc_dsi_fork(const struct afp_server *server,
                             unsigned int session, unsigned short forkid);
int afpc_dsi_fork_unsent(void);
int afpc_dsi_transfer_wait(const struct afp_server *server, uint64_t bytes,
                           unsigned int bytes_per_second);
int afpc_dsi_send_with_reply(struct afp_server *server, char *msg, int size,
                             int wait, unsigned char subcommand, void *other,
                             afpc_dsi_reply_handler reply_handler,
                             struct afp_rx_buffer *stream_buffer);
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size,
                       const char *data, size_t data_len, int wait,
                       unsigned char subcommand, void *other);
int afpc_dsi_send_async(struct afp_server *server,
                        struct dsi_request *request, char *msg, int size,
                        int wait, unsigned char subcommand, void *other,
                        afpc_dsi_reply_handler reply_handler);
int afpc_dsi_send_data_async(struct afp_server *server,
                             struct dsi_request *request, char *msg,
                             int size, const char *data, size_t data_len,
                             int wait, unsigned char subcommand, void *other,
                             const struct dsi_notice *notice);
void afpc_dsi_start_no_reconnect(void);
int afpc_dsi_wait(struct afp_server *server, struct dsi_request *request);
int afpc_dsi_abandon(struct afp_server *server, struct dsi_request *request);
int afpc_dsi_ended(struct dsi_request *request);
void afpc_dsi_mark(void);
void afpc_dsi_unmark(void);
int afpc_dsi_waited_out(const struct afp_server *server);
void afpc_dsi_wait_all(struct afp_server *server,
                       struct dsi_request *requests, unsigned int count,
                       int *results);
int afpc_dsi_recv(struct afp_server *server);
void afpc_dsi_incoming_closesession(struct afp_server *server);

#define DSI_BLOCK_TIMEOUT -1
#define DSI_DONT_WAIT 0
/* A send's wait for the server's default; no wait in seconds equals it */
#define DSI_DEFAULT_TIMEOUT (-2)
/* The default wait of a server whose type sets no other, and a connect's */
#define DSI_SERVER_DEFAULT_TIMEOUT 5
/* a spun down time capsule can take up to 20 secs to
 * wake up and reply to a mount request */
#define DSI_OPENVOLUME_TIMEOUT 20
#define DSI_LOGIN_TIMEOUT 20
#define DSI_TIMECAPSULE_DEFAULT_TIMEOUT 30
/* The seconds a connection's awaited requests wait for any reply, at least */
#define DSI_REPLY_WAIT 120
/* The most a request's wait grows with its bytes, far inside a 32-bit time_t */
#define DSI_MAX_TRANSFER_WAIT (7 * 24 * 3600)
/* A wait for a request's or reply's data allows for a link this slow */
#define AFP_DATA_BYTES_PER_SECOND (32U * 1024U)
/* Seconds a send waits for room in the socket between looks at its wait */
#define DSI_SEND_LOOK 1

#endif
