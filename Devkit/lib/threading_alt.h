/* threading_alt.h: mbedTLS mutex type for Windows CE (MBEDTLS_THREADING_ALT).
 * The functions are in mbedtls_ce.c and installed by mbedtls_ce_init(). */
#ifndef THREADING_ALT_H
#define THREADING_ALT_H
#include <windows.h>
typedef struct { CRITICAL_SECTION cs; int ready; } mbedtls_threading_mutex_t;
#endif
