/* host test of share.c: what the phone's maps apps share, and what must come out */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../navcore.h"

static const struct { const char *in; int kind; double lat, lon; const char *text; } T[] = {
    { "https://maps.apple.com/?address=Pariser%20Platz,%2010117%20Berlin,%20Germany&ll=52.516275,13.377704&q=Brandenburg%20Gate&t=m",
      SHARE_POINT, 52.516275, 13.377704, "Brandenburg Gate" },
    { "https://maps.apple.com/place?address=Pariser+Platz&coordinate=52.516275,13.377704&name=Brandenburg+Gate&place-id=I1234",
      SHARE_POINT, 52.516275, 13.377704, "Brandenburg Gate" },
    { "https://maps.apple.com/?address=Unter%20den%20Linden%2077,%2010117%20Berlin", SHARE_TEXT, 0, 0, "Unter den Linden 77, 10117 Berlin" },
    { "https://maps.apple.com/?q=52.5163,13.3777", SHARE_POINT, 52.5163, 13.3777, "" },
    { "https://maps.apple.com/?daddr=Olympiastadion+Berlin&dirflg=d", SHARE_TEXT, 0, 0, "Olympiastadion Berlin" },
    { "https://www.google.com/maps/place/Brandenburger+Tor/@52.5162746,13.3751955,17z/data=!3m1!4b1!4m6!3m5!1s0x47a851c655f20989:0x26bbfb4e84674c63!8m2!3d52.5162746!4d13.3777041!16zL20vMDFfbXI?entry=ttu",
      SHARE_POINT, 52.5162746, 13.3777041, "Brandenburger Tor" },
    { "https://maps.google.com/?q=Brandenburger+Tor,+Pariser+Platz,+10117+Berlin&ftid=0x47a851c655f20989:0x26bbfb4e84674c63&entry=gps",
      SHARE_TEXT, 0, 0, "Brandenburger Tor, Pariser Platz, 10117 Berlin" },
    { "https://www.google.com/maps/search/?api=1&query=52.5163%2C13.3777", SHARE_POINT, 52.5163, 13.3777, "" },
    { "https://www.google.com/maps/search/Olympiastadion+Berlin/@52.51,13.24,14z", SHARE_TEXT, 0, 0, "Olympiastadion Berlin" },
    { "https://www.google.com/maps/place/Olympiastadion+Berlin/@52.5147,13.2395,17z", SHARE_TEXT, 0, 0, "Olympiastadion Berlin" },
    { "https://www.google.com/maps/dir/Alexanderplatz/Olympiastadion+Berlin/@52.52,13.3,12z/data=!4m2", SHARE_TEXT, 0, 0, "Olympiastadion Berlin" },
    { "https://www.google.com/maps/@52.5163,13.3777,15z", SHARE_POINT, 52.5163, 13.3777, "" },
    { "https://www.google.com/maps/dir/?api=1&destination=Olympiastadion+Berlin", SHARE_TEXT, 0, 0, "Olympiastadion Berlin" },
    /* as an iPhone shared them to the unit */
    { "Olympiastadion https://maps.apple.com/directions?destination=Olympischer%20Platz%203,%2014053%20Berlin,%20Germany&destination-place-id=I123&mode=driving&source=52.5200,13.4050",
      SHARE_TEXT, 0, 0, "Olympischer Platz 3, 14053 Berlin, Germany" },
    { " https://maps.app.goo.gl/AbCdEf123?g_st=com.apple.shortcuts.Run-Workflow", SHARE_FOLLOW, 0, 0, "https://maps.app.goo.gl/AbCdEf123?g_st=com.apple.shortcuts.Run-Workflow" },
    { "https://maps.google.com?q=Olympiastadion+Berlin,+Olympischer+Platz+3,+14053+Berlin&ftid=0x47a8:0x26bb&entry=gps&shh=CAE&g_ep=CAIS%3D",
      SHARE_TEXT, 0, 0, "Olympiastadion Berlin, Olympischer Platz 3, 14053 Berlin" },
    /* a short link followed by the phone ends on the consent page */
    { "https://consent.google.com/ml?continue=https://maps.google.com/maps%3Fq%3DCurry%2B%2526%2BCo,%2BUnter%2Bden%2BLinden%2B77,%2B10117%2BBerlin%26ftid%3D0x47a8:0x26bb%26entry%3Dgps&gl=NL&hl=en&cm=2&pc=m&src=1",
      SHARE_TEXT, 0, 0, "Curry & Co, Unter den Linden 77, 10117 Berlin" },
    { "https://maps.apple.com/place?address=Pariser%20Platz%2C%20Berlin&coordinate=52.516275%2C13.377704&name=Brandenburg%20Gate",
      SHARE_POINT, 52.516275, 13.377704, "Brandenburg Gate" },
    { "Brandenburger Tor\nhttps://maps.app.goo.gl/AbCdEf123?g_st=ic", SHARE_FOLLOW, 0, 0, "https://maps.app.goo.gl/AbCdEf123?g_st=ic" },
    { "https://maps.apple/p/AbCd~Ef", SHARE_FOLLOW, 0, 0, "https://maps.apple/p/AbCd~Ef" },
    { "geo:52.5163,13.3777?q=Brandenburg+Gate", SHARE_POINT, 52.5163, 13.3777, "Brandenburg Gate" },
    { "52.5163, 13.3777", SHARE_POINT, 52.5163, 13.3777, "" },
    { "  Unter den Linden 77\nBerlin ", SHARE_TEXT, 0, 0, "Unter den Linden 77 Berlin" },
    { "https://www.openstreetmap.org/?mlat=52.5163&mlon=13.3777", SHARE_NONE, 0, 0, "" },
    { "https://example.org/page", SHARE_NONE, 0, 0, "" },
    { "", SHARE_NONE, 0, 0, "" },
};

int main(void)
{
    int bad = 0;
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        double lat = 0, lon = 0;
        char name[96], query[400];
        int k = share_parse(T[i].in, &lat, &lon, name, sizeof name, query, sizeof query);
        const char *text = k == SHARE_POINT ? name : query;
        int ok = k == T[i].kind && (k != SHARE_POINT || (fabs(lat - T[i].lat) < 1e-6 && fabs(lon - T[i].lon) < 1e-6))
                 && (k == SHARE_NONE || !strcmp(text, T[i].text));
        if (!ok) { bad++; printf("FAIL %u: %s\n  got kind %d %.6f %.6f name '%s' query '%s'\n", i, T[i].in, k, lat, lon, name, query); }
    }
    printf("share: %u cases, %d failed\n", (unsigned) (sizeof T / sizeof T[0]), bad);
    return bad != 0;
}
