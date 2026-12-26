/*!
 * @file
 * @brief String, path, log level, aligned memory and scatter list helpers
 *
 * The helpers' interface, outside the layers.
 * Lane: shared.
 * Northbound: every layer and the front ends.
 */

#ifndef __UTILS_H_
#define __UTILS_H_

#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>

#include "afp_internal.h"

static inline uint64_t hton64(uint64_t value)
{
    if (htonl(UINT32_C(1)) == UINT32_C(1)) {
        return value;
    }

    return (uint64_t)htonl((uint32_t)(value >> 32))
           | ((uint64_t)htonl((uint32_t)value) << 32);
}

static inline uint64_t ntoh64(uint64_t value)
{
    return hton64(value);
}

#define min(a,b) (((a)<(b)) ? (a) : (b))
#define max(a,b) (((a)>(b)) ? (a) : (b))

unsigned char unixpath_to_afppath(
    const struct afp_volume *volume,
    char *buf);
unsigned char sizeof_path_header(const struct afp_volume *volume);

unsigned char copy_from_pascal(char *dest, const char *pascal,
                               unsigned int max_len);
unsigned short copy_from_pascal_two(char *dest, char *pascal,
                                    unsigned int max_len);

unsigned char copy_to_pascal(char *dest, const char *src);
unsigned short copy_to_pascal_two(char *dest, const char *src);

void copy_path(const struct afp_volume *volume, char *dest,
               const char *pathname,
               size_t len);

int invalid_filename(const struct afp_volume *volume, const char *filename);

void *afpc_line_calloc(size_t size);

void trigger_exit(void);
void afp_set_auto_shutdown_on_unmount(int enabled);
int afp_get_auto_shutdown_on_unmount(void);

void sanitize_text(const char *text, char *sanitized, size_t size);

void afpc_msg_advance(struct msghdr *msg, size_t taken);

/* Parse an AFP version such as "3.1" or "31" into its numeric form. */
int afp_parse_version(const char *text, int *version_out);

/* Validate a NUL-terminated AFP 3.x username and optionally return its UTF-8
 * byte length. */
int afp_validate_username(const char *username, size_t *byte_len_out);

/* Validate a username for the one-byte-length FPLogin representation.  AFP
 * 2.x names are byte strings, so this deliberately does not impose UTF-8. */
int afp_validate_legacy_username(const char *username,
                                 size_t *byte_len_out);

/* Internal validator shared by AFPName serializers. */
int afp_validate_utf8_name(const char *name, size_t max_characters,
                           size_t *byte_len_out);

/* Log level conversion functions */
const char *log_level_to_string(int level);
int string_to_log_level(const char *str, int *level_out);
int loglevel_to_rank(int loglevel);

#endif
