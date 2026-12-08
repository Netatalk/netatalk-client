/*!
 * @file
 * @brief The password the unit tests' logins send
 */

#ifndef NETATALK_CLIENT_TEST_LOGIN_PASSWORD_H_
#define NETATALK_CLIENT_TEST_LOGIN_PASSWORD_H_

#include <stdio.h>
#include <unistd.h>

/*!
 * @brief Give the password a test's login sends
 *
 * Made up for the run: the fake server takes any, and Meson's log holds the
 * environment a test inherits, so none comes from there.
 *
 * @returns the process ID's digits
 */
static inline const char *login_password(void)
{
    static char made_up[16];
    snprintf(made_up, sizeof(made_up), "%ld", (long) getpid());
    return made_up;
}

#endif
