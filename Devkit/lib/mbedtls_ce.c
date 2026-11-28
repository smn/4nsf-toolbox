/*
 * Platform glue for mbedTLS on Windows CE (see mbedtls_config_ce.h).
 *
 *  - entropy:  CeGenRandom (coredll, CE 5+; present on the device and the
 *              Compact 7 image, unlike the CryptoAPI import set)
 *  - gmtime_r: the CRT's gmtime (single-threaded use is fine for a client)
 *  - ms_time:  GetTickCount, only used for handshake/record timing
 *  - zeroize:  volatile memset; CeGCC's winnt.h has no SecureZeroMemory
 *
 * Link this with the mbedTLS objects; the mingw CRT already provides time(),
 * calloc/free, snprintf and friends.
 */
#include <windows.h>
#include <time.h>
#include <string.h>
#include "mbedtls/build_info.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/entropy.h"

BOOL CeGenRandom(DWORD dwLen, BYTE *pbBuffer);

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void) data;
    *olen = 0;
    if (!CeGenRandom((DWORD) len, output))
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = len;
    return 0;
}

struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf)
{
    time_t t = (time_t) *tt;
    struct tm *lt = gmtime(&t);
    if (lt == NULL)
        return NULL;
    memcpy(tm_buf, lt, sizeof(*tm_buf));
    return tm_buf;
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
    return (mbedtls_ms_time_t) GetTickCount();
}

void mbedtls_platform_zeroize(void *buf, size_t len)
{
    volatile unsigned char *p = (volatile unsigned char *) buf;
    while (len--)
        *p++ = 0;
}
