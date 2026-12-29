/*
 *  testpoint.c
 *
 *  Copyright (C) 2026 Andy Lemin (andylemin)
 *
 *  This program can be distributed under the terms of the GNU GPL.
 *  See the file COPYING.
 */

/*!
 * @file
 * @brief The unit tests' point function
 *
 * Outside libafpclient's layers, and in a file no unit program compiles
 * beside the library, so that the pointer exists once.
 * Lane: shared.
 * Northbound: every layer and the front ends.
 * Southbound: none.
 */

#include "testpoint.h"

afpc_point_fn afpc_test_point;

/*!
 * @brief Set the unit tests' point function
 *
 * A unit program sets it once, before its first thread.
 *
 * @param[in] fn  the function, or NULL
 */
void afpc_set_test_point(afpc_point_fn fn)
{
    afpc_test_point = fn;
}
