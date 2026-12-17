"""Fixture firmware and helpers for the ecook3qa agent tests (own module name so it cannot clash with qa/tests/conftest.py)."""
import subprocess
from pathlib import Path

QA = Path(__file__).resolve().parent.parent.parent

FSM_H = """
typedef enum { STATE_ONOFF, STATE_IDLE, STATE_COOKING, STATE_ERROR, STATE_DEAD } State;
typedef enum { EVENT_K0, EVENT_K1, EVENT_ONOFF_KEY, EVENT_READ_ERROR, EVENT_INVALID } Event;
"""

FSM_C = """
#include "FSM.h"
volatile State currentState = STATE_ONOFF;
void enterState(State s) { currentState = s; }
static void goCook(void) { enterState(STATE_COOKING); }
void stateOnOffHandler(Event e) {
    switch (e) {
        case EVENT_ONOFF_KEY: enterState(STATE_IDLE); break;
        case EVENT_READ_ERROR: enterState(STATE_ERROR); break;
        default: break;
    }
}
void stateIdleHandler(Event e) {
    switch (e) {
        case EVENT_K0:
        case EVENT_K1: goCook(); break;
        case EVENT_ONOFF_KEY: enterState(STATE_ONOFF); break;
    }
}
void stateCookingHandler(Event e) {
    switch (e) {
        case EVENT_K1: break;
    }
}
void handleEvent(Event event) {
    switch (currentState) {
        case STATE_ONOFF: stateOnOffHandler(event); break;
        case STATE_IDLE: stateIdleHandler(event); break;
        case STATE_COOKING: stateCookingHandler(event); break;
        default: break;
    }
}
Event getEventFromInput(unsigned char k) { switch (k) { case 0: return EVENT_K0; case 3: return EVENT_READ_ERROR; default: return EVENT_INVALID; } }
void shutoff(void) { if (1) enterState(STATE_ONOFF); }
"""

TOUCH_H = """
#define KEY00_EN 1
#define KEY01_EN 0
#define KEY02_EN 1
"""

BAD_C = """
#include <stdio.h>
unsigned char I2C_Tx_Data[8], I2C1_Tx_Data[8], I2C1_Rx_Data[16];
int counter;                      /* written in an ISR, not volatile */
extern void WDT_Restart(void);
void BFTM0_IRQHandler(void) { counter++; WDT_Restart(); }
void useCounter(void) { if (counter) counter = 0; }
void waitTx(void) { while (USART_GetFlagStatus(1, 2) == 0) { } }
void apply(int keep_alive_changed, int persistent_flag_changed) { if (!keep_alive_changed || !persistent_flag_changed) { return; } }
void start(void) { I2C1_Tx_Data[0] = 1; I2C1_Tx_Data[1] = 5; I2C1_Tx_Data[3] = 1; }
void start2(void) { I2C1_Tx_Data[0] = 1; I2C1_Tx_Data[3] = 2; }
void stop(void) { I2C1_Tx_Data[0] = 3; I2C1_Tx_Data[1] = 0; I2C1_Rx_Data[0] = 2; }
void boot(void) { Emulated_EEPROM_Write_Serial_ID(298851081); }
void erase(void) { FLASH_ErasePage(0x19000); }
void fmt(char *b, const char *s) { sprintf(b, "%s", s); }
unsigned short CRC_16(unsigned short, unsigned char *, int);
extern volatile int currentState;
void hack(void) { currentState = 2; }
"""

GOOD_C = """
volatile int flag;
void TIM_IRQHandler(void) { flag = 1; }
void wait(void) { unsigned t = 0; while (USART_GetFlagStatus(1, 2) == 0 && t++ < 1000) { } }
void apply(int a_changed, int b_changed) { if (!a_changed && !b_changed) return; }
void erase(void) { if (FLASH_ErasePage(0x19000) != 0) return; }
"""


def have_multilib() -> bool:
    try:
        p = subprocess.run(["gcc", "-m32", "-x", "c", "-", "-o", "/dev/null"], input="int main(){return 0;}", text=True, capture_output=True)
        return p.returncode == 0
    except OSError:
        return False
