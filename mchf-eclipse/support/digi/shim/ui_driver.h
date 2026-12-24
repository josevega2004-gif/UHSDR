/* Host stand-in for drivers/ui/ui_driver.h.
 * The RTTY modem asks for exactly two things from the UI layer: a character sink for decoded
 * text and ts.rtty_cwi. Both are captured/observable in modem_host.c. */
#ifndef DIGI_BENCH_UI_DRIVER_H
#define DIGI_BENCH_UI_DRIVER_H
#include <stdint.h>
#include "uhsdr_board.h"

// the real header declares the radio's state through uhsdr_board.h, whose shim stand-in owns
// TransceiverState; the RTTY modem only touches rtty_cwi of it, the CAT bench the rest
extern TransceiverState ts;

void UiDriver_TextMsgPutChar(char ch);
void UiDriver_UpdateDisplayAfterParamChange(void);
#endif
