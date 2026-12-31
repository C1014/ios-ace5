/* The doze: the display dark and nothing heard (doze.c) */
#ifndef HAKIOS_BOARD_DOZE_H
#define HAKIOS_BOARD_DOZE_H

#include <stdbool.h>
#include <stdint.h>

void hakios_doze_display(bool dark);
void hakios_doze_heard(void);
bool hakios_dozing(void);
void hakios_doze_sleep(uint32_t ms);    /* MS, or to the next moment all of them share while the phone dozes */
uint32_t hakios_doze_wait_us(uint32_t us);      /* the same for who waits by itself: how long */
uint32_t hakios_doze_mhz(void);         /* the governed cores' most, while it does; 0: no limit */

#endif
