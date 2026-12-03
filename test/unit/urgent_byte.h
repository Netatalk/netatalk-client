#ifndef NETATALK_CLIENT_TEST_URGENT_BYTE_H_
#define NETATALK_CLIENT_TEST_URGENT_BYTE_H_

#include <errno.h>
#include <sys/socket.h>

/*!
 * @brief Send one urgent byte, which has TCP send at once what it holds back
 *
 * Some systems, macOS among them, take no urgent data into a full buffer.
 *
 * @param[in] fd  the socket, whose peer keeps urgent data in its stream
 * @returns 1 for a byte sent, 0 for one refused
 */
static inline int send_urgent_byte(int fd)
{
    socklen_t len = sizeof(int);
    int size = 0;
    int grown;
    int sent = send(fd, "", 1, MSG_OOB | MSG_DONTWAIT) == 1;

    if (!sent && errno == ENOBUFS
            && getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, &len) == 0) {
        grown = size + 1024;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &grown, sizeof(grown));
        sent = send(fd, "", 1, MSG_OOB | MSG_DONTWAIT) == 1;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    }

    return sent;
}

#endif
