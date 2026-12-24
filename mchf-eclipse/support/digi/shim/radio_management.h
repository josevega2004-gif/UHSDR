/* Host stand-in: the pieces of the radio manager the benches' modules call.  The real header is
 * not host-clean (it pulls the board header, which pulls the MCU headers), so the benches name the
 * handful of declarations they exercise and the bench .c files stand in for the definitions. */
#ifndef DIGI_BENCH_RADIO_MANAGEMENT_H
#define DIGI_BENCH_RADIO_MANAGEMENT_H
void RadioManagement_Request_TxOff(void);
void RadioManagement_SetDemodMode(uint8_t new_mode);
#endif
