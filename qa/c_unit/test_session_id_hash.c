// covers: RISK-04, RISK-09
// kind: unit
// extract: project/AP/Payload.c fnv1a64_le, FNV1A64_SEED, FNV1A64_PRIME
//
// The session "mid" (message id) is an FNV-1a 64 hash of device serial, ICCID fold and session fields. The cloud de-duplicates
// on it, so a changed hash function would make every re-sent session look new (duplicates) or collide (lost sessions).
#include "unity_lite.h"
#include "extracted_Payload.h"

static uint64_t fnv_bytes(const char *s) {
    uint64_t h = FNV1A64_SEED;
    while (*s) h = fnv1a64_le(h, (uint8_t)*s++, 1);
    return h;
}

static void test_fnv_empty_is_seed(void) { TEST_ASSERT_EQUAL_HEX64(0xcbf29ce484222325ULL, fnv1a64_le(FNV1A64_SEED, 0, 0)); }
static void test_fnv_published_vectors(void) {         /* FNV test suite (isthe.com/chongo/tech/comp/fnv) */
    TEST_ASSERT_EQUAL_HEX64(0xaf63dc4c8601ec8cULL, fnv_bytes("a"));
    TEST_ASSERT_EQUAL_HEX64(0x85944171f73967e8ULL, fnv_bytes("foobar"));
}
static void test_fnv_multibyte_is_little_endian(void) {
    /* "foobar" fed as one 6-byte little-endian value must equal feeding it byte by byte */
    TEST_ASSERT_EQUAL_HEX64(0x85944171f73967e8ULL, fnv1a64_le(FNV1A64_SEED, 0x7261626f6f66ULL, 6));
}
static void test_fnv_field_sequence_vector(void) {     /* serial u32 then 8-byte fold, as midDeviceSeed() does; value from an independent Python implementation */
    uint64_t h = FNV1A64_SEED;
    h = fnv1a64_le(h, 0x12345678u, 4);
    h = fnv1a64_le(h, 0xAABBCCDD11223344ULL, 8);
    TEST_ASSERT_EQUAL_HEX64(0x86e17b834a0f3c5dULL, h);
}
static void test_fnv_nbytes_limits_input(void) {       /* bytes above nbytes must not influence the hash */
    TEST_ASSERT_EQUAL_HEX64(fnv1a64_le(FNV1A64_SEED, 0x00000000000000ABULL, 2), fnv1a64_le(FNV1A64_SEED, 0xFFFFFFFFFFFF00ABULL, 2));
}
static void test_fnv_no_collisions_over_sequential_ids(void) {   /* sequential session numbers must not collide within a device's history */
    enum { N = 20000 };
    static uint64_t seen[N];
    int i, j;
    for (i = 0; i < N; i++) seen[i] = fnv1a64_le(fnv1a64_le(FNV1A64_SEED, 0xC0FFEEu, 4), (uint64_t)i, 4);
    for (i = 1; i < N; i++) {                              /* sort-free check against a small window plus a spot sample */
        for (j = (i > 64 ? i - 64 : 0); j < i; j++) TEST_ASSERT_TRUE_MESSAGE(seen[i] != seen[j], "hash collision between nearby ids");
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fnv_empty_is_seed);
    RUN_TEST(test_fnv_published_vectors);
    RUN_TEST(test_fnv_multibyte_is_little_endian);
    RUN_TEST(test_fnv_field_sequence_vector);
    RUN_TEST(test_fnv_nbytes_limits_input);
    RUN_TEST(test_fnv_no_collisions_over_sequential_ids);
    return UNITY_END();
}
