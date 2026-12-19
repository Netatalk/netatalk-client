/*!
 * @file
 * @brief A fork's send turn, which its sends take one at a time and in order
 *
 * A primitive over a mutex and a condition, outside libafpclient's layers.
 * Lane: shared.
 * Northbound: the fork's record, the fork list and the writes behind.
 * Southbound: pthreads and the test points.
 */

#ifndef AFPCLIENT_TURN_H
#define AFPCLIENT_TURN_H

#include <pthread.h>

#include "testpoint.h"

enum afp_turn_state {
    AFP_TURN_FREE,
    AFP_TURN_HELD,
    AFP_TURN_HANDED,    /*!< released to a waiter that has yet to take it */
};

struct afp_turn {
    pthread_mutex_t mutex;
    pthread_cond_t handed;
    unsigned int waiters;
    enum afp_turn_state state;
    /*! a try found the turn taken since the release that last freed it */
    unsigned char passed;
};

/*! @brief Make a free turn */
static inline void afp_turn_make(struct afp_turn *turn)
{
    pthread_mutex_init(&turn->mutex, NULL);
    pthread_cond_init(&turn->handed, NULL);
    turn->waiters = 0;
    turn->state = AFP_TURN_FREE;
    turn->passed = 0;
}

/*! @brief Destroy a turn nobody holds or waits for */
static inline void afp_turn_destroy(struct afp_turn *turn)
{
    pthread_cond_destroy(&turn->handed);
    pthread_mutex_destroy(&turn->mutex);
}

/*! @brief Take the turn, waiting for a hand-off where it is not free */
static inline void afp_turn_take(struct afp_turn *turn)
{
    afpc_point(AFPC_POINT_TURN_TAKE, turn);
    pthread_mutex_lock(&turn->mutex);

    /* A handed turn is its waiter's, so a taker that finds one waits too. */
    if (turn->state != AFP_TURN_FREE) {
        turn->waiters++;
        afpc_point(AFPC_POINT_TURN_WAIT, turn);

        do {
            pthread_cond_wait(&turn->handed, &turn->mutex);
        } while (turn->state == AFP_TURN_HELD);

        turn->waiters--;
    }

    turn->state = AFP_TURN_HELD;
    pthread_mutex_unlock(&turn->mutex);
}

/*! @brief Take a free turn (1), or mark a taken one passed (0) */
static inline int afp_turn_try(struct afp_turn *turn)
{
    int taken;
    pthread_mutex_lock(&turn->mutex);
    taken = turn->state == AFP_TURN_FREE;

    if (taken) {
        turn->state = AFP_TURN_HELD;
    } else {
        turn->passed = 1;
    }

    pthread_mutex_unlock(&turn->mutex);
    return taken;
}

/*! @brief Hand the turn to a waiter, or free it: 1 where a try passed it */
static inline int afp_turn_release(struct afp_turn *turn)
{
    int passed = 0;
    pthread_mutex_lock(&turn->mutex);

    /* Every waiter waits for a hand-off, so one wake serves; the holder it
     * hands to keeps the passed mark. */
    if (turn->waiters > 0) {
        turn->state = AFP_TURN_HANDED;
        pthread_cond_signal(&turn->handed);
    } else {
        turn->state = AFP_TURN_FREE;
        passed = turn->passed;
        turn->passed = 0;
    }

    pthread_mutex_unlock(&turn->mutex);
    return passed;
}

#endif
