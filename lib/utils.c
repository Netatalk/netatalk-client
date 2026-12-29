/*
 *  utils.c
 *
 *  Copyright (C) 2006 Alex deVries <alexthepuffin@gmail.com>
 *  Copyright (C) 2026 Daniel Markstedt <daniel@mindani.net>
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief String, path, log level, aligned memory and scatter list helpers
 *
 * Helpers outside libafpclient's layers.
 * Lane: shared.
 * Northbound: every layer and the front ends.
 * Southbound: none.
 */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>

#include "afp_internal.h"
#include "afp_protocol.h"
#include "unicode.h"
#include "utils.h"

struct afp_path_header_long {
    unsigned char type;
    unsigned char len;
}  __attribute__((__packed__));

struct afp_path_header_unicode {
    uint8_t type;
    uint32_t hint;
    uint16_t unicode;
}  __attribute__((__packed__));

int afp_parse_version(const char *text, int *version_out)
{
    long version;
    char *end;

    if (!text || !version_out) {
        return -1;
    }

    if (strchr(text, '.')) {
        long major, minor;
        char trailing;

        if (sscanf(text, "%ld.%ld%c", &major, &minor, &trailing) != 2
                || major < 0 || minor < 0 || minor > 9
                || major > (INT_MAX - minor) / 10) {
            return -1;
        }

        version = major * 10 + minor;
    } else {
        errno = 0;
        version = strtol(text, &end, 10);

        if (errno != 0 || end == text || *end != '\0') {
            return -1;
        }
    }

    if (version < 0 || version > INT_MAX) {
        return -1;
    }

    *version_out = (int)version;
    return 0;
}

int afp_validate_utf8_name(const char *name, size_t max_characters,
                           size_t *byte_len_out)
{
    const uint8_t *p;
    const uint8_t *end;
    size_t byte_len;
    size_t characters = 0;

    if (name == NULL) {
        return -EINVAL;
    }

    byte_len = strnlen(name, AFPC_MAX_NAME_BYTES);

    if (byte_len == AFPC_MAX_NAME_BYTES || byte_len > UINT16_MAX) {
        return -ENAMETOOLONG;
    }

    p = (const uint8_t *)name;
    end = p + byte_len;

    while (p < end) {
        size_t sequence_len;
        size_t remaining = (size_t)(end - p);

        if (*p <= 0x7f) {
            sequence_len = 1;
        } else if (*p >= 0xc2 && *p <= 0xdf) {
            sequence_len = 2;

            if (remaining < sequence_len || (p[1] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if (*p == 0xe0) {
            sequence_len = 3;

            if (remaining < sequence_len || p[1] < 0xa0 || p[1] > 0xbf
                    || (p[2] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if ((*p >= 0xe1 && *p <= 0xec)
                   || (*p >= 0xee && *p <= 0xef)) {
            sequence_len = 3;

            if (remaining < sequence_len || (p[1] & 0xc0) != 0x80
                    || (p[2] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if (*p == 0xed) {
            sequence_len = 3;

            if (remaining < sequence_len || p[1] < 0x80 || p[1] > 0x9f
                    || (p[2] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if (*p == 0xf0) {
            sequence_len = 4;

            if (remaining < sequence_len || p[1] < 0x90 || p[1] > 0xbf
                    || (p[2] & 0xc0) != 0x80 || (p[3] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if (*p >= 0xf1 && *p <= 0xf3) {
            sequence_len = 4;

            if (remaining < sequence_len || (p[1] & 0xc0) != 0x80
                    || (p[2] & 0xc0) != 0x80 || (p[3] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else if (*p == 0xf4) {
            sequence_len = 4;

            if (remaining < sequence_len || p[1] < 0x80 || p[1] > 0x8f
                    || (p[2] & 0xc0) != 0x80 || (p[3] & 0xc0) != 0x80) {
                return -EILSEQ;
            }
        } else {
            return -EILSEQ;
        }

        characters++;

        if (characters > max_characters) {
            return -ENAMETOOLONG;
        }

        p += sequence_len;
    }

    if (byte_len_out != NULL) {
        *byte_len_out = byte_len;
    }

    return 0;
}

int afp_validate_username(const char *username, size_t *byte_len_out)
{
    return afp_validate_utf8_name(username, AFPC_MAX_USERNAME_CHARS,
                                  byte_len_out);
}

int afp_validate_legacy_username(const char *username,
                                 size_t *byte_len_out)
{
    size_t byte_len;

    if (username == NULL) {
        return -EINVAL;
    }

    byte_len = strnlen(username, AFPC_MAX_USERNAME_LEN);

    if (byte_len == AFPC_MAX_USERNAME_LEN
            || byte_len > AFP_LEGACY_MAX_USERNAME_BYTES) {
        return -ENAMETOOLONG;
    }

    if (byte_len_out != NULL) {
        *byte_len_out = byte_len;
    }

    return 0;
}

unsigned short utf8_to_string(char *dest, char *buf, unsigned short maxlen)
{
    return copy_from_pascal_two(dest, buf + 4, maxlen);
}

/*!
 * @brief Turn a request's Unix path into its AFP form, in place
 *
 * A slash between components becomes the NUL AFP puts there, and a colon
 * in a name becomes a slash.
 *
 * @param[in]     volume  the volume, whose encoding the path is in
 * @param[in,out] buf     the path, at any alignment: its encoding byte, the
 *                        UTF-8 form's hint, its length and its bytes
 * @returns 0
 */
unsigned char unixpath_to_afppath(
    const struct afp_volume *volume,
    char *buf)
{
    unsigned char encoding = volume->path_encoding;
    char *p = NULL, *end;
    unsigned short len = 0;

    switch (encoding) {
    case kFPUTF8Name: {
        const struct afp_path_header_unicode *header = (const void *) buf;
        p = buf + sizeof(*header);
        len = ntohs(header->unicode);
    }
    break;

    case kFPLongName: {
        unsigned char *len_p = (unsigned char *)(buf + 1);
        p = buf + 2;
        len = *len_p;
    }
    }

    end = p + len;

    while (p < end) {
        if (*p == '/') {
            *p = '\0';  /* Unix path separator becomes null */
        } else if (*p == ':') {
            *p = '/';   /* Colon in Unix filename becomes slash for AFP/Mac */
        }

        p++;
    }

    return 0;
}

/*!
 * @brief Copy a Pascal string into a C string
 *
 * @param[out] dest     receives the string, cut to max_len - 1 bytes, and a
 *                      NUL
 * @param[in]  pascal   the Pascal string, its length byte first
 * @param[in]  max_len  capacity of dest
 * @returns the length byte, or 0 for no string or no capacity
 */
unsigned char copy_from_pascal(char *dest, const char *pascal,
                               unsigned int max_len)
{
    unsigned char len;
    unsigned char copy_len;

    if (!pascal || max_len == 0) {
        return 0;
    }

    len = (unsigned char) pascal[0];
    copy_len = len;

    /* Reserve one byte for null terminator */
    if (copy_len >= max_len) {
        copy_len = max_len - 1;
    }

    memset(dest, 0, max_len);
    memcpy(dest, pascal + 1, copy_len);
    /* Return original length so caller can advance pointer correctly */
    return len;
}

/*!
 * @brief Copy a string that a two-byte length leads, at any alignment
 *
 * @param[out] dest     receives the string, NUL-terminated and cut to fit;
 *                      left as it is for a NULL source or no room
 * @param[in]  pascal   the big-endian length, then the string's bytes
 * @param[in]  max_len  bytes of dest
 * @returns the length the source gives, so the caller can step past the
 *          string; 0 for an empty string, a NULL source or no room
 */
unsigned short copy_from_pascal_two(char *dest, char *pascal,
                                    unsigned int max_len)
{
    unsigned short len;
    unsigned short copy_len;

    if (!pascal || max_len == 0) {
        return 0;
    }

    memset(dest, 0, max_len);
    memcpy(&len, pascal, sizeof(len));
    len = ntohs(len);
    copy_len = len;

    /* Reserve one byte for null terminator */
    if (copy_len >= max_len) {
        copy_len = max_len - 1;
    }

    memcpy(dest, pascal + 2, copy_len);
    /* Return original length so caller can advance pointer correctly */
    return len;
}

unsigned char copy_to_pascal(char *dest, const char *src)
{
    unsigned char len = (unsigned char)strnlen(src, UINT8_MAX);
    dest[0] = len;
    memcpy(dest + 1, src, len);
    return len;
}

unsigned short copy_to_pascal_two(char *dest, const char *src)
{
    unsigned short *sendlen = (void *) dest;
    char *data = dest + 2;
    unsigned short len;

    if (!src) {
        dest[0] = 0;
        dest[1] = 0;
        return 2;
    }

    len = (unsigned short) strlen(src);
    *sendlen = htons(len);
    memcpy(data, src, len);
    return len;
}

unsigned char sizeof_path_header(const struct afp_volume *volume)
{
    switch (volume->path_encoding) {
    case kFPUTF8Name:
        return (sizeof(struct afp_path_header_unicode));

    case kFPLongName:
        return (sizeof(struct afp_path_header_long));
    }

    return 0;
}


void copy_path(
    const struct afp_volume *volume,
    char *dest,
    const char *pathname,
    size_t len
)
{
    unsigned char encoding = volume->path_encoding;
    struct afp_path_header_unicode * header_unicode = (void *) dest;
    struct afp_path_header_long * header_long = (void *) dest;

    if (!pathname) {
        pathname = "";
        len = 0;
    }

    switch (encoding) {
    case kFPUTF8Name:
        if (len > UINT16_MAX) {
            len = UINT16_MAX;
        }

        header_unicode->type = encoding;
        header_unicode->hint = htonl(AFP_TEXT_ENCODING_UTF8);
        header_unicode->unicode = htons((uint16_t)len);
        memcpy(dest + sizeof(struct afp_path_header_unicode), pathname, len);
        break;

    case kFPLongName:
        if (len > UINT8_MAX) {
            len = UINT8_MAX;
        }

        header_long->type = encoding;
        header_long->len = (uint8_t)len;
        memcpy(dest + sizeof(struct afp_path_header_long), pathname, len);
    }
}

int invalid_filename(const struct afp_volume *volume, const char *filename)
{
    const struct afp_server *server;
    size_t maxlen;
    const char *p, *q;

    if (!volume || !volume->server || !volume->server->using_version
            || !filename) {
        return 1;
    }

    server = volume->server;

    if ((filename[0] == '/') && (filename[1] == '\0')) {
        return 0;
    }

    if (server->using_version->av_number < 30) {
        maxlen = 31;
    } else if (volume->path_encoding == kFPUTF8Name) {
        maxlen = AFP_MAX_UTF8_NAME_CHARS;
    } else {
        maxlen = 255;
    }

    p = filename;

    while (*p) {
        while (*p == '/') {
            p++;
        }

        if (*p == '\0') {
            break;
        }

        q = strchr(p, '/');

        if (volume->path_encoding == kFPUTF8Name
                && server->using_version->av_number >= 30) {
            size_t component_len = q ? (size_t)(q - p) : strlen(p);

            if (mbStrLen(p, component_len) > maxlen) {
                return 1;
            }
        } else if (q ? (size_t)(q - p) > maxlen : strlen(p) > maxlen) {
            return 1;
        }

        if (!q) {
            break;
        }

        p = q + 1;
    }

    return 0;
}

/*!
 * @brief Allocate zeroed memory that starts a cache line
 *
 * @param[in] size  how many bytes
 * @returns the memory, which free() takes, or NULL
 */
void *afpc_line_calloc(size_t size)
{
    void *p;

    if (posix_memalign(&p, AFP_LINE, size) != 0) {
        return NULL;
    }

    return memset(p, 0, size);
}

void sanitize_text(const char *text, char *sanitized, size_t size)
{
    size_t pos = 0;

    if (size == 0) {
        return;
    }

    if (!text) {
        sanitized[0] = '\0';
        return;
    }

    while (*text && pos + 1 < size) {
        unsigned char ch = (unsigned char) * text++;

        if (ch == '\r' || ch == '\n' || ch == '\t') {
            char escaped;

            if (ch == '\r') {
                escaped = 'r';
            } else if (ch == '\n') {
                escaped = 'n';
            } else {
                escaped = 't';
            }

            if (pos + 2 >= size) {
                break;
            }

            sanitized[pos++] = '\\';
            sanitized[pos++] = escaped;
        } else if (ch < 0x20 || ch == 0x7f) {
            if (pos + 4 >= size) {
                break;
            }

            static const char hex[] = "0123456789abcdef";
            sanitized[pos++] = '\\';
            sanitized[pos++] = 'x';
            sanitized[pos++] = hex[ch >> 4];
            sanitized[pos++] = hex[ch & 0x0f];
        } else {
            sanitized[pos++] = (char)ch;
        }
    }

    sanitized[pos] = '\0';
}

const char *log_level_to_string(int level)
{
    switch (level) {
    case LOG_DEBUG:
        return "debug";

    case LOG_INFO:
        return "info";

    case LOG_NOTICE:
        return "notice";

    case LOG_WARNING:
        return "warning";

    case LOG_ERR:
        return "err";

    default:
        return "notice";
    }
}

int string_to_log_level(const char *str, int *level_out)
{
    if (!str || !level_out) {
        return -1;
    }

    if (strcasecmp(str, "debug") == 0 || strcasecmp(str, "LOG_DEBUG") == 0) {
        *level_out = LOG_DEBUG;
    } else if (strcasecmp(str, "info") == 0 || strcasecmp(str, "LOG_INFO") == 0) {
        *level_out = LOG_INFO;
    } else if (strcasecmp(str, "notice") == 0
               || strcasecmp(str, "LOG_NOTICE") == 0) {
        *level_out = LOG_NOTICE;
    } else if (strcasecmp(str, "warning") == 0 || strcasecmp(str, "warn") == 0 ||
               strcasecmp(str, "LOG_WARNING") == 0) {
        *level_out = LOG_WARNING;
    } else if (strcasecmp(str, "err") == 0 || strcasecmp(str, "error") == 0 ||
               strcasecmp(str, "LOG_ERR") == 0) {
        *level_out = LOG_ERR;
    } else {
        return -1;
    }

    return 0;
}

int loglevel_to_rank(int loglevel)
{
    switch (loglevel) {
    case LOG_DEBUG:
        return 0;

    case LOG_INFO:
        return 1;

    case LOG_NOTICE:
        return 2;

    case LOG_WARNING:
        return 3;

    case LOG_ERR:
        return 4;

    default:
        return 4; /* Treat unknown as error-level to avoid dropping */
    }
}

/*!
 * @brief Move a message's scatter list on past the bytes a send took
 *
 * @param[in,out] msg    the message
 * @param[in]     taken  the send's count, no more than the list holds
 */
void afpc_msg_advance(struct msghdr *msg, size_t taken)
{
    while (msg->msg_iovlen > 0 && taken >= msg->msg_iov->iov_len) {
        taken -= msg->msg_iov->iov_len;
        msg->msg_iov++;
        msg->msg_iovlen--;
    }

    if (msg->msg_iovlen > 0) {
        msg->msg_iov->iov_base = (char *) msg->msg_iov->iov_base + taken;
        msg->msg_iov->iov_len -= taken;
    }
}
