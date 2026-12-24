// covers: RISK-13
// kind: unit
// extract: project/IAP/main.c GPIO_Configuration
//
// Runs the REAL GPIO_Configuration() of the bootloader (project/IAP/main.c, copied verbatim at build time, see
// fwqa/testing/extract_c.py) against recording stubs of the HT32 GPIO driver. Bench 2026-12-24: the bootloader
// never enabled the input function of PB6 (modem STATUS). With it off the pin always reads 0 ("modem on", HT32
// user manual, PxINER), so after a power cut the modem was never switched on and the board stayed on "----".
#include "unity_lite.h"

typedef enum { DISABLE = 0, ENABLE = 1 } ControlStatus;
typedef enum { GPIO_PR_UP = 0, GPIO_PR_DOWN, GPIO_PR_DISABLE } GPIO_PR_Enum;
typedef enum { GPIO_DIR_IN = 0, GPIO_DIR_OUT } GPIO_DIR_Enum;
typedef struct { uint32_t DIRCR, INER, PUR, PDR; } HT_GPIO_TypeDef;
static HT_GPIO_TypeDef gpio_b;
#define HT_GPIOB (&gpio_b)
#define GPIO_PB 1
#define GPIO_PIN_3  (1u << 3)
#define GPIO_PIN_6  (1u << 6)
#define AFIO_PIN_3  (1u << 3)
#define AFIO_PIN_6  (1u << 6)
#define AFIO_PIN_9  (1u << 9)
#define AFIO_PIN_12 (1u << 12)
#define AFIO_FUN_GPIO 1u
#define AFIO_FUN_USART_UART 6u
static uint32_t afio_mode_b[16];
static void AFIO_GPxConfig(uint32_t port, uint32_t pins, uint32_t mode) {
    int i; if (port != GPIO_PB) return;
    for (i = 0; i < 16; i++) if (pins & (1u << i)) afio_mode_b[i] = mode;
}
static void GPIO_DirectionConfig(HT_GPIO_TypeDef *g, uint32_t pins, GPIO_DIR_Enum d) { if (d == GPIO_DIR_OUT) g->DIRCR |= pins; else g->DIRCR &= ~pins; }
static void GPIO_InputConfig(HT_GPIO_TypeDef *g, uint32_t pins, ControlStatus c) { if (c != DISABLE) g->INER |= pins; else g->INER &= ~pins; }
static void GPIO_PullResistorConfig(HT_GPIO_TypeDef *g, uint32_t pins, GPIO_PR_Enum pr) {
    g->PUR &= ~pins; g->PDR &= ~pins;
    if (pr == GPIO_PR_UP) g->PUR |= pins; else if (pr == GPIO_PR_DOWN) g->PDR |= pins;
}

#include "extracted_main.h"

static void test_modem_status_pin_can_be_read(void) {
    memset(&gpio_b, 0, sizeof gpio_b);               /* PBINER reset value 0x0000_0000 */
    memset(afio_mode_b, 0, sizeof afio_mode_b);
    GPIO_Configuration();
    TEST_ASSERT_TRUE_MESSAGE(gpio_b.INER & GPIO_PIN_6, "PB6 (modem STATUS) input function not enabled: it always reads 0 = modem on");
    TEST_ASSERT_TRUE(!(gpio_b.DIRCR & GPIO_PIN_6));
    TEST_ASSERT_TRUE(gpio_b.PUR & GPIO_PIN_6);
    TEST_ASSERT_EQUAL_INT(AFIO_FUN_GPIO, afio_mode_b[6]);
}
static void test_pwrkey_pin_is_an_output(void) {
    memset(&gpio_b, 0, sizeof gpio_b);
    memset(afio_mode_b, 0, sizeof afio_mode_b);
    GPIO_Configuration();
    TEST_ASSERT_TRUE(gpio_b.DIRCR & GPIO_PIN_3);
    TEST_ASSERT_EQUAL_INT(AFIO_FUN_GPIO, afio_mode_b[3]);
}
static void test_uart_pins_kept(void) {
    memset(afio_mode_b, 0, sizeof afio_mode_b);
    GPIO_Configuration();
    TEST_ASSERT_EQUAL_INT(AFIO_FUN_USART_UART, afio_mode_b[9]);
    TEST_ASSERT_EQUAL_INT(AFIO_FUN_USART_UART, afio_mode_b[12]);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_modem_status_pin_can_be_read);
    RUN_TEST(test_pwrkey_pin_is_an_output);
    RUN_TEST(test_uart_pins_kept);
    return UNITY_END();
}
