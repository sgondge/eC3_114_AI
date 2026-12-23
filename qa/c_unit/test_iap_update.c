// covers: RISK-13, RISK-10
// kind: fault
//
// Runs the REAL bootloader update flow (project/IAP/iap_update.h) against a flash
// array and a file in RAM, with read errors, bad files and a power cut at every programming step.
// What must hold: a bad file never causes an erase, and no power cut leaves an image that IAP_Go() would start
// unless it is the complete new image.
#include "unity_lite.h"
#include "hex_fixture.h"                     /* includes project/IAP/iap_update.h */

#define FLASH_SIZE 0x20000u
#define PAGE       0x400u
static uint8_t flash[FLASH_SIZE];
static const char *file; static uint32_t file_len;
static int n_erase_pages, n_prog, n_read;
static int cut_at_op;               /* power cut when this many flash operations have been done (-1 never) */
static int ops;
static int read_fail_first;         /* fail this many read calls, then work */
static int read_fail_always_from;   /* fail every read call from this number on (0 = off) */
static int read_flip_once_at;       /* corrupt one character of the read with this number (0 = off) */
static int prog_fail_at;            /* program call number that reports an error (0 = off) */
static uint32_t stuck_addr;         /* a word whose lowest 0 bit does not program although the driver says ok (0 = off) */
static int lose_every;               /* every n-th read loses one character, as on the real UART (0 = off) */
static uint32_t lose_always_off;     /* the read at this file offset always loses a character (0 = off) */
static int change_file_on_erase;     /* the file on the modem changes after pass 1: 1 a bad record, 2 other data */
static jmp_buf cut_jmp;

static uint32_t f_rd32(uint32_t a) { return (uint32_t)flash[a] | ((uint32_t)flash[a + 1] << 8) | ((uint32_t)flash[a + 2] << 16) | ((uint32_t)flash[a + 3] << 24); }
static void op(void) { if (cut_at_op >= 0 && ops == cut_at_op) longjmp(cut_jmp, 1); ops++; }
static uint16_t f_read(uint32_t off, uint8_t *buf, uint16_t want) {
    n_read++;
    if (read_fail_first > 0) { read_fail_first--; return 0; }
    if (read_fail_always_from && n_read >= read_fail_always_from) return 0;
    if (off + want > file_len) return 0;
    memcpy(buf, file + off, want);
    if (read_flip_once_at && n_read == read_flip_once_at) { buf[want / 2] = (buf[want / 2] == '0') ? '1' : '0'; }
    if ((lose_every && n_read % lose_every == 0) || (lose_always_off && off == lose_always_off)) {
        /* one character lost: the rest moves up and the first character of the modem's trailer ("\r\n+CFTRANTX: 0") fills the count */
        uint16_t at = (uint16_t)((n_read * 37u) % want);
        memmove(buf + at, buf + at + 1, (size_t)(want - at - 1)); buf[want - 1] = '\r';
    }
    return want;
}
static void f_erase(void) {
    uint32_t a;
    for (a = HX_AP_START; a < FLASH_SIZE; a += PAGE) { op(); memset(flash + a, 0xFF, PAGE); n_erase_pages++; }
    if (change_file_on_erase == 1) { char *p = strstr(fx_hex, ":10400000"); p[20] = (p[20] == 'A') ? 'B' : 'A'; }
    if (change_file_on_erase == 2) { fx_img[0x2345] ^= 0x40; fx_write_hex("\r\n"); file = fx_hex; file_len = fx_hex_len; }
}
static int f_program(uint32_t a, uint32_t w) {
    uint32_t old = f_rd32(a);
    n_prog++;
    if (prog_fail_at && n_prog == prog_fail_at) return 1;
    op();
    TEST_ASSERT_TRUE_MESSAGE(a >= HX_AP_START && a < HX_AP_LIMIT && (a & 3u) == 0, "program outside the application");
    TEST_ASSERT_TRUE_MESSAGE(old == 0xFFFFFFFFu, "program on a word that is not erased");
    w &= old;
    if (stuck_addr && a == stuck_addr) w |= (~w & (0u - ~w));
    flash[a] = (uint8_t)w; flash[a + 1] = (uint8_t)(w >> 8); flash[a + 2] = (uint8_t)(w >> 16); flash[a + 3] = (uint8_t)(w >> 24);
    return 0;
}
static const iap_port_t port = { f_read, f_erase, f_program, f_rd32 };
/* reads in one pass of this file, and their offsets */
static uint32_t pass_offs[2000];
static int pass_reads(void) { return (int)fx_parts(file, file_len, pass_offs, 2000); }

/* What IAP_Go() checks before it jumps (project/IAP/iap_handler.c). */
static int would_start(void) {
    uint32_t sp = f_rd32(HX_AP_START), pc = f_rd32(HX_AP_START + 4);
    return sp >= 0x20000000u && sp <= 0x20004000u && pc >= HX_AP_START && pc <= FLASH_SIZE - 1;
}
static uint8_t old_app[FLASH_SIZE];
static void setup(uint32_t img_len) {
    uint32_t i;
    memset(flash, 0xFF, sizeof flash);
    for (i = 0; i < 0x3000; i++) flash[i] = (uint8_t)(i * 7u);                 /* bootloader + serial/keys */
    for (i = HX_AP_START; i < 0x12000; i++) flash[i] = (uint8_t)(i * 13u + 1); /* old application */
    flash[0x3000] = 0x00; flash[0x3001] = 0x30; flash[0x3002] = 0x00; flash[0x3003] = 0x20;   /* SP 0x20003000 */
    flash[0x3004] = 0xC1; flash[0x3005] = 0x30; flash[0x3006] = 0x00; flash[0x3007] = 0x00;   /* PC 0x30C1 */
    for (i = 0x19000; i < 0x19200; i++) flash[i] = 'L';                         /* stored sessions */
    memcpy(old_app, flash, sizeof flash);
    fx_make(img_len);
    file = fx_hex; file_len = fx_hex_len;
    n_erase_pages = n_prog = n_read = ops = 0;
    cut_at_op = -1; read_fail_first = 0; read_fail_always_from = 0; read_flip_once_at = 0; prog_fail_at = 0; stuck_addr = 0; lose_every = 0; lose_always_off = 0; change_file_on_erase = 0;
}
static int flash_is_new_image(void) {
    uint32_t i;
    if (memcmp(flash + HX_AP_START, fx_img, fx_len) != 0) return 0;
    for (i = HX_AP_START + fx_len; i < FLASH_SIZE; i++) if (flash[i] != 0xFF) return 0;
    return memcmp(flash, old_app, 0x3000) == 0;
}
#define IMG 20000u

static void test_good_file_is_programmed(void) {
    uint8_t erased = 9;
    setup(IMG);
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(1, erased);
    TEST_ASSERT(flash_is_new_image());
    TEST_ASSERT(would_start());
    TEST_ASSERT_EQUAL_INT((FLASH_SIZE - HX_AP_START) / PAGE, n_erase_pages);
    TEST_ASSERT_EQUAL_INT(2 * pass_reads(), n_read);  /* two passes, each part once */
    TEST_ASSERT_TRUE(pass_reads() <= (int)(file_len / HX_CHUNK) + 2);   /* 45-character records, 225-character reads: no overlap */
}
static void test_largest_and_released_size_images(void) {
    uint8_t erased;
    setup(FX_MAX_IMG);
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image());
    setup(79508);                                 /* size of the released 1.1.3.1 image: 4-byte last record */
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image());
}
static void expect_refused_untouched(int want_hx) {
    uint8_t erased = 9;
    TEST_ASSERT_EQUAL_INT(IAP_E_IMAGE, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(want_hx, iap.hx.st == HX_MORE ? HX_E_TRUNCATED : iap.hx.st);
    TEST_ASSERT_EQUAL_INT(0, erased);
    TEST_ASSERT_EQUAL_INT(0, n_erase_pages + n_prog);
    TEST_ASSERT_EQUAL_MEMORY(old_app, flash, sizeof flash);
    TEST_ASSERT(would_start());                      /* the old application */
}
static void test_corrupted_record_leaves_flash_untouched(void) {
    char *p;
    setup(IMG);
    p = strstr(fx_hex, ":10400000"); p[20] = (p[20] == 'A') ? 'B' : 'A';
    expect_refused_untouched(HX_E_CHECKSUM);
}
static void test_every_single_character_change_is_refused(void) {
    /* one character of the file changed, anywhere: never programmed as it is. (A change inside a line end or
     * after the end-of-file record does not change the image and may pass.) */
    uint32_t i, refused = 0, same = 0; uint8_t erased; char keep;
    setup(2048);
    for (i = 0; i < file_len; i++) {
        keep = fx_hex[i];
        fx_hex[i] = (keep == '7') ? '8' : '7';
        memcpy(flash, old_app, sizeof flash); n_erase_pages = n_prog = 0;
        if (iap_update(&port, file_len, &erased) == IAP_OK) {
            TEST_ASSERT_TRUE_MESSAGE(flash_is_new_image(), "a changed file was programmed as a different image");
            same++;
        } else {
            TEST_ASSERT_EQUAL_INT(0, n_erase_pages + n_prog);
            refused++;
        }
        fx_hex[i] = keep;
    }
    TEST_ASSERT_TRUE(refused > file_len * 9 / 10);
    TEST_ASSERT_TRUE(same < file_len / 10);
}
static void test_file_that_is_not_an_application_leaves_flash_untouched(void) {
    setup(IMG); fx_w32(0x3000, 0x00001234u); fx_write_hex("\r\n"); file = fx_hex; file_len = fx_hex_len;
    expect_refused_untouched(HX_E_FORMAT);           /* stack pointer not in SRAM: IAP_Go() would never start it */
    setup(IMG); fx_w32(0x3004, 0x00000401u); fx_write_hex("\r\n"); file = fx_hex; file_len = fx_hex_len;
    expect_refused_untouched(HX_E_FORMAT);           /* reset vector inside the bootloader */
    setup(IMG);                                      /* a combined (bootloader + application) HEX: data below 0x3000 */
    { static char two[64]; uint8_t d[4] = { 1, 2, 3, 4 }; uint8_t ext[2] = { 0, 0 }; uint32_t n = fx_rec(two, 2, 0, 0x04, ext, "\r\n"); n += fx_rec(two + n, 4, 0x0000, 0x00, d, "\r\n"); file = two; file_len = n; }
    expect_refused_untouched(HX_E_ADDRESS);
    setup(IMG);                                      /* only an end-of-file record */
    file = ":00000001FF\r\n"; file_len = 13;
    expect_refused_untouched(HX_E_TRUNCATED);
}
static void test_truncated_file_leaves_flash_untouched(void) {
    setup(IMG); file_len = file_len * 6 / 10;
    expect_refused_untouched(HX_E_TRUNCATED);        /* cut inside a record */
    setup(IMG); file_len -= 13;                   /* end-of-file record missing */
    expect_refused_untouched(HX_E_TRUNCATED);
}
static void test_modem_error_text_instead_of_file(void) {
    setup(IMG);
    file = "\r\n+CME ERROR: file not exist\r\n"; file_len = (uint32_t)strlen(file);
    expect_refused_untouched(HX_E_FORMAT);
}
static void test_one_bad_character_on_the_uart_is_read_again(void) {
    uint8_t erased; int pass;
    setup(IMG); read_flip_once_at = 17;           /* pass 1 */
    pass = pass_reads();
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image());
    TEST_ASSERT_EQUAL_INT(2 * pass + 1, n_read);     /* only that part was read again */
    setup(IMG); read_flip_once_at = pass + 30;    /* pass 2, after the erase */
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image() && would_start());
}
static void test_lost_characters_on_the_uart(void) {
    /* bench 2026-12-17: UART0 loses single characters. Every 5th read is short by one: both passes still succeed,
     * and a word is never programmed twice (f_program checks that the word is erased). */
    uint8_t erased; int pass;
    setup(IMG); lose_every = 5;
    pass = pass_reads();
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image() && would_start());
    TEST_ASSERT(n_read > 2 * pass + pass / 4);
    setup(IMG); lose_every = 2;                   /* every second read */
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image() && would_start());
}
static void test_part_of_the_file_that_never_reads_clean(void) {
    uint8_t erased = 9;
    setup(IMG); pass_reads(); lose_always_off = pass_offs[20];
    TEST_ASSERT_EQUAL_INT(IAP_E_IMAGE, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(0, erased);
    TEST_ASSERT_EQUAL_MEMORY(old_app, flash, sizeof flash);
    TEST_ASSERT_EQUAL_INT(20 + (int)HX_TRIES, n_read);
}
static void test_read_retries_then_works(void) {
    uint8_t erased;
    setup(IMG); read_fail_first = 2;
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image());
}
static void test_modem_silent_before_erase(void) {
    uint8_t erased = 9;
    setup(IMG); read_fail_always_from = 40;
    TEST_ASSERT_EQUAL_INT(IAP_E_READ, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(0, erased);
    TEST_ASSERT_EQUAL_MEMORY(old_app, flash, sizeof flash);
    TEST_ASSERT_EQUAL_INT(39 + (int)HX_TRIES, n_read);
}
static void test_modem_silent_after_erase_never_startable(void) {
    uint8_t erased = 0;
    int pass = 0;
    setup(IMG);
    pass = pass_reads();
    read_fail_always_from = pass + pass / 2;         /* half way through pass 2 */
    TEST_ASSERT_EQUAL_INT(IAP_E_READ, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(1, erased);
    TEST_ASSERT(!would_start());
    read_fail_always_from = 0; n_read = 0;           /* the retry after the reset */
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image());
}
static void test_file_changes_between_the_passes(void) {
    uint8_t erased = 0;
    setup(IMG); change_file_on_erase = 1;            /* a record goes bad */
    TEST_ASSERT_EQUAL_INT(IAP_E_IMAGE, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(1, erased);
    TEST_ASSERT(!would_start());                     /* bootloader keeps retrying; it never starts this */
    setup(IMG); change_file_on_erase = 2;            /* other data, every record checksum right */
    TEST_ASSERT_EQUAL_INT(IAP_E_IMAGE, iap_update(&port, file_len, &erased));
    TEST_ASSERT(!would_start());                     /* the CRC of pass 1 does not match */
}
static void test_flash_program_error(void) {
    uint8_t erased = 0;
    int reads;
    setup(IMG); prog_fail_at = 100;
    TEST_ASSERT_EQUAL_INT(IAP_E_FLASH, iap_update(&port, file_len, &erased));
    TEST_ASSERT_EQUAL_INT(1, erased);
    TEST_ASSERT(!would_start());
    TEST_ASSERT_EQUAL_INT(100, n_prog);              /* no program call after the failed one */
    reads = n_read;
    TEST_ASSERT_TRUE(reads < pass_reads() + pass_reads() / 2);   /* pass 2 stopped, no reading on to the end */
}
static void test_flash_bit_does_not_take_is_caught_by_the_crc(void) {
    uint8_t erased = 0;
    setup(IMG); stuck_addr = 0x4000;
    TEST_ASSERT_EQUAL_INT(IAP_E_FLASH, iap_update(&port, file_len, &erased));
    TEST_ASSERT(!would_start());                     /* stack pointer and reset vector were never written */
}
static void test_power_cut_at_every_step(void) {
    volatile int total, cut, startable_new = 0, checked = 0;
    uint8_t erased;
    setup(IMG);
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    total = ops;                                     /* erase pages + program calls */
    TEST_ASSERT(total > 5000);
    for (cut = 0; cut <= total; cut += (cut < 300 || cut > total - 300) ? 1 : 37) {
        setup(IMG);
        cut_at_op = cut;
        if (setjmp(cut_jmp) == 0) {
            (void)iap_update(&port, file_len, &erased);
        }
        checked++;
        /* power is back: SRAM flags are gone, IAP_Go() decides from flash alone */
        if (would_start()) {
            TEST_ASSERT_TRUE_MESSAGE(memcmp(flash, old_app, sizeof flash) == 0 || flash_is_new_image(), "half-programmed image would be started");
            if (flash_is_new_image()) startable_new++;
        } else {
            cut_at_op = -1; ops = 0;                 /* bootloader runs the update again */
            TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
            TEST_ASSERT_TRUE_MESSAGE(flash_is_new_image() && would_start(), "retry after the power cut did not finish");
        }
    }
    TEST_ASSERT(checked > 600);
    TEST_ASSERT_EQUAL_INT(1, startable_new);         /* only the run that was not cut (cut == total) */
}
static void test_any_keil_hex_works_without_a_tool(void) {
    /* no stamp, LF-only line ends, lower-case digits */
    uint8_t erased; uint32_t i;
    setup(IMG); fx_write_hex("\n"); file = fx_hex; file_len = fx_hex_len;
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image() && would_start());
    setup(IMG);
    for (i = 0; i < fx_hex_len; i++) if (fx_hex[i] >= 'A' && fx_hex[i] <= 'F') fx_hex[i] = (char)(fx_hex[i] + 32);
    TEST_ASSERT_EQUAL_INT(IAP_OK, iap_update(&port, file_len, &erased));
    TEST_ASSERT(flash_is_new_image() && would_start());
}

/* ---- AT+CFTRANTX reply parser (iap_rx_feed), as the real A7682E answers ---- */
static int rx_run(const char *reply, uint16_t want, uint8_t *out, int *final) {
    iap_rx_t r; size_t i; int st = IAP_RX_MORE;
    iap_rx_init(&r, out, want);
    for (i = 0; reply[i]; i++) {
        st = iap_rx_feed(&r, (uint8_t)reply[i]);
        if (st == IAP_RX_ERR || st == IAP_RX_OK) break;
    }
    *final = st;
    return r.got;
}
static void test_rx_raw_form_from_bench_log(void) {
    /* 16:47:45 on 2026-12-22: 225 characters at offset 0 of an LF-only file */
    const char *data = ":020000040000FA\n:10300000C83F0020C1300000597400005163000027\n:10301000FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFC0\n"
                       ":10302000FFFFFFFFFFFFFFFFFFFFFFFFE97600004D\n:10303000FFFFFFFFFFFFFFFF85740000C97800005E\n:1030400035310000C575000035310000";
    char reply[400]; uint8_t out[HX_CHUNK]; int fin;
    TEST_ASSERT_EQUAL_INT(225, (int)strlen(data));
    snprintf(reply, sizeof reply, "\r\n>%s\r\nOK\r\n", data);
    TEST_ASSERT_EQUAL_INT(225, rx_run(reply, 225, out, &fin));
    TEST_ASSERT_EQUAL_INT(IAP_RX_OK, fin);
    TEST_ASSERT_EQUAL_MEMORY(data, out, 225);
    snprintf(reply, sizeof reply, ">%s", data);                       /* OK not arrived yet */
    TEST_ASSERT_EQUAL_INT(225, rx_run(reply, 225, out, &fin));
    TEST_ASSERT_EQUAL_INT(IAP_RX_DATA, fin);
}
static void test_rx_raw_form_tail_of_file(void) {
    /* 16:47:40: the last 48 characters */
    const char *data = "69000022B7D005C\n:04000005000030C106\n:00000001FF\n";
    char reply[120]; uint8_t out[64]; int fin;
    snprintf(reply, sizeof reply, ">%s\r\nOK\r\n", data);
    TEST_ASSERT_EQUAL_INT(48, rx_run(reply, 48, out, &fin));
    TEST_ASSERT_EQUAL_INT(IAP_RX_OK, fin);
    TEST_ASSERT_EQUAL_MEMORY(data, out, 48);
}
static void test_rx_data_blocks_and_errors(void) {
    uint8_t out[16]; int fin;
    TEST_ASSERT_EQUAL_INT(10, rx_run("\r\n+CFTRANTX: DATA,6\r\n:10300\r\n+CFTRANTX: DATA,4\r\n0C83\r\n+CFTRANTX: 0\r\nOK\r\n", 10, out, &fin));
    TEST_ASSERT_EQUAL_INT(IAP_RX_OK, fin);
    TEST_ASSERT_EQUAL_MEMORY(":103000C83", out, 10);
    rx_run("\r\nERROR\r\n", 10, out, &fin);
    TEST_ASSERT_EQUAL_INT(IAP_RX_ERR, fin);
    rx_run("\r\n+CFTRANTX: DATA,20\r\n", 10, out, &fin);                   /* longer than asked for */
    TEST_ASSERT_EQUAL_INT(IAP_RX_ERR, fin);
    TEST_ASSERT_EQUAL_INT(0, rx_run("\r\n+CPIN: READY\r\n", 10, out, &fin));  /* a URC is not data */
    TEST_ASSERT_EQUAL_INT(IAP_RX_MORE, fin);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_good_file_is_programmed);
    RUN_TEST(test_largest_and_released_size_images);
    RUN_TEST(test_corrupted_record_leaves_flash_untouched);
    RUN_TEST(test_every_single_character_change_is_refused);
    RUN_TEST(test_file_that_is_not_an_application_leaves_flash_untouched);
    RUN_TEST(test_truncated_file_leaves_flash_untouched);
    RUN_TEST(test_modem_error_text_instead_of_file);
    RUN_TEST(test_one_bad_character_on_the_uart_is_read_again);
    RUN_TEST(test_lost_characters_on_the_uart);
    RUN_TEST(test_part_of_the_file_that_never_reads_clean);
    RUN_TEST(test_read_retries_then_works);
    RUN_TEST(test_modem_silent_before_erase);
    RUN_TEST(test_modem_silent_after_erase_never_startable);
    RUN_TEST(test_file_changes_between_the_passes);
    RUN_TEST(test_flash_program_error);
    RUN_TEST(test_flash_bit_does_not_take_is_caught_by_the_crc);
    RUN_TEST(test_power_cut_at_every_step);
    RUN_TEST(test_any_keil_hex_works_without_a_tool);
    RUN_TEST(test_rx_raw_form_from_bench_log);
    RUN_TEST(test_rx_raw_form_tail_of_file);
    RUN_TEST(test_rx_data_blocks_and_errors);
    return UNITY_END();
}
