#ifndef MAGNES_TEST_HARNESS_H
#define MAGNES_TEST_HARNESS_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int mag_tests_run = 0;
static int mag_tests_failed = 0;
static int mag_current_failed = 0;

#define MAG_TEST(name) static void test_##name(void)

#define MAG_RUN_TEST(name)                                                     \
    do {                                                                       \
        mag_tests_run++;                                                       \
        mag_current_failed = 0;                                                \
        test_##name();                                                         \
        if (mag_current_failed) {                                              \
            mag_tests_failed++;                                                \
            fprintf(stderr, "  [FAIL] %s\n", #name);                           \
        } else {                                                               \
            printf("  [PASS] %s\n", #name);                                    \
        }                                                                      \
    } while (0)

#define MAG_FAIL(msg)                                                          \
    do {                                                                       \
        fprintf(stderr, "    %s:%d: %s\n", __FILE__, __LINE__, (msg));         \
        mag_current_failed = 1;                                                \
        return;                                                                \
    } while (0)

#define MAG_ASSERT(cond)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "    %s:%d: assertion failed: %s\n", __FILE__,     \
                    __LINE__, #cond);                                          \
            mag_current_failed = 1;                                            \
            return;                                                            \
        }                                                                      \
    } while (0)

#define MAG_ASSERT_EQ_SIZE(a, b)                                               \
    do {                                                                       \
        size_t mag_a_ = (size_t)(a);                                           \
        size_t mag_b_ = (size_t)(b);                                           \
        if (mag_a_ != mag_b_) {                                                \
            fprintf(stderr, "    %s:%d: expected %zu, got %zu (%s == %s)\n",   \
                    __FILE__, __LINE__, mag_b_, mag_a_, #a, #b);               \
            mag_current_failed = 1;                                            \
            return;                                                            \
        }                                                                      \
    } while (0)

#define MAG_ASSERT_EQ_INT(a, b)                                                \
    do {                                                                       \
        long long mag_a_ = (long long)(a);                                     \
        long long mag_b_ = (long long)(b);                                     \
        if (mag_a_ != mag_b_) {                                                \
            fprintf(stderr, "    %s:%d: expected %lld, got %lld (%s == %s)\n", \
                    __FILE__, __LINE__, mag_b_, mag_a_, #a, #b);               \
            mag_current_failed = 1;                                            \
            return;                                                            \
        }                                                                      \
    } while (0)

#define MAG_ASSERT_STR_EQ(a, b)                                                \
    do {                                                                       \
        const char *mag_a_ = (a);                                              \
        const char *mag_b_ = (b);                                              \
        if (mag_a_ == NULL || mag_b_ == NULL || strcmp(mag_a_, mag_b_) != 0) { \
            fprintf(stderr,                                                    \
                    "    %s:%d: expected \"%s\", got \"%s\" (%s == %s)\n",     \
                    __FILE__, __LINE__, mag_b_ ? mag_b_ : "(null)",            \
                    mag_a_ ? mag_a_ : "(null)", #a, #b);                       \
            mag_current_failed = 1;                                            \
            return;                                                            \
        }                                                                      \
    } while (0)

#define MAG_ASSERT_MEM_EQ(a, b, len)                                           \
    do {                                                                       \
        size_t mag_len_ = (size_t)(len);                                       \
        if (mag_len_ > 0 && memcmp((a), (b), mag_len_) != 0) {                 \
            fprintf(stderr, "    %s:%d: memory mismatch (%zu bytes)\n",        \
                    __FILE__, __LINE__, mag_len_);                             \
            mag_current_failed = 1;                                            \
            return;                                                            \
        }                                                                      \
    } while (0)

#define MAG_TEST_SUMMARY()                                                     \
    do {                                                                       \
        printf("Summary: %d/%d passed\n", mag_tests_run - mag_tests_failed,    \
               mag_tests_run);                                                 \
        return mag_tests_failed ? 1 : 0;                                       \
    } while (0)

#endif /* MAGNES_TEST_HARNESS_H */
