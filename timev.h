#ifndef RUBY_TIMEV_H
#define RUBY_TIMEV_H
#include "ruby/ruby.h"
#include "internal/bignum.h"

struct vtm {
    VALUE year; /* 2000 for example.  Integer. */
    VALUE subsecx; /* 0 <= subsecx < TIME_SCALE.  possibly Rational. */
    VALUE utc_offset; /* -3600 as -01:00 for example.  possibly Rational. */
    VALUE zone; /* "JST", "EST", "EDT", etc. as String */
    unsigned int yday:9; /* 1..366 */
    unsigned int mon:4; /* 1..12 */
    unsigned int mday:5; /* 1..31 */
    unsigned int hour:5; /* 0..23 */
    unsigned int min:6; /* 0..59 */
    unsigned int sec:6; /* 0..60 */
    unsigned int wday:3; /* 0:Sunday, 1:Monday, ..., 6:Saturday 7:init */
    unsigned int isdst:2; /* 0:StandardTime 1:DayLightSavingTime 3:init */

    /* Flags for struct time_object */
    unsigned int tzmode:3; /* 0:localtime 1:utc 2:fixoff 3:uninitialized */
    unsigned int tm_got:1;
};

#define TIME_SCALE 1000000000

#ifndef TYPEOF_TIMEVAL_TV_SEC
# define TYPEOF_TIMEVAL_TV_SEC time_t
#endif
#ifndef TYPEOF_TIMEVAL_TV_USEC
# if INT_MAX >= 1000000
# define TYPEOF_TIMEVAL_TV_USEC int
# else
# define TYPEOF_TIMEVAL_TV_USEC long
# endif
#endif

#if SIZEOF_TIME_T == SIZEOF_LONG
typedef unsigned long unsigned_time_t;
#elif SIZEOF_TIME_T == SIZEOF_INT
typedef unsigned int unsigned_time_t;
#elif SIZEOF_TIME_T == SIZEOF_LONG_LONG
typedef unsigned LONG_LONG unsigned_time_t;
#else
# error cannot find integer type which size is same as time_t.
#endif

/* Write two decimal digits for n < 100. */
static inline char *
ruby_time_format_2(char *ptr, unsigned int n)
{
    memcpy(ptr, ruby_decimal_digit_pairs[n], 2);
    return ptr + 2;
}

/* Write four decimal digits for n < 10000. */
static inline char *
ruby_time_format_4(char *ptr, unsigned int n)
{
    ptr = ruby_time_format_2(ptr, n / 100);
    return ruby_time_format_2(ptr, n % 100);
}

/* Write up to nine leading digits. For 2, 4, 6 or 8 digits, the caller
 * must allow the last pair to write one byte beyond the requested width. */
static inline void
ruby_time_format_nsec(char *ptr, unsigned int nsec, int digits)
{
    /* dN is the first N digits of the nine-digit fraction. */
    const unsigned int d1 = nsec / 100000000;
    const unsigned int d3 = nsec / 1000000;
    const unsigned int d5 = nsec / 10000;
    const unsigned int d7 = nsec / 100;

    ptr[0] = '0' + d1;
    if (digits >= 2) ruby_time_format_2(ptr + 1, d3 - d1 * 100);
    if (digits >= 4) ruby_time_format_2(ptr + 3, d5 - d3 * 100);
    if (digits >= 6) ruby_time_format_2(ptr + 5, d7 - d5 * 100);
    if (digits >= 8) ruby_time_format_2(ptr + 7, nsec - d7 * 100);
}

/* strftime.c */
#ifdef RUBY_ENCODING_H
VALUE rb_strftime_timespec(const char *format, size_t format_len, rb_encoding *enc,
                           VALUE time, const struct vtm *vtm, struct timespec *ts, int gmt);
VALUE rb_strftime(const char *format, size_t format_len, rb_encoding *enc,
                  VALUE time, const struct vtm *vtm, VALUE timev, int gmt);
#endif

/* time.c */
VALUE rb_time_zone_abbreviation(VALUE zone, VALUE time);

#endif
