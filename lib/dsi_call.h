/*!
 * @file
 * @brief A request's call record, and the DSI layer's calls on it
 *
 * The DSI layer's call interface, apart from dsi.h.
 * Lane: DSI.
 * Northbound: the protocol and session layers, low level, rings, raw command.
 */

#ifndef AFPCLIENT_DSI_CALL_H
#define AFPCLIENT_DSI_CALL_H

#include <stddef.h>
#include <stdint.h>

struct afp_rx_buffer;
struct afp_server;

typedef int (*afpc_dsi_reply_handler)(struct afp_server *server, char *buffer,
                                      unsigned int size, void *context);

/* The seconds a request may lead its connection unanswered before the server
 * counts as stuck: the same as afpd's limit for a silent client */
#define DSI_REPLY_WAIT 120
#define DSI_NO_LIMIT 0

/* The open value of a window's gate; any other value closes it */
#define DSI_GATE_OPEN 1U

/*! @brief A post to the deferred sender, in its owner's storage */
struct dsi_post {
    /* Under the state lock */
    struct dsi_post *next;
    unsigned char queued;   /*!< on the port's list */
    unsigned int number;    /*!< the number the port's take gives, set once */
};

/* Why a send was refused, as the step that refused it wrote */
#define DSI_REFUSED_NONE 0
/* A reconnect this send began, or one it was handed, did not connect */
#define DSI_REFUSED_RECONNECT_FAILED 1

/*! @brief A caller's record of one request, in the caller's own storage */
struct dsi_call {
    void *other;                          /*!< where the reply goes */
    /*! the reply's parser, or NULL for its AFP command's own */
    afpc_dsi_reply_handler reply_handler;
    struct afp_rx_buffer *stream_buffer;  /*!< a read's data, or NULL */
    uint64_t turn;                        /*!< its slot's turn */
    /*! DSI_REFUSED_*, written on the sender's thread */
    unsigned char refusal;
    /* Under the state lock */
    int result;  /*!< the reply's result, or the failure that ended it */
    int done;    /*!< 1 once result is final */
    struct dsi_post *armed;  /*!< the post its end queues, or NULL */
    /*! the owner's work at the call's end, after the state lock; or NULL */
    void (*finish)(void *owner);
    void *owner;                      /*!< the finish's argument */
    struct dsi_call *finish_next;     /*!< the next on the list of finishes */
};

/* A send that starts no reconnect, refused on a dropped connection */
#define DSI_SEND_NO_RECONNECT 0x01U
/* A read ahead, refused while the session ends or suspends */
#define DSI_SEND_ASK_AHEAD 0x02U

/*! @brief One request a send puts on the wire, and where its reply goes */
struct dsi_outgoing {
    /*! DSI header first, at any address; the send sets its length and ID */
    char *head;
    size_t head_len;
    const char *data;        /*!< bytes sent after head, or NULL */
    size_t data_len;
    /*! the AFP command, or the DSI command of DSI's own exchanges */
    unsigned char command;
    /*! seconds it may lead its connection unanswered, or DSI_NO_LIMIT */
    unsigned short wait;
    void *other;             /*!< where the reply goes */
    /*! the reply's parser, or NULL for its AFP command's own */
    afpc_dsi_reply_handler reply_handler;
    struct afp_rx_buffer *stream_buffer;  /*!< a read's data, or NULL */
    unsigned char flags;     /*!< DSI_SEND_* */
    /*! a window's gate, which must read DSI_GATE_OPEN at the slot, or NULL */
    const unsigned char *gate;
};

unsigned short afpc_dsi_command_wait(unsigned char command);

/* A NULL call waits for no reply; it takes a slot and starts no reconnect */
int afpc_dsi_call_send(struct afp_server *server, struct dsi_call *call,
                       const struct dsi_outgoing *out);
int afpc_dsi_call_wait(struct afp_server *server, struct dsi_call *call);
int afpc_dsi_call_done(struct afp_server *server,
                       const struct dsi_call *call);
void afpc_dsi_call_give_up(struct afp_server *server, struct dsi_call *call);
int afpc_dsi_call_arm_finish(struct afp_server *server, struct dsi_call *call,
                             void (*finish)(void *owner), void *owner);

/* The completion port: posts to the deferred sender, taken in their order */
void afpc_dsi_post_init(struct dsi_post *post, unsigned int number);
void afpc_dsi_post_arm(struct afp_server *server, struct dsi_post *post,
                       struct dsi_call *call);
void afpc_dsi_post_queue(struct afp_server *server,
                         struct dsi_post *const *posts, size_t count);
uint64_t afpc_dsi_calls_done(struct afp_server *server, struct dsi_post *post,
                             struct dsi_call *const *calls, unsigned int count,
                             int *results);
int afpc_dsi_port_take(struct afp_server *server);
void afpc_dsi_port_drop(struct afp_server *server, unsigned int from,
                        unsigned int to);
void afpc_dsi_port_close(struct afp_server *server);

#endif
