/**
 * @file        rc522_version.h
 * @brief       The version of rc522, written by libNIMA from libnima.yml.
 *
 * Change version: in libnima.yml, not this file. libNIMA writes it again on every
 * install, and its editor whenever it saves libnima.yml.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RC522_VERSION_H
#define RC522_VERSION_H

#define RC522_VERSION_MAJOR      1
#define RC522_VERSION_MINOR      0
#define RC522_VERSION_PATCH      0

/** The version as one number, for #if RC522_VERSION >= RC522_VERSION_OF(1, 2, 0). */
#define RC522_VERSION_OF(major, minor, patch)  ((major) * 65536UL + (minor) * 256UL + (patch))
#define RC522_VERSION            RC522_VERSION_OF(RC522_VERSION_MAJOR, RC522_VERSION_MINOR, RC522_VERSION_PATCH)

/** The version as text, such as "1.2.0", made from the three numbers. */
#define RC522_VERSION_STRING     RC522_VERSION_TEXT(RC522_VERSION_MAJOR) "." \
                                 RC522_VERSION_TEXT(RC522_VERSION_MINOR) "." \
                                 RC522_VERSION_TEXT(RC522_VERSION_PATCH)
#define RC522_VERSION_TEXT(x)    RC522_VERSION_TEXT_(x)
#define RC522_VERSION_TEXT_(x)   #x

#endif /* RC522_VERSION_H */
