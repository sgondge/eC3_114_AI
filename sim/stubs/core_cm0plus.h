/* Host-simulation replacement for the CMSIS Cortex-M0+ core header.
 * Only what the eCook3 application sources use. Not for target builds. */
#ifndef SIM_CORE_CM0PLUS_H
#define SIM_CORE_CM0PLUS_H
#include <stdint.h>

#define __I   volatile const
#define __O   volatile
#define __IO  volatile
#define __IM  volatile const
#define __OM  volatile
#define __IOM volatile
#ifndef __INLINE
#define __INLINE inline
#endif
#ifndef __STATIC_INLINE
#define __STATIC_INLINE static inline
#endif
#ifndef __ASM
#define __ASM __asm
#endif
#ifndef __WEAK
#define __WEAK __attribute__((weak))
#endif

typedef struct { volatile uint32_t CTRL, LOAD, VAL, CALIB; } SysTick_Type;
typedef struct { volatile uint32_t CPUID, ICSR, VTOR, AIRCR, SCR, CCR; } SCB_Type;
SysTick_Type *sim_systick_ptr(void);
extern SysTick_Type sim_systick_reg;
extern SCB_Type sim_scb;
#define SysTick (sim_systick_ptr())
#define SCB     (&sim_scb)

void sim_nop(void);
void sim_wfi(void);
void sim_irq_global(int enable);
uint32_t sim_get_primask(void);
void sim_set_primask(uint32_t v);
void sim_nvic_enable(int irqn, int enable);
void sim_system_reset(void);

#define __NOP()              sim_nop()
#define __WFI()              sim_wfi()
#define __disable_irq()      sim_irq_global(0)
#define __enable_irq()       sim_irq_global(1)
#define __get_PRIMASK()      sim_get_primask()
#define __set_PRIMASK(v)     sim_set_primask(v)
#define NVIC_EnableIRQ(n)    sim_nvic_enable((int)(n), 1)
#define NVIC_DisableIRQ(n)   sim_nvic_enable((int)(n), 0)
#define NVIC_SetPriority(n, p) ((void)(n), (void)(p))
#define NVIC_ClearPendingIRQ(n) ((void)(n))
#define NVIC_SystemReset()   sim_system_reset()
static inline uint32_t SysTick_Config(uint32_t ticks) { sim_systick_reg.LOAD = ticks - 1; return 0; }
#endif
