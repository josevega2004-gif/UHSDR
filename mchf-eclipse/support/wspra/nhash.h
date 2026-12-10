/*
 * WSPR type 3 callsign hashing, see nhash.c for authorship and licence.
 */
#ifndef NHASH_H_
#define NHASH_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UHSDR: the reference signature takes an int* length, kept for bug compatibility */
uint32_t nhash_(const void* key, int* length0, uint32_t* initval0);

#ifdef __cplusplus
}
#endif

#endif
