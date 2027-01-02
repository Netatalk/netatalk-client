/*
 * test_macfuse.c: when a mount goes through macFUSE's FSKit back end
 *
 * Copyright (C) 2026 Andy Lemin (andylemin)
 *
 * This program can be distributed under the terms of the GNU GPL.
 * See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of macFUSE's back end option, versions and volumes
 */

#include <stddef.h>

#include "fuse/macfuse.h"
#include "tap.h"

/*!
 * @brief Find the first text a predicate answers wrongly
 *
 * @param[in] predicate  macfuse_names_backend(), macfuse_names_fskit() or
 *                       macfuse_fskit_is_sound()
 * @param[in] texts      the texts
 * @param[in] count      how many
 * @param[in] expected   the right answer for each
 * @returns 0, or the number of the text, counting from 1
 */
static int first_wrong(int (*predicate)(const char *), const char *const *texts,
                       size_t count, int expected)
{
    for (size_t i = 0; i < count; i++) {
        if (predicate(texts[i]) != expected) {
            return (int) i + 1;
        }
    }

    return 0;
}

/*!
 * @brief A back end is found among the options, whichever it is
 *
 * @returns 0, or the number of the options it was missed in
 */
static int utest_backend_is_found(void)
{
    static const char *const options[] = {
        "backend=fskit",
        "backend=kernel,allow_other",
        "allow_other,backend=",
    };
    return first_wrong(macfuse_names_backend, options,
                       sizeof(options) / sizeof(options[0]), 1);
}

/*!
 * @brief Other options name no back end
 *
 * @returns 0, or the number of the options taken for one
 */
static int utest_other_options_name_none(void)
{
    static const char *const options[] = {
        "", "allow_other", "xbackend=fskit", "fsname=backend",
    };
    return first_wrong(macfuse_names_backend, options,
                       sizeof(options) / sizeof(options[0]), 0);
}

/*!
 * @brief backend=fskit is found wherever it stands among the options
 *
 * @returns 0, or the number of the options it was missed in
 */
static int utest_fskit_is_found(void)
{
    static const char *const options[] = {
        "backend=fskit",
        "backend=fskit,allow_other",
        "attr_timeout=5,backend=fskit,allow_other",
        "allow_other,backend=fskit",
        "backend=kernel,backend=fskit",
    };
    return first_wrong(macfuse_names_fskit, options,
                       sizeof(options) / sizeof(options[0]), 1);
}

/*!
 * @brief Other options, and a later back end, are not backend=fskit
 *
 * @returns 0, or the number of the options taken for it
 */
static int utest_other_options_are_not_fskit(void)
{
    static const char *const options[] = {
        "",
        "allow_other",
        "xbackend=fskit",
        "backend=fskitx",
        "backend=fs",
        "backend=",
        "fsname=fskit",
        "backend=fskit,backend=kernel",
    };
    return first_wrong(macfuse_names_fskit, options,
                       sizeof(options) / sizeof(options[0]), 0);
}

/*!
 * @brief libfuse 3.18.3 and later serve FSKit mounts
 *
 * @returns 0, or the number of the version refused
 */
static int utest_later_versions_are_sound(void)
{
    static const char *const versions[] = {
        "3.18.3", "3.18.10", "3.19", "3.20.0-rc1", "4.0.0",
    };
    return first_wrong(macfuse_fskit_is_sound, versions,
                       sizeof(versions) / sizeof(versions[0]), 1);
}

/*!
 * @brief An earlier libfuse, or a version that cannot be read, does not
 *
 * @returns 0, or the number of the version taken
 */
static int utest_earlier_versions_are_not(void)
{
    static const char *const versions[] = {
        "3.18.2", "3.18", "3.9.9", "2.9.9", "3", "", "unknown",
    };
    return first_wrong(macfuse_fskit_is_sound, versions,
                       sizeof(versions) / sizeof(versions[0]), 0);
}

/*!
 * @brief A folder's name is one name in either case and either Unicode form
 *
 * @returns 0, or the number of the pair told apart or taken for one
 */
static int utest_same_path(void)
{
    static const struct {
        const char *a;
        const char *b;
        int same;
    } pairs[] = {
        { "/Volumes/Files", "/Volumes/Files", 1 },
        { "/Volumes/Files", "/Volumes/files", 1 },
        /* e with an acute accent, and the kana ga */
        { "/Volumes/Caf\xc3\xa9", "/Volumes/Cafe\xcc\x81", 1 },
        { "/Volumes/\xe3\x81\x8c", "/Volumes/\xe3\x81\x8b\xe3\x82\x99", 1 },
        { "/Volumes/Files", "/Volumes/Files 1", 0 },
        { "/Volumes/CAF\xc3\x89", "/Volumes/cafe\xcc\x81", 1 },
        { "/Volumes/Cafe", "/Volumes/Caf\xc3\xa9", 0 },
        /* The first byte of an emoji alone, then emoji, which all convert
         * to '~' */
        { "/Volumes/\xf0", "/Volumes/\xf0", 1 },
        { "/Volumes/\xf0\x9f\x8e\xb5 \xc3\xa9", "/Volumes/\xf0\x9f\x8e\xb5 e\xcc\x81", 1 },
        { "/Volumes/\xf0\x9f\x8e\xb5", "/Volumes/\xf0\x9f\x8e\xb8", 0 },
        { "/Volumes/\xf0\x9f\x8e\xb5", "/Volumes/~", 0 },
        { "/Volumes/\xf0\x9f\x8e\xb5~", "/Volumes/~\xf0\x9f\x8e\xb5", 0 },
        { "/Volumes/\xf0\x9f\x8e\xb5/A", "/Volumes/\xf0\x9f\x8e\xb5/a", 1 },
        { "/Volumes/\xf0\x9f\x8e\xb5", "/Volumes/\xf0\x9f\x8e\xb5\xf0\x9f\x8e\xb5", 0 },
    };

    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        if (macfuse_same_path(pairs[i].a, pairs[i].b) != pairs[i].same) {
            return (int) i + 1;
        }
    }

    return 0;
}

/*!
 * @brief Run the tests as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  --tap for TAP output
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    TEST_int(utest_backend_is_found(), 0,
             "a back end is found among the options, whichever it is");
    TEST_int(utest_other_options_name_none(), 0,
             "other options name no back end");
    TEST_int(utest_fskit_is_found(), 0,
             "backend=fskit is found wherever it stands among the options");
    TEST_int(utest_other_options_are_not_fskit(), 0,
             "other options, and a later back end, are not backend=fskit");
    TEST_int(utest_later_versions_are_sound(), 0,
             "libfuse 3.18.3 and later serve FSKit mounts");
    TEST_int(utest_earlier_versions_are_not(), 0,
             "an earlier libfuse, or an unread version, does not");
    TEST_int(utest_same_path(), 0,
             "a folder's name is one name in either case and Unicode form");
    TEST_int(macfuse_volume_on("/"), 0,
             "the root file system is no macFUSE volume");
    return test_tap_finish();
}
