/*
 * link.c: write the device's IP addresses to the log whenever they change.
 * On the device the link is the phone's hotspot: the address is self-assigned
 * (169.254.x.x) until the phone hands one out (172.20.10.x from an iPhone),
 * so the log shows when the link came up and when it went away.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"

static DWORD WINAPI watcher(LPVOID arg)
{
    char last[200] = "";
    (void) arg;
    for (;;) {
        char now[200] = "none", host[64] = "";
        int o = 0;
        if (gethostname(host, sizeof host) == 0) {
            struct hostent *he = gethostbyname(host);
            for (int i = 0; he && he->h_addr_list[i] && i < 6 && o < (int) sizeof now - 20; i++) {
                struct in_addr a;
                memcpy(&a, he->h_addr_list[i], 4);
                o += snprintf(now + o, sizeof now - o, "%s%s", i ? " " : "", inet_ntoa(a));
            }
        }
        if (strcmp(now, last)) { nlog("link: addresses: %s", now); strcpy(last, now); }
        Sleep(2000);
    }
    return 0;
}

void link_init(void)
{
    CloseHandle(CreateThread(NULL, 0, watcher, NULL, 0, NULL));
}
