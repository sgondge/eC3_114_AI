/* unity_lite.h - minimal Unity-compatible test harness (single header, C99, host only).
 * Output line per test:   <file>:<line>:<test>:PASS   |   <file>:<line>:<test>:FAIL: <message>   |   ...:IGNORE
 * Same format as ThrowTheSwitch Unity, so fwqa's parser (and CTest wrappers) read either. */
#ifndef UNITY_LITE_H
#define UNITY_LITE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <setjmp.h>

static jmp_buf unity_jmp;
static const char *unity_cur_name;
static int unity_run, unity_fail, unity_ign;
static int unity_failed_now, unity_ignored_now;
static int unity_fail_line;
static char unity_msg[300];

static void unity_fail_at(int line, const char *fmt, ...);
#include <stdarg.h>
static void unity_fail_at(int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(unity_msg, sizeof unity_msg, fmt, ap);
    va_end(ap);
    unity_fail_line = line;
    unity_failed_now = 1;
    longjmp(unity_jmp, 1);
}

#define TEST_FAIL_MESSAGE(m)            unity_fail_at(__LINE__, "%s", (m))
#define TEST_FAIL()                     unity_fail_at(__LINE__, "explicit fail")
#define TEST_IGNORE_MESSAGE(m)          do { unity_ignored_now = 1; snprintf(unity_msg, sizeof unity_msg, "%s", (m)); unity_fail_line = __LINE__; longjmp(unity_jmp, 1); } while (0)
#define TEST_ASSERT(c)                  do { if (!(c)) unity_fail_at(__LINE__, "assertion failed: %s", #c); } while (0)
#define TEST_ASSERT_TRUE(c)             TEST_ASSERT(c)
#define TEST_ASSERT_FALSE(c)            TEST_ASSERT(!(c))
#define TEST_ASSERT_NULL(p)             TEST_ASSERT((p) == NULL)
#define TEST_ASSERT_NOT_NULL(p)         TEST_ASSERT((p) != NULL)
#define TEST_ASSERT_TRUE_MESSAGE(c, m)  do { if (!(c)) unity_fail_at(__LINE__, "%s", (m)); } while (0)
#define TEST_ASSERT_EQUAL_UINT64(e, a)  do { uint64_t e_ = (uint64_t)(e), a_ = (uint64_t)(a); if (e_ != a_) unity_fail_at(__LINE__, "expected 0x%llX was 0x%llX", (unsigned long long)e_, (unsigned long long)a_); } while (0)
#define TEST_ASSERT_EQUAL_UINT32(e, a)  TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_UINT16(e, a)  TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_UINT8(e, a)   TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_HEX64(e, a)   TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_HEX32(e, a)   TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_HEX16(e, a)   TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_HEX8(e, a)    TEST_ASSERT_EQUAL_UINT64(e, a)
#define TEST_ASSERT_EQUAL_INT(e, a)     do { long long e_ = (long long)(e), a_ = (long long)(a); if (e_ != a_) unity_fail_at(__LINE__, "expected %lld was %lld", e_, a_); } while (0)
#define TEST_ASSERT_NOT_EQUAL_UINT64(e, a) do { if ((uint64_t)(e) == (uint64_t)(a)) unity_fail_at(__LINE__, "values equal: 0x%llX", (unsigned long long)(uint64_t)(a)); } while (0)
#define TEST_ASSERT_EQUAL_MEMORY(e, a, n) do { if (memcmp((e), (a), (n)) != 0) unity_fail_at(__LINE__, "memory differs (%d bytes)", (int)(n)); } while (0)
#define TEST_ASSERT_EQUAL_STRING(e, a)  do { if (strcmp((e), (a)) != 0) unity_fail_at(__LINE__, "expected \"%s\" was \"%s\"", (e), (a)); } while (0)
#define TEST_ASSERT_LESS_OR_EQUAL_UINT32(t, a) do { if ((uint64_t)(a) > (uint64_t)(t)) unity_fail_at(__LINE__, "%llu > %llu", (unsigned long long)(a), (unsigned long long)(t)); } while (0)

#define UNITY_BEGIN()   (unity_run = unity_fail = unity_ign = 0)
#define RUN_TEST(fn)    do { unity_cur_name = #fn; unity_run++; unity_failed_now = unity_ignored_now = 0; \
        if (setjmp(unity_jmp) == 0) { fn(); } \
        if (unity_failed_now) { unity_fail++; printf("%s:%d:%s:FAIL: %s\n", __FILE__, unity_fail_line, #fn, unity_msg); } \
        else if (unity_ignored_now) { unity_ign++; printf("%s:%d:%s:IGNORE: %s\n", __FILE__, unity_fail_line, #fn, unity_msg); } \
        else printf("%s:%d:%s:PASS\n", __FILE__, __LINE__, #fn); } while (0)
#define UNITY_END()     (printf("\n-----------------------\n%d Tests %d Failures %d Ignored\n%s\n", unity_run, unity_fail, unity_ign, unity_fail ? "FAIL" : "OK"), unity_fail ? 1 : 0)

#endif
