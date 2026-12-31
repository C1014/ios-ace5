/*
 * /dev/hakios-ir: the phone's infrared LED (boot-arg ir=4, ir=3 without light; bsd/dev/board/ir_blaster.c). One write is one sending and returns when it is out.
 */
#ifndef _SYS_BOARD_IR_H_
#define _SYS_BOARD_IR_H_

#include <stdint.h>

#define HAKIOS_IR_MAGIC         0x72694b48u     /* "HKir" */
#define HAKIOS_IR_TIMES         1024

struct hakios_ir_send {
	uint32_t        magic;
	uint32_t        carrier;                /* Hz, 30000 to 60000 */
	uint32_t        count;                  /* of times; the write is no longer than they are */
	uint32_t        times[HAKIOS_IR_TIMES]; /* us: on, off, on ... */
};

#endif /* _SYS_BOARD_IR_H_ */
