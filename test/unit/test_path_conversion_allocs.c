/*
    test_path_conversion_allocs.c: allocation counts of the path conversion

    Copyright (C) 2026 Andy Lemin (andylemin)

    This program can be distributed under the terms of the GNU GPL.
    See the file COPYING.
*/

#include <stdlib.h>

#include "lib/afp_protocol.h"
#include "lib/codepage.h"
#include "tap.h"

/* The conversion sources of this test are compiled to allocate by these. */
void *counted_malloc(size_t size);
void *counted_calloc(size_t count, size_t size);
void *counted_realloc(void *ptr, size_t size);

static unsigned int allocations;

void *counted_malloc(size_t size)
{
    allocations++;
    return malloc(size);
}

void *counted_calloc(size_t count, size_t size)
{
    allocations++;
    return calloc(count, size);
}

void *counted_realloc(void *ptr, size_t size)
{
    allocations++;
    return realloc(ptr, size);
}

/*!
 * @brief Run the allocation-count checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    char out[AFPC_MAX_NAME_BYTES * 4U];
    char ascii_afp[] = "/dir/file.txt";
    char decomposed_afp[] = "/e\xcc\x81";
    char long_name[1U + 300U * 2U + 1U];
    unsigned int before;
    test_tap_init(argc, argv);
    /* The first decomposition builds the index; the counts start after it. */
    CHECK(convert_path_to_afp(kFPUTF8Name, out, "/caf\xc3\xa9",
                              sizeof(out)) == 0);
    before = allocations;
    /* An ASCII path allocates nothing in either direction. */
    CHECK(convert_path_to_afp(kFPUTF8Name, out, "/dir/file.txt",
                              sizeof(out)) == 0);
    CHECK(convert_path_to_afp(kFPLongName, out, "/dir/file.txt",
                              sizeof(out)) == 0);
    CHECK(convert_path_to_unix(kFPUTF8Name, out, ascii_afp,
                               sizeof(out)) == 0);
    CHECK(allocations == before);
    /* A short name beyond ASCII converts on the stack. */
    CHECK(convert_path_to_afp(kFPUTF8Name, out, "/caf\xc3\xa9",
                              sizeof(out)) == 0);
    CHECK(convert_path_to_afp(kFPLongName, out, "/caf\xc3\xa9",
                              sizeof(out)) == 0);
    CHECK(convert_path_to_unix(kFPUTF8Name, out, decomposed_afp,
                               sizeof(out)) == 0);
    CHECK(allocations == before);
    /* The decomposition of 300 characters outgrows its stack buffer: the
     * heap serves it, which shows that the allocator counts. */
    long_name[0] = '/';

    for (size_t i = 0; i < 300U; i++) {
        long_name[1U + i * 2U] = (char)0xc3;
        long_name[2U + i * 2U] = (char)0xa9;
    }

    long_name[sizeof(long_name) - 1U] = '\0';
    CHECK(convert_path_to_afp(kFPUTF8Name, out, long_name,
                              sizeof(out)) == 0);
    CHECK(allocations > before);
    return test_tap_finish();
}
