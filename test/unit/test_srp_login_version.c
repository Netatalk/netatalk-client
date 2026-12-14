/*
 * test_srp_login_version.c: test AFP protcol version handling for SRP login
 * Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

#include <string.h>

#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/uam_registry.h"
#include "lib/uams.h"
#include "tap.h"

static void discard_log(void *priv, enum logtypes logtype, int level,
                        const char *message)
{
    (void)priv;
    (void)logtype;
    (void)level;
    (void)message;
}

/* SRP requires FPLoginExt, which AFP 2.x does not support. */
int main(int argc, char **argv)
{
    struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_server server = { 0 };
    struct libafpclient quiet_client = { .log_for_client = discard_log };
    char message[128] = { 0 };
    unsigned int length = 0;
    test_tap_init(argc, argv);
    libafpclient_register(&quiet_client);
    CHECK(init_uams() == 0);
    server.using_version = &afp22;
    server.using_uam = UAM_SRP;
    CHECK(afp_dologin(&server, UAM_SRP, "bob", "pw") == kFPBadVersNum);
    CHECK(srp_login(&server, "bob", "pw") == kFPBadVersNum);
    CHECK(afp_server_login(&server, message, &length, sizeof(message)) == 1);
    CHECK(strstr(message, "AFP version") != NULL);
    libafpclient_register(NULL);
    return test_tap_finish();
}
