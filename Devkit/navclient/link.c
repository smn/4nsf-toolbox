/*
 * link.c: watch the data link and write its changes to the log. The device
 * reaches the internet over a dial-up (RAS) connection through the phone
 * that Navigon dials; this thread only observes: which RAS connections
 * exist, their state, and the IP addresses the device has.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"
#include <ras.h>
#include <raserror.h>

/* coredll exports these without the W suffix the headers expect, so look them up */
typedef DWORD (WINAPI *enum_fn)(RASCONN *, DWORD *, DWORD *);
typedef DWORD (WINAPI *status_fn)(HRASCONN, RASCONNSTATUS *);

static DWORD WINAPI watcher(LPVOID arg)
{
    char last[400] = "";
    HMODULE core = GetModuleHandleW(L"coredll.dll");
    enum_fn ras_enum = (enum_fn) GetProcAddressW(core, L"RasEnumConnections");
    status_fn ras_status = (status_fn) GetProcAddressW(core, L"RasGetConnectStatus");
    (void) arg;
    if (!ras_enum || !ras_status) nlog("link: no RAS functions in coredll (%p %p)", ras_enum, ras_status);
    for (;;) {
        char now[400] = "", host[64] = "";
        RASCONN rc[4];
        DWORD size = sizeof rc, count = 0, err;
        int o = 0;
        memset(rc, 0, sizeof rc);
        rc[0].dwSize = sizeof rc[0];
        err = ras_enum && ras_status ? ras_enum(rc, &size, &count) : 0;
        if (!ras_enum || !ras_status) {}
        else if (err) o += snprintf(now + o, sizeof now - o, "ras: enum error %lu; ", err);
        else if (!count) o += snprintf(now + o, sizeof now - o, "ras: no connection; ");
        for (DWORD i = 0; ras_status && !err && i < count && i < 4; i++) {
            RASCONNSTATUS st;
            memset(&st, 0, sizeof st);
            st.dwSize = sizeof st;
            err = ras_status(rc[i].hrasconn, &st);
            o += snprintf(now + o, sizeof now - o, "ras: '%ls' state %d%s error %lu device '%ls'; ", rc[i].szEntryName,
                          (int) st.rasconnstate, st.rasconnstate == RASCS_Connected ? " (connected)" : "",
                          err ? err : st.dwError, st.szDeviceName);
            err = 0;
        }
        if (gethostname(host, sizeof host) == 0) {
            struct hostent *he = gethostbyname(host);
            o += snprintf(now + o, sizeof now - o, "addresses:");
            for (int i = 0; he && he->h_addr_list[i] && i < 6 && o < (int) sizeof now - 20; i++) {
                struct in_addr a;
                memcpy(&a, he->h_addr_list[i], 4);
                o += snprintf(now + o, sizeof now - o, " %s", inet_ntoa(a));
            }
        }
        if (strcmp(now, last)) { nlog("link: %s", now); strcpy(last, now); }
        Sleep(2000);
    }
    return 0;
}

void link_init(void)
{
    CloseHandle(CreateThread(NULL, 0, watcher, NULL, 0, NULL));
}
