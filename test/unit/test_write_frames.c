/*
 * test_write_frames.c: the frames the AFP commands hand the DSI send
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 * Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of the frames the AFP commands hand the DSI send
 */

#include <arpa/inet.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/afp_internal.h"
#include "lib/afp_protocol.h"
#include "lib/dsi.h"
#include "lib/dsi_protocol.h"
#include "lib/uam_registry.h"
#include "lib/uams.h"
#include "lib/utils.h"
#include "tap.h"

/* The lib/proto_*.c sources compiled into this test send through the stubs
 * below, which lib/dsi.c's definitions document. */
static unsigned char sent_head[64];
static int sent_size;
static const char *sent_data;
static size_t sent_data_len;
static unsigned char sent_subcommand;
static int sent_wait;

static int suppress_expected_warning(void *priv, int level)
{
    (void)priv;
    (void)level;
    return 0;
}

/*!
 * @brief Keep what a send was given: its head's start, data, wait and command
 *
 * @param[in] msg         the head
 * @param[in] size        bytes of msg
 * @param[in] data        the data, or NULL
 * @param[in] data_len    bytes of data
 * @param[in] wait        the send's wait
 * @param[in] subcommand  the AFP command
 * @returns 0, the send's success
 */
static int keep_send(const char *msg, int size, const char *data,
                     size_t data_len, int wait, unsigned char subcommand)
{
    memset(sent_head, 0, sizeof(sent_head));
    memcpy(sent_head, msg, min((size_t) size, sizeof(sent_head)));
    sent_size = size;
    sent_data = data;
    sent_data_len = data_len;
    sent_wait = wait;
    sent_subcommand = subcommand;
    return 0;
}

/* Take a frame sent in one buffer. */
int afpc_dsi_send(struct afp_server *server, char *msg, int size, int wait,
                  unsigned char subcommand, void *other)
{
    (void) server;
    (void) other;
    return keep_send(msg, size, NULL, 0, wait, subcommand);
}

/* Take a frame's head and its data apart. */
int afpc_dsi_send_data(struct afp_server *server, char *msg, int size,
                       const char *data, size_t data_len, int wait,
                       unsigned char subcommand, void *other)
{
    (void) server;
    (void) other;
    return keep_send(msg, size, data, data_len, wait, subcommand);
}

/*!
 * @brief Tell whether the kept head is a DSIWrite whose data follow parameters
 *
 * @param[in] parameters  bytes of the command's parameters
 * @returns 1 when the header says so, 0 otherwise
 */
static int write_header(uint32_t parameters)
{
    struct dsi_header header;
    memcpy(&header, sent_head, sizeof(header));
    return header.command == DSI_DSIWrite
           && ntohl(header.return_code.data_offset) == parameters;
}

/*!
 * @brief Check the frames and waits the AFP commands hand the DSI send
 *
 * A trapping build stops at a misaligned store, and at a null memcpy() source
 * where the C library declares memcpy() nonnull.
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns EXIT_SUCCESS, or EXIT_FAILURE at the first failed check
 */
int main(int argc, char **argv)
{
    static char data[1U << 20];
    /* FPWriteExt of fork 7 from the end, at 0x0102030405060708, 1 MiB. */
    static const unsigned char writeext_parameters[20] = {
        afpWriteExt, AFP_WRITE_FROM_END, 0, 7, 1, 2, 3, 4, 5, 6, 7, 8,
        0, 0, 0, 0, 0, 0x10, 0, 0,
    };
    /* FPWrite of fork 7 at 0x01020304, 4 KiB. */
    static const unsigned char write_parameters[12] = {
        afpWrite, 0, 0, 7, 1, 2, 3, 4, 0, 0, 0x10, 0,
    };
    /* FPLogin with the guest UAM, which has no info. */
    static const unsigned char login_parameters[24] = {
        afpLogin, 6, 'A', 'F', 'P', '2', '.', '2',
        15, 'N', 'o', ' ', 'U', 's', 'e', 'r', ' ',
        'A', 'u', 't', 'h', 'e', 'n', 't',
    };
    /* FPLoginExt for DHX2 as user "abc": both lengths lie at odd offsets,
     * and a pad byte precedes the info. */
    static const unsigned char loginext_odd_parameters[36] = {
        afpLoginExt, 0, 0, 0, 6, 'A', 'F', 'P', '3', '.', '4',
        4, 'D', 'H', 'X', '2', 3, 0x08, 0, 1, 3, 0, 3, 'a', 'b', 'c',
        3, 0x08, 0, 1, 3, 0, 0, 0, 1, 2,
    };
    /* FPLoginExt for SRP as user "test": the empty path's length lies at an
     * odd offset, and a pad byte precedes the info. */
    static const unsigned char loginext_parameters[36] = {
        afpLoginExt, 0, 0, 0, 6, 'A', 'F', 'P', '3', '.', '4',
        3, 'S', 'R', 'P', 3, 0x08, 0, 1, 3, 0, 4, 't', 'e', 's', 't',
        3, 0x08, 0, 1, 3, 0, 0, 0, 1, 2,
    };
    /* FPLoginExt for the guest UAM: empty username, path and auth info. */
    static const unsigned char loginext_guest_parameters[] = {
        afpLoginExt, 0, 0, 0, 6, 'A', 'F', 'P', '3', '.', '4',
        15, 'N', 'o', ' ', 'U', 's', 'e', 'r', ' ',
        'A', 'u', 't', 'h', 'e', 'n', 't',
        3, 0x08, 0, 1, 3, 0, 0, 3, 0x08, 0, 1, 3, 0, 0, 0,
    };
    static const unsigned char passwd_ascii_parameters[] = {
        afpChangePassword, 0,
        16, 'C', 'l', 'e', 'a', 'r', 't', 'x', 't', ' ',
        'P', 'a', 's', 's', 'w', 'r', 'd', 0,
        3, 'b', 'o', 'b',
        'o', 'l', 'd', 0, 0, 0, 0, 0,
        'n', 'e', 'w', 0, 0, 0, 0, 0,
    };
    static const unsigned char passwd_even_parameters[] = {
        afpChangePassword, 0,
        16, 'C', 'l', 'e', 'a', 'r', 't', 'x', 't', ' ',
        'P', 'a', 's', 's', 'w', 'r', 'd', 0,
        2, 'b', 'o', 0,
        'o', 'l', 'd', 0, 0, 0, 0, 0,
        'n', 'e', 'w', 0, 0, 0, 0, 0,
    };
    static const unsigned char passwd_macroman_parameters[] = {
        afpChangePassword, 0,
        16, 'C', 'l', 'e', 'a', 'r', 't', 'x', 't', ' ',
        'P', 'a', 's', 's', 'w', 'r', 'd', 0,
        1, 0x8e,
        'o', 'l', 'd', 0, 0, 0, 0, 0,
        'n', 'e', 'w', 0, 0, 0, 0, 0,
    };
#ifdef HAVE_LIBGCRYPT
    static const unsigned char randnum_passwd_odd_prefix[] = {
        afpChangePassword, 0,
        16, 'R', 'a', 'n', 'd', 'n', 'u', 'm', ' ',
        'E', 'x', 'c', 'h', 'a', 'n', 'g', 'e', 0,
        3, 'b', 'o', 'b',
    };
    static const unsigned char randnum_passwd_even_prefix[] = {
        afpChangePassword, 0,
        16, 'R', 'a', 'n', 'd', 'n', 'u', 'm', ' ',
        'E', 'x', 'c', 'h', 'a', 'n', 'g', 'e', 0,
        2, 'b', 'o', 0,
    };
#endif
    /* FPSetExtAttr of "n" on "f" in directory 2, 1 MiB: the name leaves
     * the value's size at an odd offset. */
    static const unsigned char setextattr_parameters[33] = {
        afpSetExtAttr, 0, 0, 0, 0, 0, 0, 2, 0, kXAttrCreate,
        0, 0, 0, 0, 0, 0, 0, 0,
        3, 0x08, 0, 1, 3, 0, 1, 'f',
        0, 1, 'n', 0, 0x10, 0, 0,
    };
    static struct afp_versions afp22 = { "AFP2.2", 22 };
    static struct afp_versions afp34 = { "AFP3.4", 34 };
    char auth_info[2] = { 1, 2 };
    char legacy_max_utf8[(AFP_LEGACY_MAX_USERNAME_BYTES * 2U) + 1U];
    char legacy_too_many_utf8[((AFP_LEGACY_MAX_USERNAME_BYTES + 1U) * 2U)
                              + 1U];
    char legacy_too_many[AFP_LEGACY_MAX_USERNAME_BYTES + 2U];
    int (*saved_log_enabled)(void *, int);
    struct afp_volume volume;
    test_tap_init(argc, argv);
    memset(&volume, 0, sizeof(volume));
    volume.server = afp_server_init(NULL);
    CHECK(volume.server != NULL && volume.server->dsi_default_timeout == 5);
    CHECK(afp_writeext(&volume, 7, AFP_WRITE_FROM_END,
                       UINT64_C(0x0102030405060708), sizeof(data), data,
                       NULL) == 0);
    CHECK(sent_data == data && sent_data_len == sizeof(data));
    CHECK(sent_size == 36 && write_header(20));
    CHECK(memcmp(sent_head + 16, writeext_parameters, 20) == 0);
    CHECK(sent_subcommand == afpWriteExt
          && sent_wait == volume.server->dsi_default_timeout + 32);
    CHECK(afp_write(&volume, 7, 0, 0x01020304, 4096, data, NULL) == 0);
    CHECK(sent_data == data && sent_data_len == 4096);
    CHECK(sent_size == 28 && write_header(12));
    CHECK(memcmp(sent_head + 16, write_parameters, 12) == 0);
    CHECK(sent_subcommand == afpWrite
          && sent_wait == volume.server->dsi_default_timeout);
    volume.path_encoding = kFPUTF8Name;
    CHECK(afp_setextattr(&volume, 2, kXAttrCreate, 0, "f", 1, "n",
                         sizeof(data), data) == 0);
    CHECK(sent_data == data && sent_data_len == sizeof(data));
    CHECK(sent_size == 49 && sent_subcommand == afpSetExtAttr
          && sent_wait == volume.server->dsi_default_timeout + 32);
    CHECK(memcmp(sent_head + 16, setextattr_parameters, 33) == 0);
    sent_subcommand = 0;
    CHECK(afp_setextattr(&volume, 2, 0, 0, "f", 1, "n", 8, NULL) == -1
          && sent_subcommand == 0);
    /* The 33 bytes of the command's parameters ride on the value. */
    volume.server->quantum = 1U << 20;
    CHECK(afp_setextattr(&volume, 2, 0, 0, "f", 1, "n", sizeof(data), data)
          == -E2BIG && sent_subcommand == 0);
    CHECK(afp_setextattr(&volume, 2, 0, 0, "f", 1, "n", sizeof(data) - 33,
                         data) == 0 && sent_subcommand == afpSetExtAttr);
    volume.server->quantum = 0;
    volume.server->using_version = &afp22;
    CHECK(afp_login_initial(volume.server, "No User Authent", NULL, 0,
                            NULL, 0, NULL) == 0);
    CHECK(sent_subcommand == afpLogin && sent_size == 40);
    CHECK(memcmp(sent_head + 16, login_parameters, 24) == 0);
    CHECK(init_uams() == 0);
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       "bob", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword
          && sent_size == 16 + sizeof(passwd_ascii_parameters));
    CHECK(memcmp(sent_head + 16, passwd_ascii_parameters,
                 sizeof(passwd_ascii_parameters)) == 0);
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       "bo", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword
          && sent_size == 16 + sizeof(passwd_even_parameters));
    CHECK(memcmp(sent_head + 16, passwd_even_parameters,
                 sizeof(passwd_even_parameters)) == 0);
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       "\xc3\xa9", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword
          && sent_size == 16 + sizeof(passwd_macroman_parameters));
    CHECK(memcmp(sent_head + 16, passwd_macroman_parameters,
                 sizeof(passwd_macroman_parameters)) == 0);
#ifdef HAVE_LIBGCRYPT
    CHECK(afp_dopasswd(volume.server, UAM_RANDNUMEXCHANGE,
                       "bob", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword
          && sent_size == 16 + sizeof(randnum_passwd_odd_prefix) + 16);
    CHECK(memcmp(sent_head + 16, randnum_passwd_odd_prefix,
                 sizeof(randnum_passwd_odd_prefix)) == 0);
    CHECK(afp_dopasswd(volume.server, UAM_RANDNUMEXCHANGE,
                       "bo", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword
          && sent_size == 16 + sizeof(randnum_passwd_even_prefix) + 16);
    CHECK(memcmp(sent_head + 16, randnum_passwd_even_prefix,
                 sizeof(randnum_passwd_even_prefix)) == 0);
#endif

    for (size_t i = 0; i < AFP_LEGACY_MAX_USERNAME_BYTES; i++) {
        legacy_max_utf8[2U * i] = '\xc3';
        legacy_max_utf8[2U * i + 1U] = '\xa9';
    }

    legacy_max_utf8[sizeof(legacy_max_utf8) - 1U] = '\0';
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       legacy_max_utf8, "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword && sent_size == 308
          && sent_head[36] == AFP_LEGACY_MAX_USERNAME_BYTES
          && sent_head[37] == 0x8e);

    for (size_t i = 0; i < AFP_LEGACY_MAX_USERNAME_BYTES + 1U; i++) {
        legacy_too_many_utf8[2U * i] = '\xc3';
        legacy_too_many_utf8[2U * i + 1U] = '\xa9';
    }

    legacy_too_many_utf8[sizeof(legacy_too_many_utf8) - 1U] = '\0';
    memset(legacy_too_many, 'a', sizeof(legacy_too_many) - 1U);
    legacy_too_many[sizeof(legacy_too_many) - 1U] = '\0';
    saved_log_enabled = libafpclient->log_enabled;
    libafpclient->log_enabled = suppress_expected_warning;
    sent_subcommand = 0;
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       legacy_too_many, "old", "new") == -1
          && sent_subcommand == 0);
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       legacy_too_many_utf8, "old", "new") == -1
          && sent_subcommand == 0);
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       "\xe2\x98\x83", "old", "new") == -1
          && sent_subcommand == 0);
    libafpclient->log_enabled = saved_log_enabled;
    volume.server->using_version = &afp34;
    CHECK(afp_dopasswd(volume.server, UAM_CLEARTXTPASSWRD,
                       "\xc3\xa9", "old", "new") == 0);
    CHECK(sent_subcommand == afpChangePassword && sent_size == 54
          && sent_head[36] == 0 && sent_head[37] == 0
          && sent_head[38] == 'o');
    CHECK(afp_login_initial(volume.server, "DHX2", "abc", 1, auth_info,
                            sizeof(auth_info), NULL) == 0);
    CHECK(sent_subcommand == afpLoginExt
          && sent_size == 16 + sizeof(loginext_odd_parameters)
          && memcmp(sent_head + 16, loginext_odd_parameters,
                    sizeof(loginext_odd_parameters)) == 0);
    CHECK(afp_login_initial(volume.server, "SRP", "test", 0, auth_info,
                            sizeof(auth_info), NULL) == 0);
    CHECK(sent_subcommand == afpLoginExt
          && sent_size == 16 + sizeof(loginext_parameters));
    CHECK(memcmp(sent_head + 16, loginext_parameters,
                 sizeof(loginext_parameters)) == 0);
    CHECK(afp_login_initial(volume.server, "No User Authent", NULL, 0,
                            NULL, 0, NULL) == 0);
    CHECK(sent_subcommand == afpLoginExt
          && sent_size == 16 + sizeof(loginext_guest_parameters));
    CHECK(memcmp(sent_head + 16, loginext_guest_parameters,
                 sizeof(loginext_guest_parameters)) == 0);
    /* A wait goes to the send as given, the sentinel of the default too. */
    CHECK(afp_getsrvrmsg(volume.server, AFPMESG_LOGIN, 1, DSI_DEFAULT_TIMEOUT,
                         NULL) == 0 && sent_subcommand == afpGetSrvrMsg
          && sent_wait == DSI_DEFAULT_TIMEOUT);
    CHECK(afp_logout(volume.server, DSI_DEFAULT_TIMEOUT) == 0
          && sent_subcommand == afpLogout && sent_wait == DSI_DEFAULT_TIMEOUT);
    CHECK(afp_getsrvrmsg(volume.server, AFPMESG_LOGIN, 1, 7, NULL) == 0
          && sent_wait == 7);
    CHECK(afp_logout(volume.server, DSI_DONT_WAIT) == 0
          && sent_wait == DSI_DONT_WAIT);
    afp_server_release(volume.server);
    return test_tap_finish();
}
