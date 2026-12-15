#ifndef __CLI_H
#define __CLI_H

#include "ht32.h"
int cli(HT_USART_TypeDef *thisUsart);
void my_fprintf(HT_USART_TypeDef *thisUsart, const char *format, ...);

extern bool isGSMbridge;

/* 1.1.4 debug mode: RAM only, off after every MCU reset. CLI "dbg -1" on, "dbg -0" off (factory mode).
 * Log lines use DLOG / DLOGW / DLOGE from dbg_log.h. */
extern bool g_debug_mode;
void debugModeSet(bool enable);
const char *connStateName(int c);
const char *fsmStateName(int s);

#endif
