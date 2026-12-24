/* eCook3 host simulation core: memory map, flash, virtual time, HAL and board stubs. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#define _GNU_SOURCE
#include <string.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <signal.h>
#include "ht32.h"
#include "sim.h"
#include "../../project/IAP/iap_update.h"   /* the bootloader's file checker, for the bootloader model in sim_boot() */

#define PRIV_ADDR 0x51000000u
typedef struct { ucontext_t test, fw; uint8_t *fw_stack; uint8_t *snap; size_t snap_len; int have_snap; int in_fw; } sim_priv_t;
#define P ((sim_priv_t *)PRIV_ADDR)
#define FW_STACK_SIZE (512 * 1024)

extern char __data_start[], _end[];
extern int fw_main(void);
void UART0_IRQHandler(void);
void USART1_IRQHandler(void);
void BFTM0_IRQHandler(void);
void BFTM1_IRQHandler(void);
void GPTM0_IRQHandler(void);
void GPTM0_ProcessEvents(void);

SysTick_Type sim_systick_reg;
SCB_Type sim_scb;
__IO uint32_t SystemCoreClock = 48000000;

/* ------------------------------------------------------------------ memory map */
static void *map_fixed(uint32_t addr, size_t len, int fill) {
    void *p = mmap((void *)(uintptr_t)addr, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) { perror("mmap (needs vm.mmap_min_addr=0 for the flash at address 0)"); exit(2); }
    memset(p, fill, len);
    return p;
}

/* A wild pointer in the firmware (for example an out-of-range table index) is a HardFault or a
 * garbage read on the MCU. On the host it is SIGSEGV: count it as a HardFault and reset the MCU. */
static void on_segv(int sig) {
    (void)sig;
    S->hardfaults++;
    snprintf(S->fault_reason, 80, "HardFault: firmware read/wrote an invalid address");
    sim_system_reset();
    _exit(3);                                     /* fault outside the firmware: simulator bug */
}

void sim_init(void) {
    static uint8_t altstack[65536];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack, .ss_flags = 0 };
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_segv; sa.sa_flags = SA_ONSTACK | SA_NODEFER;
    sigaltstack(&ss, NULL); sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    map_fixed(SIM_STATE_ADDR, sizeof(sim_state_t) + 4096, 0);
    map_fixed(PRIV_ADDR, sizeof(sim_priv_t) + 4096, 0);
    map_fixed(0x00000000u, 0x20000, 0xFF);        /* internal flash, 128 KB */
    map_fixed(0x20000000u, 0x1000, 0);            /* first SRAM page: BOOT_MODE words */
    map_fixed(0x40000000u, 0x100000, 0);          /* peripheral registers (plain memory) */
    S->pubs = calloc(SIM_MAX_PUB, sizeof(sim_pub_t));
    S->log = calloc(1, SIM_LOG_SIZE);
    P->fw_stack = malloc(FW_STACK_SIZE);
    S->ob_protect = 1;
    S->flash_ops_until_powercut = -1;
    S->nvic_uart0 = 1; S->nvic_usart1 = 1;
}

/* ------------------------------------------------------------------ flash */
FLASH_State FLASH_ErasePage(u32 PageAddress) {
    u32 page = PageAddress & ~1023u;
    S->erase_ops++;
    if (S->flash_ops_until_powercut == 0) { S->power_cuts++; snprintf(S->fault_reason, 80, "power cut before erase 0x%05X", page); sim_power_cycle(); }
    if (S->flash_ops_until_powercut > 0) S->flash_ops_until_powercut--;
    if (page >= 0x1FC00u) {                       /* option-byte page */
        S->opt_page_erases++;
        if (S->ob_protect) {
            S->hardfaults++;
            snprintf(S->fault_reason, 80, "HardFault: erase of option-byte page 0x%05X", page);
            sim_system_reset();
        }
    }
    if (page < 0x20000u) { memset((void *)(uintptr_t)page, 0xFF, 1024); S->page_erases[page / 1024]++; }
    return FLASH_COMPLETE;
}

FLASH_State FLASH_ProgramWordData(u32 Address, u32 Data) {
    u32 *p = (u32 *)(uintptr_t)Address;
    S->program_ops++; if (Address < 0x20000u) S->page_programs[Address / 1024]++;
    if (S->flash_ops_until_powercut == 0) { S->power_cuts++; snprintf(S->fault_reason, 80, "power cut before program 0x%05X", Address); sim_power_cycle(); }
    if (S->flash_ops_until_powercut > 0) S->flash_ops_until_powercut--;
    if (Address >= 0x20000u) return FLASH_COMPLETE;
    if (Address >= 0x1FC00u) S->opt_page_writes++;
    if (~(*p) & Data) { S->nor_violations++; if (Address >= 0x19000u) S->nor_violations_store++; }        /* NOR flash cannot set a bit back to 1 */
    *p = *p & Data;
    if (Address >= 0x19000u && Address < 0x1FF00u && ((Address - 0x19000u) % 20u) == 0u && Data != 0u) {
        u8 pan = (u8)Data;                        /* word 0 of a session slot: pan + low 24 bits of onT */
        if ((pan == 'L' || pan == 'R') && S->n_appended < 6000) {
            u32 on = (Data >> 8) | ((*(u32 *)(uintptr_t)(Address + 4) & 0xFFu) << 24);
            if ((*(u32 *)(uintptr_t)(Address + 4)) == 0xFFFFFFFFu) on = (Data >> 8) | 0x6B000000u;   /* 1.1.3.1 writes word 0 first */
            S->appended[S->n_appended++] = on;
        }
    }
    return FLASH_COMPLETE;
}
uint32_t sim_flash_word(uint32_t addr) { return *(u32 *)(uintptr_t)addr; }

/* ------------------------------------------------------------------ interrupts / pump */
static void pump(void) {
    int guard = 0;
    if (S->in_pump || S->primask) return;
    S->in_pump = 1;
    while (S->nvic_usart1 && S->usart1_txirq && !S->usart1_stall && guard++ < 100000) {
        HT_USART1->SR = USART_FLAG_TXC;
        USART1_IRQHandler();
    }
    HT_USART1->SR = 0;
    guard = 0;
    while (S->nvic_uart0 && (S->uart0_txirq || S->wire_rd != S->wire_wr) && guard++ < 200000) {
        HT_UART0->SR = (S->uart0_txirq ? USART_FLAG_TXC : 0) | ((S->wire_rd != S->wire_wr) ? USART_FLAG_RXDR : 0);
        UART0_IRQHandler();
    }
    HT_UART0->SR = 0;
    S->in_pump = 0;
}
void sim_irq_global(int enable) { S->primask = !enable; if (enable) pump(); }
uint32_t sim_get_primask(void) { return (uint32_t)S->primask; }
void sim_set_primask(uint32_t v) { S->primask = (int)(v & 1); if (!S->primask) pump(); }
void sim_nvic_enable(int irqn, int enable) {
    if (irqn == UART0_IRQn) S->nvic_uart0 = enable;
    if (irqn == USART1_IRQn) S->nvic_usart1 = enable;
    if (enable) pump();
}

/* ------------------------------------------------------------------ virtual time */
static void advance_ms(uint32_t n) {
    while (n--) {
        S->now_ms++;
        BFTM0_IRQHandler();
        GPTM0_IRQHandler();
        if (S->now_ms % 1000 == 0) BFTM1_IRQHandler();
        modem_tick();
        pump();
    }
}
void sim_nop(void) { advance_ms(1); }
void sim_wfi(void) { advance_ms(1); }
SysTick_Type *sim_systick_ptr(void) {
    /* Each register access looks like a quarter period went by, so Systick_Delay_us() terminates. */
    u32 step = (sim_systick_reg.LOAD + 1) / 4;
    if (step == 0) { sim_systick_reg.LOAD = 47999; step = 12000; }
    sim_systick_reg.VAL = (sim_systick_reg.VAL >= step) ? (sim_systick_reg.VAL - step) : (sim_systick_reg.VAL + sim_systick_reg.LOAD + 1 - step);
    return &sim_systick_reg;
}

int sim_in_fw(void) { return P->in_fw; }   /* used by sim_mon.c: count only firmware allocations */
/* harness allocations made while the firmware runs (modem file store) are not firmware heap */
void *sim_harness_malloc(size_t n) { int f = P->in_fw; P->in_fw = 0; void *p = malloc(n); P->in_fw = f; return p; }
static void yield_to_test(void) { P->in_fw = 0; swapcontext(&P->fw, &P->test); P->in_fw = 1; }

/* Every wait loop in the firmware calls GPTM0_ProcessEvents(); the build renames those calls:
 * main.c -> sim_GPTM0_PE_main (one virtual ms per main-loop pass), other files -> sim_GPTM0_PE_wait. */
static uintptr_t last_main_ra;
/* runtime monitor: longest stretch of virtual time without a new main-loop pass (blocking waits) */
void sim_GPTM0_PE_main(void) {
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    if (ra <= last_main_ra || last_main_ra == 0) {     /* first call of a new main-loop pass */
        if (S->mon_last_main_ms && S->now_ms >= S->mon_last_main_ms && S->now_ms - S->mon_last_main_ms > S->mon_max_stall_ms) S->mon_max_stall_ms = S->now_ms - S->mon_last_main_ms;
        S->mon_last_main_ms = S->now_ms;
        advance_ms(1);
        if (S->post_pending) { S->post_pending = 0; S->post_fn(S->post_arg); }
    }
    last_main_ra = ra;
    GPTM0_ProcessEvents();
    if (S->now_ms >= S->run_until_ms) yield_to_test();
}
void sim_GPTM0_PE_wait(void) {
    advance_ms(1);
    GPTM0_ProcessEvents();
    if (S->now_ms >= S->run_until_ms) yield_to_test();
}

/* ------------------------------------------------------------------ reset / boot */
void sim_system_reset(void) {
    S->resets++;
    S->mon_live = 0; S->mon_last_main_ms = 0;      /* MCU RAM is gone; the boot is not a main-loop stall */
    S->fw_alive = 0;
    S->primask = 0; S->in_pump = 0; S->uart0_txirq = 0; S->usart1_txirq = 0; S->nvic_uart0 = 1; S->nvic_usart1 = 1;
    if (P->in_fw) { P->in_fw = 0; setcontext(&P->test); }   /* the dead firmware context is never resumed */
}
void sim_power_cycle(void) {
    memset((void *)0x20000000u, 0, 0x1000);       /* SRAM lost: BOOT_MODE and IAP words */
    S->flash_ops_until_powercut = -1;
    sim_system_reset();
}
static void fw_entry(void) { fw_main(); }

void sim_boot(void) {
    size_t len = (size_t)(_end - __data_start);
    if (!P->have_snap) { P->snap = malloc(len); memcpy(P->snap, __data_start, len); P->snap_len = len; P->have_snap = 1; }
    else memcpy(__data_start, P->snap, P->snap_len);   /* .data/.bss as after a real reset */
    memset((void *)0x40000000u, 0, 0x100000);
    if (*(u32 *)0x20000000u == 0x55AAFAF5u) {      /* application asked for the bootloader */
        sim_file_t *f = modem_file("eCook3_OTA_TEST1.hex");
        int live = 0;
        for (u32 a = 0x19000u; a + 20 <= 0x1FF00u; a += 20) { u8 pan = *(u8 *)(uintptr_t)a; if (*(u32 *)(uintptr_t)a != 0xFFFFFFFFu && (pan == 'L' || pan == 'R' || pan == 'A')) live++; }
        S->iap_entries++; S->iap_entry_sessions = live; S->iap_entry_ms = S->now_ms;
        /* 1.1.4 bootloader (project/IAP/iap_update.h, its flow is covered by qa/c_unit/test_iap_update.c): it
         * reads the whole file through its checker first and erases only when the file checks. */
        S->iap_file_complete = 0;
        if (f) { hx_t h; hx_init(&h); for (uint32_t i = 0; i < f->len; i++) (void)hx_feed(&h, f->data[i]); S->iap_file_complete = (h.st == HX_DONE); }
        if (!S->iap_no_erase && S->iap_file_complete) {
            memset((void *)0x3000u, 0xFF, 0x1FC00u - 0x3000u);   /* IAP erases IAP_APFLASH_START..IAP_APFLASH_END */
        }
        *(u32 *)0x20000000u = 0x55AAFAF0u;                   /* carry on with the application for the test */
    }
    S->primask = 0; S->in_pump = 0; S->uart0_txirq = 0; S->usart1_txirq = 0; S->nvic_uart0 = 1; S->nvic_usart1 = 1;
    S->last_main_line = 0; S->post_pending = 0;
    getcontext(&P->fw);
    P->fw.uc_stack.ss_sp = P->fw_stack; P->fw.uc_stack.ss_size = FW_STACK_SIZE; P->fw.uc_link = NULL;
    makecontext(&P->fw, fw_entry, 0);
    S->fw_alive = 1;
}

void sim_run_ms(uint32_t ms) {
    volatile uint32_t until = S->now_ms + ms;
    getcontext(&P->test);                         /* sim_system_reset() lands here */
    while (S->now_ms < until) {
        if (!S->fw_alive) sim_boot();
        S->run_until_ms = until;
        P->in_fw = 1;
        swapcontext(&P->test, &P->fw);
        P->in_fw = 0;
    }
}
int sim_run_until(int (*cond)(void), uint32_t timeout_ms) {
    uint32_t end = S->now_ms + timeout_ms;
    while (S->now_ms < end) { if (cond()) return 1; sim_run_ms(20); }
    return cond();
}
void sim_post(void (*fn)(int), int arg) {
    S->post_fn = fn; S->post_arg = arg; S->post_pending = 1;
    for (int i = 0; i < 400 && S->post_pending; i++) sim_run_ms(5);
}

void sim_factory_new_device(uint32_t serial) {
    memset((void *)0, 0xFF, 0x20000);
    *(u32 *)0x2C00u = serial;
    memset((void *)0x20000000u, 0, 0x1000);
    S->iap_entries = 0; S->iap_entry_sessions = 0; S->bricked = 0; S->iap_file_complete = 0; S->iap_no_erase = 0;
    S->seg_text[0] = 0; S->seg_erb_ms = 0; S->seg_erb_shows = 0; S->anim_frames = S->anim_last_ms = S->anim_bk_gap_max_ms = 0; S->anim_rev = S->anim_fwd_in_bk = S->anim_rev_before_bk = 0;
    S->now_ms = 0; S->mon_last_main_ms = 0; S->fw_alive = 0; S->resets = 0; S->hardfaults = 0; S->power_cuts = 0; S->fault_reason[0] = 0;
    S->nor_violations = 0; S->nor_violations_store = 0; S->opt_page_erases = 0; S->opt_page_writes = 0; S->erase_ops = 0; S->program_ops = 0;
    memset(S->page_erases, 0, sizeof(S->page_erases)); memset(S->page_programs, 0, sizeof(S->page_programs)); S->flash_ops_until_powercut = -1;
    S->m_net_fault = 0; S->m_apn[0] = 0; S->m_connect_cmd[0] = 0; S->m_accq_cmd[0] = 0; S->m_cgdcont_cmds = S->m_cfun_cycles = S->m_netopen_cmds = 0;
    S->mains_on = 1; S->plates = 1; S->pb_err[0] = S->pb_err[1] = 8; S->vg = 230; S->ag = 4.0f;
    S->pb2_present = 0; S->chg_pin = 1; S->bat_adc = 2150; S->bat_mv = 3300; S->vdda_mv = 3300; S->rst_flags = 0;
    S->err_shown = -1; S->buzz_count = 0; S->sleep_calls = 0;
    S->npub = 0; S->log_len = 0; S->log[0] = 0; S->n_appended = 0; S->salt = 0; S->usart1_stall = 0;
    modem_reset_defaults();
}
void sim_mains(int on) { S->mains_on = on; }
void sim_set_pb_error(int plate, int code) { S->pb_err[plate & 1] = code; }

/* ------------------------------------------------------------------ log capture */
static void log_append(const char *s, size_t n) {
    if (S->log_len + n + 1 >= SIM_LOG_SIZE) { memmove(S->log, S->log + SIM_LOG_SIZE / 2, S->log_len - SIM_LOG_SIZE / 2); S->log_len -= SIM_LOG_SIZE / 2; }
    memcpy(S->log + S->log_len, s, n); S->log_len += n; S->log[S->log_len] = 0;
    if (S->echo_log) fwrite(s, 1, n, stdout);
}
int sim_printf(const char *fmt, ...) {
    char b[1024]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    if (n > 0) log_append(b, (size_t)(n < (int)sizeof b ? n : (int)sizeof b - 1));
    return n;
}
int sim_log_has(const char *needle) { return strstr(S->log, needle) != NULL; }
void sim_log_clear(void) { S->log_len = 0; S->log[0] = 0; }

/* ------------------------------------------------------------------ USART HAL */
void USART_IntConfig(HT_USART_TypeDef *USARTx, u32 USART_INT_x, ControlStatus NewState) {
    if (!(USART_INT_x & USART_INT_TXC)) return;
    if (USARTx == HT_UART0) S->uart0_txirq = (NewState == ENABLE);
    if (USARTx == HT_USART1) S->usart1_txirq = (NewState == ENABLE);
    if (NewState == ENABLE) pump();
}
void USART_SendData(HT_USART_TypeDef *USARTx, u16 Data) {
    if (USARTx == HT_UART0) modem_rx_byte((uint8_t)Data);
    else { char c = (char)Data; log_append(&c, 1); }
}
u16 USART_ReceiveData(HT_USART_TypeDef *USARTx) {
    if (USARTx == HT_UART0 && S->wire_rd != S->wire_wr) { u8 b = S->wire[S->wire_rd]; S->wire_rd = (S->wire_rd + 1) % SIM_WIRE_SIZE; return b; }
    return 0;
}
FlagStatus USART_GetFlagStatus(HT_USART_TypeDef *USARTx, u32 USART_FLAG_x) {
    if (USARTx == HT_UART0 && (USART_FLAG_x & USART_FLAG_RXDR)) return (S->wire_rd != S->wire_wr) ? SET : RESET;
    if (USART_FLAG_x & (USART_FLAG_TXDE | USART_FLAG_TXC)) return SET;
    return RESET;
}
u8 USART_GetFIFOStatus(HT_USART_TypeDef *USARTx, u32 d) { (void)USARTx; (void)d; return 0; }
void wire_puts(const char *s) {
    while (*s) { S->wire[S->wire_wr] = (uint8_t)*s++; S->wire_wr = (S->wire_wr + 1) % SIM_WIRE_SIZE; }
}

/* ------------------------------------------------------------------ GPIO / board */
FlagStatus GPIO_ReadInBit(HT_GPIO_TypeDef *port, u16 pin) {
    if ((port == HT_GPIOC && (pin == GPIO_PIN_8 || pin == GPIO_PIN_9)) ||
        (port == HT_GPIOB && (pin == GPIO_PIN_7 || pin == GPIO_PIN_8)))
        return S->mains_on ? RESET : SET;                    /* I2C lines idle high when the power board is off */
    if (port == HT_GPIOB && pin == GPIO_PIN_6) return S->m_powered ? RESET : SET;   /* GSM STATUS, active low */
    if (port == HT_GPIOB && pin == GPIO_PIN_2) return (!S->pb2_present || S->mains_on) ? SET : RESET;  /* 5V detect; legacy boards float high */
    if (port == HT_GPIOD && pin == GPIO_PIN_0) return S->chg_pin ? SET : RESET;
    return RESET;
}
FlagStatus GPIO_ReadOutBit(HT_GPIO_TypeDef *port, u16 pin) { (void)port; (void)pin; return RESET; }
void GPIO_SetOutBits(HT_GPIO_TypeDef *port, u16 pin) {
    if (port == HT_GPIOB && (pin & GPIO_PIN_3)) { S->pb3_high = 1; S->pb3_set_ms = S->now_ms; }
}
void GPIO_ClearOutBits(HT_GPIO_TypeDef *port, u16 pin) {
    if (port == HT_GPIOB && (pin & GPIO_PIN_3) && S->pb3_high) {
        uint32_t dur = S->now_ms - S->pb3_set_ms;
        S->pb3_high = 0;
        if (!S->m_powered) { S->m_powered = 1; S->m_mqtt_started = 0; S->m_connected = 0; S->m_power_ons++; }
        else if (dur >= 2000) { S->m_powered = 0; S->m_connected = 0; S->m_mqtt_started = 0; S->m_power_offs++; S->m_power_off_ms = S->now_ms; }
    }
}

u16 CRC_16(u16 seed_, u8 *buffer, u32 length) {
    u16 crc = seed_;
    while (length--) { crc ^= (u16)(*buffer++) << 8; for (int i = 0; i < 8; i++) crc = (crc & 0x8000) ? (u16)((crc << 1) ^ 0x1021) : (u16)(crc << 1); }
    return crc;
}
u32 seed = 0xFFFF;

/* power board on I2C: the MCU is the slave, the board pushes a 16-byte status frame */
volatile u16 Enter_Sleep_Mode_IIC0_Cnt, Enter_Sleep_Mode_IIC1_Cnt;
volatile uint8_t i2c0_master_connected, i2c1_master_connected;
bool i2c0_master_off, i2c1_master_off;
volatile bool g_i2c_deep_sleep_active;
static void pb_frame(uint8_t *b, int plate) {
    u16 raw_a = (u16)(S->ag * 256.0f), crc; u8 sum = 0;
    memset(b, 0, 16);
    b[0] = 7; b[1] = (S->plates == 1) ? 3 : (plate == 0 ? 1 : 2); b[2] = (u8)S->pb_err[plate];
    b[3] = (u8)(S->vg >> 8); b[4] = (u8)S->vg; b[5] = (u8)raw_a; b[13] = (u8)(raw_a >> 8);
    crc = CRC_16((u16)seed, b, 11); b[11] = (u8)(crc >> 8); b[12] = (u8)crc;
    for (int i = 0; i < 15; i++) sum += b[i];
    b[15] = sum;
}
void i2cSlaveReceive(uint8_t *buffer, uint8_t readLen) {
    (void)readLen;
    i2c0_master_connected = (uint8_t)S->mains_on;
    if (S->mains_on) { pb_frame(buffer, 0); Enter_Sleep_Mode_IIC0_Cnt = 0; }
}
void i2c_1_SlaveReceive(uint8_t *buffer, uint8_t readLen) {
    (void)readLen;
    i2c1_master_connected = (uint8_t)(S->mains_on && S->plates == 2);
    if (S->mains_on && S->plates == 2) { pb_frame(buffer, 1); Enter_Sleep_Mode_IIC1_Cnt = 0; }
}
void i2c0_status(void) { i2c0_master_off = S->mains_on ? FALSE : TRUE; }
void i2c1_status(void) { i2c1_master_off = (S->mains_on && S->plates == 2) ? FALSE : TRUE; }

/* touch / display / buzzer / battery */
volatile u8 Key_L_Pan_3s_Value, Key_R_Pan_10s_Value, Key_R_Pan_10s_Finish, Start_Caculate_Time_Flag;
volatile u16 Start_Caculate_Time;
u8 touchkey = 19, scanKey = 19;
int currentFrame; uint32_t lastUpdateTime; bool loadingAnimReverse;
int sim_anim_reverse(void) { return loadingAnimReverse ? 1 : 0; }
volatile float gBatVoltage;
extern vu32 gBATVoltageLevel;
extern volatile bool gBATV_SingleEOC;
u16 Key_Task(void) { return 0; }
u8 RTC_GetFlagStatus(void) { return 0; }
void writeErrCodeToSevenSeg(uint8_t errCode) { if (S->err_shown != (int)errCode) { S->err_shown = errCode; S->err_shown_ms = S->now_ms; } }
void writePowerLevel(uint8_t lp, uint8_t rp) { (void)lp; (void)rp; S->err_shown = -1; }
void writeSevenSegAscii(char *t) {
    if (strncmp(S->seg_text, t, 7)) {
        if (!strcmp(t, "Er-b")) { S->seg_erb_shows++; if (!S->seg_erb_ms) S->seg_erb_ms = S->now_ms; }
        snprintf(S->seg_text, sizeof S->seg_text, "%s", t);
    }
}
void runLoadingAnimationNonBlocking(void) {
    if (S->now_ms - S->anim_last_ms < 150u) return;
    if (S->m_cftranrx_cmds > 0) {               /* backup started: how long did the display stand still? */
        uint32_t from = (S->anim_last_ms > S->m_cftranrx_ms) ? S->anim_last_ms : S->m_cftranrx_ms;
        if (S->now_ms - from > S->anim_bk_gap_max_ms) S->anim_bk_gap_max_ms = S->now_ms - from;
    }
    S->anim_frames++; S->anim_last_ms = S->now_ms;
    if (loadingAnimReverse) { S->anim_rev++; if (S->m_cftranrx_cmds == 0) S->anim_rev_before_bk++; }
    else if (S->m_cftranrx_cmds > 0) S->anim_fwd_in_bk++;
}
void buzz(uint32_t mS) { (void)mS; S->buzz_count++; S->last_buzz_ms = S->now_ms; }
void DeepSleepMode_Configuration(void) { S->sleep_calls++; gBATVoltageLevel = S->bat_adc; gBATV_SingleEOC = TRUE; }

