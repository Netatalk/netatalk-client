/*!
 * @file
 * @brief The unit tests' point function, for afpc_set_test_point(): each
 *        point's arrivals counted, a held point's threads kept until let go
 */

#ifndef NETATALK_CLIENT_TEST_POINTS_H_
#define NETATALK_CLIENT_TEST_POINTS_H_

#include <pthread.h>
#include <time.h>

#include "afp_fake_server.h"
#include "lib/testpoint.h"

static pthread_mutex_t point_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t point_cond = PTHREAD_COND_INITIALIZER;
static unsigned int point_arrivals[128];
static int point_held = -1;

/*!
 * @brief Count the arrival, and keep the thread while a case holds the point
 *
 * @param[in] point   the point reached
 * @param[in] object  unused
 * @returns 0
 */
static inline int test_points(enum afpc_point point, void *object)
{
    (void) object;
    pthread_mutex_lock(&point_lock);

    if ((unsigned int) point < sizeof(point_arrivals)
            / sizeof(point_arrivals[0])) {
        point_arrivals[point]++;
    }

    pthread_cond_broadcast(&point_cond);

    while (point_held == (int) point) {
        pthread_cond_wait(&point_cond, &point_lock);
    }

    pthread_mutex_unlock(&point_lock);
    return 0;
}

/*!
 * @brief A point's arrivals so far
 *
 * @param[in] point  the point
 * @returns them
 */
static inline unsigned int point_count(enum afpc_point point)
{
    unsigned int n;
    pthread_mutex_lock(&point_lock);
    n = point_arrivals[point];
    pthread_mutex_unlock(&point_lock);
    return n;
}

/*!
 * @brief Wait for a point's arrivals to pass a count
 *
 * @param[in] point  the point
 * @param[in] past   the count
 * @returns 0 once passed, or -1 at the fake server's dead wait
 */
static inline int point_await(enum afpc_point point, unsigned int past)
{
    struct timespec until;
    int passed;
    int waited = 0;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += AFP_FAKE_SERVER_DEAD_WAIT;
    pthread_mutex_lock(&point_lock);

    while (point_arrivals[point] <= past && waited == 0) {
        waited = pthread_cond_timedwait(&point_cond, &point_lock, &until);
    }

    passed = point_arrivals[point] > past;
    pthread_mutex_unlock(&point_lock);
    return passed ? 0 : -1;
}

/*!
 * @brief Hold the threads that reach a point, or let them go
 *
 * @param[in] point  the point, or -1 to let the held point's threads go
 */
static inline void point_hold(int point)
{
    pthread_mutex_lock(&point_lock);
    point_held = point;
    pthread_cond_broadcast(&point_cond);
    pthread_mutex_unlock(&point_lock);
}

#endif
