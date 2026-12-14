/*!
 * @file
 * @brief What a platform's libc or compiler may lack, and its stand-ins
 *
 * Common to the whole tree, outside every layer.
 * Lane: shared.
 * Northbound: any file.
 */

#ifndef _COMPAT_H_
#define _COMPAT_H_

#include <fcntl.h>
#include <stddef.h>
#include <strings.h>
#include <sys/socket.h>

#ifdef HAVE_LIBBSD
#include <bsd/string.h>
#endif

/* Mark a declaration as intentionally unused when the compiler supports it. */
#ifndef _U_
#if defined(__has_attribute)
#if __has_attribute(unused)
#define _U_ __attribute__((unused))
#else
#define _U_
#endif
#elif defined(__GNUC__)
#define _U_ __attribute__((unused))
#else
#define _U_
#endif
#endif

/* Secure memory clearing - prefer memset_explicit (C23) over explicit_bzero */
#if !defined(HAVE_MEMSET_EXPLICIT) && !defined(HAVE_EXPLICIT_BZERO)
extern void explicit_bzero(void *s, size_t n);
#elif defined(HAVE_MEMSET_EXPLICIT) && !defined(HAVE_EXPLICIT_BZERO)
#include <string.h>
#define explicit_bzero(s, n) memset_explicit((s), 0, (n))
#endif

/* POSIX.1-2008 has it; a system without it keeps SIGPIPE's default. */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* macOS has no O_DIRECT; F_NOCACHE, an fcntl(2), never reaches the daemon. */
#ifndef O_DIRECT
#define O_DIRECT 0
#endif

#endif
