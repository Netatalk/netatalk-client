/*
 *  test_fuse_kept.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief Unit tests of a mount's record of the kernel's pages kept across
 *        opens
 */

#include <stdint.h>
#include <string.h>

#include "fuse/fuse_kept.h"
#include "tap.h"

#define DATE_NS (INT64_C(1700000000) * 1000000000)
#define LENGTH 4096U
#define INO 1000U

static struct afp_kept kept;
static struct afp_file_info forks[4];

/*!
 * @brief Open a data fork of an inode as fs_open() does once its open answered
 *
 * @param[out] fp        the fork's record
 * @param[in]  ino       its inode
 * @param[in]  writable  whether the open writes
 * @param[in]  settled   whether its stamp settled
 * @param[in]  mod_ns    its stamp's date
 * @param[in]  stale     whether the open was stale
 * @returns 1 where the kernel keeps the pages, else 0
 */
static int open_fork(struct afp_file_info *fp, uint64_t ino, int writable,
                     int settled, int64_t mod_ns, int stale)
{
    memset(fp, 0, sizeof(*fp));
    fp->writable = (unsigned char) writable;
    fp->stamped = 1;
    fp->open_stamp.mod_ns = mod_ns;
    fp->open_stamp.size = LENGTH;
    fp->open_settled = (unsigned char) settled;
    fp->stale = (unsigned char) stale;
    return afp_kept_open(&kept, ino, fp);
}

/*!
 * @brief Whether a settled reader's open of an inode keeps its pages, its
 *        release recording again as it would
 *
 * @param[in] ino  the inode
 * @returns 1 where the open keeps, else 0
 */
static int keeps(uint64_t ino)
{
    int keep = open_fork(&forks[3], ino, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, ino, &forks[3]);
    return keep;
}

/*!
 * @brief A lone settled reader's release records its stamp: an equal open
 *        keeps, another date's forgets the record
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_lone_readers_release_records(void)
{
    afp_kept_init(&kept);

    if (open_fork(&forks[0], INO, 0, 1, DATE_NS, 0) != 0) {
        return 1;
    }

    afp_kept_release(&kept, INO, &forks[0]);

    if (!keeps(INO)) {
        return 2;
    }

    /* An open of another date forgets the record */
    if (open_fork(&forks[0], INO, 0, 1, DATE_NS + 1000000000, 0) != 0) {
        return 3;
    } else if (open_fork(&forks[1], INO, 0, 1, DATE_NS, 0) != 0) {
        return 4;
    }

    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_release(&kept, INO, &forks[0]);

    /* The record holds the newer date */
    if (open_fork(&forks[0], INO, 0, 1, DATE_NS, 0) != 0) {
        return 5;
    }

    afp_kept_release(&kept, INO, &forks[0]);
    afp_kept_destroy(&kept);
    return 0;
}

/*!
 * @brief Of two readers that overlap, the one alone at its open records,
 *        whichever releases first
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_the_reader_alone_at_its_open_records(void)
{
    int ret = 0;

    for (int order = 0; ret == 0 && order < 2; order++) {
        afp_kept_init(&kept);
        open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
        open_fork(&forks[1], INO, 0, 1, DATE_NS, 0);

        if (!forks[0].kept.alone || forks[1].kept.alone) {
            ret = 1;
        }

        afp_kept_release(&kept, INO, &forks[order]);
        afp_kept_release(&kept, INO, &forks[1 - order]);

        if (ret == 0 && !keeps(INO)) {
            ret = 2 + order;
        }

        afp_kept_destroy(&kept);
    }

    return ret;
}

/*!
 * @brief A reader opened while another fork of the file is open records
 *        nothing, so that fork's read-ahead puts no old bytes under a record
 *
 * The first fork opened in its date's second, unsettled.
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_reader_beside_an_open_fork_records_nothing(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 0, DATE_NS, 0);
    open_fork(&forks[1], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);
    afp_kept_release(&kept, INO, &forks[1]);

    if (keeps(INO)) {
        ret = 1;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief No record spans a writer: a reader opened beside it, before it or
 *        after it records nothing that keeps past its release
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_no_record_spans_a_writer(void)
{
    int ret = 0;
    /* A reader opened and released beside an open writer */
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 1, 0, DATE_NS, 0);
    open_fork(&forks[1], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[1]);

    if (open_fork(&forks[2], INO, 0, 1, DATE_NS, 0) != 0) {
        ret = 1;
    }

    afp_kept_release(&kept, INO, &forks[2]);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && keeps(INO)) {
        ret = 2;
    }

    afp_kept_destroy(&kept);
    /* The reader first, alone, then a writer's open and release */
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    open_fork(&forks[1], INO, 1, 0, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && keeps(INO)) {
        ret = 3;
    }

    afp_kept_destroy(&kept);
    /* The reader first, released while a writer is open */
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    open_fork(&forks[1], INO, 1, 0, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && open_fork(&forks[2], INO, 0, 1, DATE_NS, 0) != 0) {
        ret = 4;
    }

    afp_kept_release(&kept, INO, &forks[2]);
    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_destroy(&kept);
    /* A writer's open never keeps */
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && open_fork(&forks[1], INO, 1, 1, DATE_NS, 0) != 0) {
        ret = 5;
    }

    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief A change between a reader's open and its release, and a change
 *        after, forget the record
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_change_forgets_the_record(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_change(&kept, INO);
    afp_kept_release(&kept, INO, &forks[0]);

    if (keeps(INO)) {
        ret = 1;
    }

    /* keeps() recorded again */
    afp_kept_change(&kept, INO);

    if (ret == 0 && keeps(INO)) {
        ret = 2;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief A fork counts in its slot while another inode holds it, so a later
 *        reader of its own inode is not alone while it is open
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_fork_counts_where_another_inode_holds_its_slot(void)
{
    uint64_t other = INO + 1;
    int ret = 0;

    while (afp_kept_slot_of(&kept, other) != afp_kept_slot_of(&kept, INO)) {
        other++;
    }

    afp_kept_init(&kept);
    /* The other inode takes the slot; this inode's fork counts in it */
    open_fork(&forks[0], other, 0, 1, DATE_NS, 0);

    if (open_fork(&forks[1], INO, 0, 1, DATE_NS, 0) != 0) {
        ret = 1;
    }

    afp_kept_release(&kept, other, &forks[0]);
    open_fork(&forks[2], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[2]);

    if (ret == 0 && open_fork(&forks[2], INO, 0, 1, DATE_NS, 0) != 0) {
        ret = 2;
    }

    afp_kept_release(&kept, INO, &forks[2]);
    afp_kept_release(&kept, INO, &forks[1]);

    /* With no fork open, the inode takes the slot at keeps()'s open */
    if (ret == 0 && keeps(INO) != 0) {
        ret = 3;
    } else if (ret == 0 && keeps(INO) != 1) {
        ret = 4;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief An inode keeps its slot while a fork of it is open, so a change made
 *        while another inode's fork is open still reaches the inode's record
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_open_inode_keeps_its_slot(void)
{
    uint64_t other = INO + 1;
    int ret = 0;

    while (afp_kept_slot_of(&kept, other) != afp_kept_slot_of(&kept, INO)) {
        other++;
    }

    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    open_fork(&forks[1], other, 0, 1, DATE_NS, 0);
    afp_kept_change(&kept, INO);
    afp_kept_release(&kept, other, &forks[1]);
    open_fork(&forks[2], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[2]);
    afp_kept_release(&kept, INO, &forks[0]);

    if (keeps(INO)) {
        ret = 1;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief A stale open counts, keeps nothing and moves the generation, so a
 *        reader beside it records nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_stale_open_counts(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);

    if (open_fork(&forks[0], INO, 0, 1, DATE_NS, 1) != 0) {
        ret = 1;
    }

    open_fork(&forks[1], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && keeps(INO)) {
        ret = 2;
    }

    afp_kept_destroy(&kept);
    /* A reader opened alone before the stale open, released after it */
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    open_fork(&forks[1], INO, 0, 1, DATE_NS, 1);
    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && open_fork(&forks[2], INO, 0, 1, DATE_NS, 0) != 0) {
        ret = 3;
    }

    afp_kept_release(&kept, INO, &forks[2]);
    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief An open whose reply failed counts itself off and records nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_a_failed_reply_counts_off(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_failed(&kept, INO, &forks[0]);

    if (keeps(INO)) {
        ret = 1;
    }

    /* keeps() opened alone, so its release recorded */
    if (ret == 0 && !keeps(INO)) {
        ret = 2;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief An open of an equal stamp that has not settled keeps nothing and
 *        forgets the record, as after a resume, where nothing settles
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_an_unsettled_equal_stamp_keeps_nothing(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);

    if (open_fork(&forks[0], INO, 0, 0, DATE_NS, 0) != 0) {
        ret = 1;
    }

    afp_kept_release(&kept, INO, &forks[0]);

    if (ret == 0 && keeps(INO)) {
        ret = 2;
    }

    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief An open whose date equals the record's but whose length differs
 *        keeps nothing
 *
 * @returns 0, or the number of the step that failed
 */
static int utest_another_length_keeps_nothing(void)
{
    int ret = 0;
    afp_kept_init(&kept);
    open_fork(&forks[0], INO, 0, 1, DATE_NS, 0);
    afp_kept_release(&kept, INO, &forks[0]);
    /* open_fork()'s settled reader, a byte longer */
    memset(&forks[1], 0, sizeof(forks[1]));
    forks[1].stamped = 1;
    forks[1].open_stamp.mod_ns = DATE_NS;
    forks[1].open_stamp.size = LENGTH + 1;
    forks[1].open_settled = 1;

    if (afp_kept_open(&kept, INO, &forks[1]) != 0) {
        ret = 1;
    }

    afp_kept_release(&kept, INO, &forks[1]);
    afp_kept_destroy(&kept);
    return ret;
}

/*!
 * @brief Run the record's checks as TAP
 *
 * @param[in] argc  argument count
 * @param[in] argv  arguments for the TAP harness
 * @returns the harness's exit status
 */
int main(int argc, char **argv)
{
    test_tap_init(argc, argv);
    TEST_int(utest_a_lone_readers_release_records(), 0,
             "a lone settled reader's release records: an equal open keeps, "
             "another date's forgets the record");
    TEST_int(utest_the_reader_alone_at_its_open_records(), 0,
             "of two readers that overlap, the one alone at its open "
             "records, whichever releases first");
    TEST_int(utest_a_reader_beside_an_open_fork_records_nothing(), 0,
             "a reader opened while another fork of the file is open records "
             "nothing");
    TEST_int(utest_no_record_spans_a_writer(), 0,
             "no record spans a writer, whichever opens first, and a "
             "writer's open never keeps");
    TEST_int(utest_a_change_forgets_the_record(), 0,
             "a change between a reader's open and release, or after, "
             "forgets the record");
    TEST_int(utest_a_fork_counts_where_another_inode_holds_its_slot(), 0,
             "a fork counts in its slot while another inode holds it, so a "
             "later reader of its inode is not alone");
    TEST_int(utest_an_open_inode_keeps_its_slot(), 0,
             "an inode keeps its slot while a fork of it is open, so a change "
             "beside another inode's fork forgets the record");
    TEST_int(utest_a_stale_open_counts(), 0,
             "a stale open counts and keeps nothing, and a reader beside it "
             "records nothing");
    TEST_int(utest_a_failed_reply_counts_off(), 0,
             "an open whose reply failed counts itself off and records "
             "nothing");
    TEST_int(utest_an_unsettled_equal_stamp_keeps_nothing(), 0,
             "an open of an equal stamp that has not settled keeps nothing "
             "and forgets the record");
    TEST_int(utest_another_length_keeps_nothing(), 0,
             "an open of the record's date and another length keeps nothing");
    return test_tap_finish();
}
