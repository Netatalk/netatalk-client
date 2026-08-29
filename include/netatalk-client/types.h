/*!
 * @file
 * @brief The public types: URLs, paths, and server, volume and file records
 *
 * Part of the public interface: afpsl.h, path.h and url.h build on it, and the
 * library's own headers include it.
 * Lane: shared.
 */

#ifndef NETATALK_CLIENT_TYPES_H
#define NETATALK_CLIENT_TYPES_H

#include <stddef.h>
#include <stdint.h>

#define AFPC_SERVER_NAME_UTF8_LEN 255
#define AFPC_VOLUME_NAME_UTF8_LEN 255
#define AFPC_SIGNATURE_LEN 16
#define AFPC_MACHINE_TYPE_LEN 16
#define AFPC_SERVER_ICON_LEN 256
#define AFPC_MAX_USERNAME_CHARS 255U
/* Storage for a NUL-terminated AFP 3.x username.  AFPName permits a 16-bit
 * byte length, while the protocol's 255-character limit is tighter for
 * well-formed UTF-8 (at most four bytes per Unicode scalar value). */
#define AFPC_MAX_USERNAME_BYTES (AFPC_MAX_USERNAME_CHARS * 4U)
#define AFPC_MAX_USERNAME_LEN (AFPC_MAX_USERNAME_BYTES + 1U)
#define AFPC_MAX_PASSWORD_LEN 127
#define AFPC_ZONE_LEN 32
/* AFP 3.x UTF-8 names are limited to 255 Unicode characters per component.
 * A scalar value needs at most four UTF-8 bytes. */
#define AFPC_MAX_NAME_BYTES (255U * 4U + 1U)
/* The AFP UTF-8 pathname header carries a 16-bit byte length.  This is an
 * operational wire limit; callers should use owned storage for full paths. */
#define AFPC_MAX_UTF8_PATH_BYTES UINT16_MAX
#define AFPC_MAX_UTF8_PATH_STORAGE (AFPC_MAX_UTF8_PATH_BYTES + 1U)
#define AFPC_MAX_VERSIONS 10

/* NUL-terminated path storage owned by its containing object. */
struct afpc_path {
    char *data;
    size_t len;
};

enum afpc_network_transport {
    AFPC_TRANSPORT_TCPIP,
    AFPC_TRANSPORT_APPLETALK,
};

struct afpc_url {
    enum afpc_network_transport protocol;
    char username[AFPC_MAX_USERNAME_LEN];
    char uamname[50];
    char password[AFPC_MAX_PASSWORD_LEN];
    char servername[AFPC_SERVER_NAME_UTF8_LEN];
    int port;
    char volumename[AFPC_VOLUME_NAME_UTF8_LEN];
    struct afpc_path path;
    int requested_version;
    char zone[AFPC_ZONE_LEN];
    char volpassword[9];
};

enum afpc_server_type {
    AFPC_SERVER_TYPE_UNKNOWN,
    AFPC_SERVER_TYPE_NETATALK,
    AFPC_SERVER_TYPE_AIRPORT,
    AFPC_SERVER_TYPE_MACINTOSH,
    AFPC_SERVER_TYPE_TIMECAPSULE,
    AFPC_SERVER_TYPE_WINDOWS,
};

struct afpc_server_info {
    char server_name_printable[AFPC_SERVER_NAME_UTF8_LEN];
    char machine_type[AFPC_MACHINE_TYPE_LEN];
    char icon[AFPC_SERVER_ICON_LEN];
    char signature[AFPC_SIGNATURE_LEN];
    unsigned char versions[AFPC_MAX_VERSIONS];
    unsigned int supported_uams;
    unsigned short flags;
    enum afpc_server_type server_type;
};

struct afpc_unix_privileges {
    uint32_t uid;
    uint32_t gid;
    uint32_t permissions;
    uint32_t ua_permissions;
};

struct afpc_file_info {
    char name[AFPC_MAX_NAME_BYTES];
    int64_t creation_date;
    int64_t modification_date;
    struct afpc_unix_privileges unixprivs;
    unsigned long long size;
};

struct afpc_volume_info {
    char volume_name_printable[AFPC_VOLUME_NAME_UTF8_LEN];
    char flags;
};

struct afpc_server_handle;
struct afpc_volume_handle;

typedef struct afpc_server_handle *afpc_server_t;
typedef struct afpc_volume_handle *afpc_volume_t;

#endif
