/*
 * test_srp_login_version.c: test AFP protocol version handling for UAMs
 * Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "afp_fake_server.h"
#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/client.h"
#include "lib/uam_registry.h"
#include "lib/uams.h"
#include "lib/utils.h"
#include "tap.h"

#define FAKE_FLAGS (kSupportsCopyfile | kSupportsSrvrMsg | kSrvrSig \
                    | kSupportsTCP | kSupportsUTF8SrvrName | kSupportsReconnect)

static char last_log_message[256];

static void capture_log(void *priv, enum logtypes logtype, int level,
                        const char *message)
{
    (void) priv;
    (void) logtype;

    if (message == NULL
            || loglevel_to_rank(level) < loglevel_to_rank(LOG_WARNING)) {
        return;
    }

    snprintf(last_log_message, sizeof(last_log_message), "%s", message);
}

static struct afp_server *connect_with(const struct afp_fake_server *fake,
                                       unsigned int requested_version,
                                       unsigned int uam_mask)
{
    struct afp_connection_request request;
    memset(&request, 0, sizeof(request));
    afp_default_url(&request.url);
    snprintf(request.url.servername, sizeof(request.url.servername),
             "127.0.0.1");
    request.url.port = ntohs(fake->listen_addr.sin_port);
    request.url.requested_version = (int) requested_version;
    snprintf(request.url.username, sizeof(request.url.username), "bob");
    snprintf(request.url.password, sizeof(request.url.password), "pw");
    request.uam_mask = uam_mask;
    return afp_server_full_connect(NULL, &request);
}

/* UAM selection and login enforce minimum AFP protocol versions. */
int main(int argc, char **argv)
{
    struct afp_versions afp20 = { "AFPVersion 2.0", 20 };
    struct afp_versions afp22 = { "AFP2.2", 22 };
    struct afp_server server = { 0 };
    struct afp_server no_version_server = { 0 };
    struct libafpclient client = { .log_for_client = capture_log };
    char message[128] = { 0 };
    unsigned int length = 0;
    unsigned int mask;
    test_tap_init(argc, argv);
    signal(SIGPIPE, SIG_IGN);
    libafpclient_register(&client);
    CHECK(init_uams() == 0);
    /* Minimum AFP version metadata for each registered UAM. */
    CHECK(uam_min_afp_version(UAM_NOUSERAUTHENT) == 0);
    CHECK(uam_min_afp_version(UAM_CLEARTXTPASSWRD) == 0);
    CHECK(uam_min_afp_version(UAM_RANDNUMEXCHANGE) == 20);
    CHECK(uam_min_afp_version(UAM_2WAYRANDNUM) == 21);
    CHECK(uam_min_afp_version(UAM_DHCAST128) == 22);
    CHECK(uam_min_afp_version(UAM_DHX2) == 22);
    CHECK(uam_min_afp_version(UAM_SRP) == 30);
    CHECK(uam_min_afp_version(0) == 0);
    /* Eligibility masks per AFP version. */
    mask = uams_for_afp_version(11);
    CHECK((mask & (UAM_NOUSERAUTHENT | UAM_CLEARTXTPASSWRD))
          == (UAM_NOUSERAUTHENT | UAM_CLEARTXTPASSWRD));
    CHECK((mask & (UAM_RANDNUMEXCHANGE | UAM_2WAYRANDNUM
                   | UAM_DHCAST128 | UAM_DHX2 | UAM_SRP)) == 0);
    mask = uams_for_afp_version(20);
    CHECK((mask & UAM_RANDNUMEXCHANGE) != 0);
    CHECK((mask & (UAM_2WAYRANDNUM | UAM_DHCAST128 | UAM_DHX2 | UAM_SRP)) == 0);
    mask = uams_for_afp_version(21);
    CHECK((mask & UAM_2WAYRANDNUM) != 0);
    CHECK((mask & (UAM_DHCAST128 | UAM_DHX2 | UAM_SRP)) == 0);
    mask = uams_for_afp_version(22);
    CHECK((mask & (UAM_DHCAST128 | UAM_DHX2)) == (UAM_DHCAST128 | UAM_DHX2));
    CHECK((mask & UAM_SRP) == 0);
    mask = uams_for_afp_version(30);
    CHECK((mask & UAM_SRP) != 0);
    /* Automatic choice on AFP 2.2 skips SRP and selects DHX2 instead. */
    CHECK(pick_uam((UAM_DHX2 | UAM_SRP) & uams_for_afp_version(22),
                   default_uams_mask()) == UAM_DHX2);
    /* On AFP 3.0+, SRP remains the highest automatic choice. */
    CHECK(pick_uam((UAM_DHX2 | UAM_SRP) & uams_for_afp_version(30),
                   default_uams_mask()) == UAM_SRP);
    CHECK(pick_uam((UAM_DHX2 | UAM_SRP) & uams_for_afp_version(34),
                   default_uams_mask()) == UAM_SRP);
    /* On AFP 2.0, 2-Way Randnum drops out in favor of 1-Way Randnum. */
    CHECK(pick_uam((UAM_RANDNUMEXCHANGE | UAM_2WAYRANDNUM)
                   & uams_for_afp_version(20),
                   default_uams_mask()) == UAM_RANDNUMEXCHANGE);
    /* Explicit SRP is excluded on AFP 2.2. */
    CHECK(pick_uam((UAM_DHX2 | UAM_SRP) & uams_for_afp_version(22),
                   UAM_SRP) == -1);
    /* Defensive version guard in afp_dologin(). */
    server.using_version = &afp22;
    server.using_uam = UAM_SRP;
    last_log_message[0] = '\0';
    CHECK(afp_dologin(&server, UAM_SRP, "bob", "pw") == kFPBadVersNum);
    CHECK(strstr(last_log_message, "SRP requires AFP 3.0 or later") != NULL);
    CHECK(afp_dologin(NULL, UAM_SRP, "bob", "pw") == kFPBadVersNum);
    CHECK(afp_dologin(&no_version_server, UAM_SRP, "bob", "pw")
          == kFPBadVersNum);
    server.using_version = &afp20;
    last_log_message[0] = '\0';
    CHECK(afp_dologin(&server, UAM_2WAYRANDNUM, "bob", "pw") == kFPBadVersNum);
    CHECK(strstr(last_log_message,
                 "2-Way Randnum Exchange requires AFP 2.1 or later") != NULL);
    server.using_version = &afp22;
    CHECK(afp_server_login(&server, message, &length, sizeof(message)) == 1);
    CHECK(strstr(message, "AFP version") != NULL);
    /* Full connection flow against a fake server offering AFP 2.2 & 3.4
     * with Cleartext and SRP. */
    CHECK(afp_main_quick_startup(NULL) == 0);
    {
        static const char *const versions[] = { "AFP2.2", "AFP3.4", NULL };
        static const char *const uams[] = { "Cleartxt Passwrd", "SRP", NULL };
        struct afp_fake_server fake;
        struct afp_server *connected;
        memset(&fake, 0, sizeof(fake));
        fake.status_flags = FAKE_FLAGS;
        fake.versions = versions;
        fake.uams = uams;
        CHECK(afp_fake_server_listen(&fake) == 0);
        /* -f 2.2 with default UAMs skips SRP and logs in with Cleartext
         * over FPLogin. */
        connected = connect_with(&fake, 22, default_uams_mask());
        CHECK(connected != NULL);
        CHECK(connected->using_version->av_number == 22);
        CHECK(connected->using_uam == UAM_CLEARTXTPASSWRD);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(afp_fake_server_count(&fake, afpLoginExt) == 0);
        afp_logout(connected, 1);
        afp_server_remove(connected);
        /* -f 2.2 with explicit AUTH=srp refuses before login with
         * EPROTONOSUPPORT and an AFP 3.0+ message. */
        last_log_message[0] = '\0';
        errno = 0;
        connected = connect_with(&fake, 22, UAM_SRP);
        CHECK(connected == NULL);
        CHECK(errno == EPROTONOSUPPORT);
        CHECK(strstr(last_log_message,
                     "SRP requires AFP 3.0 or later") != NULL);
        CHECK(afp_fake_server_count(&fake, afpLogin) == 1);
        CHECK(afp_fake_server_count(&fake, afpLoginExt) == 0);
        /* -f 2.2 with an unsupported UAM (DHX2 not advertised) reports a
         * generic mismatch rather than a version error. */
        last_log_message[0] = '\0';
        errno = 0;
        connected = connect_with(&fake, 22, UAM_DHX2);
        CHECK(connected == NULL);
        CHECK(errno == EPROTONOSUPPORT);
        CHECK(strstr(last_log_message, "Could not pick a matching UAM") != NULL);
        afp_fake_server_stop_listening(&fake);
    }
    libafpclient_register(NULL);
    return test_tap_finish();
}
