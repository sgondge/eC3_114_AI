// covers: RISK-04, RISK-13
// kind: unit
// extract: project/AP/ota_backup.c le16, le32, put16, put32, crc16, xtea
//
// Runs the REAL crc16 / xtea / byte-order helpers from project/AP/ota_backup.c (copied verbatim at build time, see
// fwqa/testing/extract_c.py). The session backup that survives an OTA update depends on these being bit-exact: a silent
// change would make every backup unreadable after the update (transaction/session loss).
#include "unity_lite.h"
#include "extracted_ota_backup.h"

static uint16_t crc_buf(const uint8_t *p, size_t n) {
    uint16_t c = 0xFFFFu;
    while (n--) c = crc16(c, *p++);
    return c;
}

static uint32_t lcg_state = 12345u;
static uint32_t lcg(void) { lcg_state = lcg_state * 1664525u + 1013904223u; return lcg_state; }

/* ---- CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) ---- */
static void test_crc16_check_value(void) {            /* the catalogue "check" value for this algorithm */
    TEST_ASSERT_EQUAL_HEX16(0x29B1, crc_buf((const uint8_t *)"123456789", 9));
}
static void test_crc16_empty_is_init(void) { TEST_ASSERT_EQUAL_HEX16(0xFFFF, crc_buf((const uint8_t *)"", 0)); }
static void test_crc16_incremental_equals_oneshot(void) {
    uint8_t b[200]; size_t i, cut;
    for (i = 0; i < sizeof b; i++) b[i] = (uint8_t)lcg();
    for (cut = 0; cut <= sizeof b; cut += 7) {
        uint16_t c = crc_buf(b, cut);
        size_t j;
        for (j = cut; j < sizeof b; j++) c = crc16(c, b[j]);
        TEST_ASSERT_EQUAL_HEX16(crc_buf(b, sizeof b), c);
    }
}
static void test_crc16_detects_every_single_bit_flip(void) {
    uint8_t b[64]; size_t i; int bit; uint16_t ref;
    for (i = 0; i < sizeof b; i++) b[i] = (uint8_t)lcg();
    ref = crc_buf(b, sizeof b);
    for (i = 0; i < sizeof b; i++)
        for (bit = 0; bit < 8; bit++) {
            b[i] ^= (uint8_t)(1u << bit);
            TEST_ASSERT_TRUE_MESSAGE(crc_buf(b, sizeof b) != ref, "single-bit flip not detected");
            b[i] ^= (uint8_t)(1u << bit);
        }
}
static void test_crc16_detects_bursts_up_to_16_bits(void) {
    uint8_t b[48]; size_t i; int start, len; uint16_t ref;
    for (i = 0; i < sizeof b; i++) b[i] = (uint8_t)lcg();
    ref = crc_buf(b, sizeof b);
    for (len = 2; len <= 16; len++)
        for (start = 0; start + len <= (int)(sizeof b * 8); start += 5) {
            uint8_t t[48]; int k;
            memcpy(t, b, sizeof b);
            t[start / 8] ^= (uint8_t)(1u << (start % 8));                          /* burst: first and last bit set, interior random */
            t[(start + len - 1) / 8] ^= (uint8_t)(1u << ((start + len - 1) % 8));
            for (k = 1; k < len - 1; k++) if (lcg() & 1u) t[(start + k) / 8] ^= (uint8_t)(1u << ((start + k) % 8));
            TEST_ASSERT_TRUE_MESSAGE(crc_buf(t, sizeof t) != ref, "burst error <=16 bits not detected");
        }
}

/* ---- XTEA, 32 cycles ---- */
static void test_xtea_published_vector(void) {        /* key 000102..0f, pt 4142434445464748 -> ct 497df3d072612cb5 (Crypto++ / Wikipedia vectors, big-endian words) */
    const uint32_t k[4] = {0x00010203u, 0x04050607u, 0x08090a0bu, 0x0c0d0e0fu};
    uint32_t v[2] = {0x41424344u, 0x45464748u};
    xtea(k, v);
    TEST_ASSERT_EQUAL_HEX32(0x497df3d0u, v[0]);
    TEST_ASSERT_EQUAL_HEX32(0x72612cb5u, v[1]);
}
static void test_xtea_zero_vector(void) {
    const uint32_t k[4] = {0, 0, 0, 0};
    uint32_t v[2] = {0, 0};
    xtea(k, v);
    TEST_ASSERT_EQUAL_HEX32(0xdee9d4d8u, v[0]);
    TEST_ASSERT_EQUAL_HEX32(0xf7131ed9u, v[1]);
}
static void test_xtea_reference_vector(void) {        /* expected values computed with an independent Python implementation */
    const uint32_t k[4] = {0x01234567u, 0x89abcdefu, 0xfedcba98u, 0x76543210u};
    uint32_t v[2] = {0xdeadbeefu, 0x0badf00du};
    xtea(k, v);
    TEST_ASSERT_EQUAL_HEX32(0xd1b5bf91u, v[0]);
    TEST_ASSERT_EQUAL_HEX32(0x739b2794u, v[1]);
}
static void test_xtea_key_and_data_sensitivity(void) {   /* flipping any key/data bit must change the output (no dead key bits) */
    uint32_t k[4] = {1, 2, 3, 4}, base[2] = {9, 10}, ref[2];
    int w, bit;
    memcpy(ref, base, sizeof ref); xtea(k, ref);
    for (w = 0; w < 4; w++)
        for (bit = 0; bit < 32; bit++) {
            uint32_t v[2] = {base[0], base[1]};
            k[w] ^= 1u << bit; xtea(k, v); k[w] ^= 1u << bit;
            TEST_ASSERT_TRUE_MESSAGE(v[0] != ref[0] || v[1] != ref[1], "key bit has no effect");
        }
    for (w = 0; w < 2; w++)
        for (bit = 0; bit < 32; bit++) {
            uint32_t v[2] = {base[0], base[1]};
            v[w] ^= 1u << bit; xtea(k, v);
            TEST_ASSERT_TRUE_MESSAGE(v[0] != ref[0] || v[1] != ref[1], "data bit has no effect");
        }
}

/* ---- little-endian helpers ---- */
static void test_endian_known_bytes(void) {
    uint8_t b[4];
    put32(b, 0x11223344u);
    TEST_ASSERT_EQUAL_HEX8(0x44, b[0]); TEST_ASSERT_EQUAL_HEX8(0x33, b[1]); TEST_ASSERT_EQUAL_HEX8(0x22, b[2]); TEST_ASSERT_EQUAL_HEX8(0x11, b[3]);
    TEST_ASSERT_EQUAL_HEX16(0x3344, le16(b));
    TEST_ASSERT_EQUAL_HEX32(0x11223344u, le32(b));
    put16(b, 0xA1B2u);
    TEST_ASSERT_EQUAL_HEX8(0xB2, b[0]); TEST_ASSERT_EQUAL_HEX8(0xA1, b[1]);
}
static void test_endian_roundtrip_random(void) {
    int i;
    for (i = 0; i < 100000; i++) {
        uint32_t x = lcg(); uint8_t b[6] = {0xEE, 0, 0, 0, 0, 0xEE};
        put32(b + 1, x);
        TEST_ASSERT_EQUAL_HEX32(x, le32(b + 1));
        TEST_ASSERT_EQUAL_HEX8(0xEE, b[0]);                /* no write outside the 4 bytes */
        TEST_ASSERT_EQUAL_HEX8(0xEE, b[5]);
        put16(b + 1, (uint16_t)x);
        TEST_ASSERT_EQUAL_HEX16((uint16_t)x, le16(b + 1));
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_crc16_check_value);
    RUN_TEST(test_crc16_empty_is_init);
    RUN_TEST(test_crc16_incremental_equals_oneshot);
    RUN_TEST(test_crc16_detects_every_single_bit_flip);
    RUN_TEST(test_crc16_detects_bursts_up_to_16_bits);
    RUN_TEST(test_xtea_published_vector);
    RUN_TEST(test_xtea_zero_vector);
    RUN_TEST(test_xtea_reference_vector);
    RUN_TEST(test_xtea_key_and_data_sensitivity);
    RUN_TEST(test_endian_known_bytes);
    RUN_TEST(test_endian_roundtrip_random);
    return UNITY_END();
}
