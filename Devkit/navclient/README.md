# navclient: online turn-by-turn navigation without a server

A navigation app for the 4NSF that gets everything it needs straight from
web services over the phone's data link: map tiles, routes and address
search. Map matching, the announcement logic and the voice run on the
device. There is no server of your own in between and nothing to install on
the phone.


Status: version 0.1, developed and verified in the emulator. It has not run
on a physical unit yet; see "On the device" for what is open there.

## What it does

- **Map**: raster tiles (256 px, PNG or JPEG) from any `{z}/{x}/{y}` tile
  service, decoded with stb_image, cached on flash, drawn north-up or
  rotated heading-up, day and night colours, pan by dragging, zoom buttons.
- **Routing**: any service that answers in the OSRM / Mapbox Directions v5
  format (the public OSRM demo server, Mapbox, a Valhalla or OSRM of your
  own). The route is requested from the GPS position, with the driving
  direction as a hint so a reroute does not start with a U-turn.
- **Guidance**: position matched to the route once a second; next-turn
  panel with pictogram, distance and road or signpost text; a second
  pictogram when the following turn comes within 150 m; lane bar from the
  route's lane data; arrival time, remaining distance and duration; zoom
  that follows speed and distance to the turn; off-route detection (50 m
  for four fixes) with automatic recalculation; arrival.
- **Voice**: "In 400 metres take the exit", "Now turn left then turn
  right", "Follow the road for 20 kilometres". Announcements are composed
  from 48 short clips rendered once on the host with espeak-ng
  (`mkvoice.sh`); street names are shown, not spoken.
- **Destinations**: an on-screen keyboard with address search; a tap on
  the map; the phone's browser or an iOS Shortcut over HTTP; AppCom
  message 12 from the VW phone application (docs/appcom.md).
- **Route overview** and **instruction list** from the menu.

## Sending a destination from a phone

The client listens on port 8080 of every network interface of the device:

| | |
|---|---|
| `GET /` | a page with one text box; open it in the phone's browser and bookmark it |
| `GET /nav?q=Olympiastadion+Berlin` | navigate to an address or place |
| `GET /nav?lat=52.5146&lon=13.2398&name=Stadium` | navigate to coordinates |
| `GET /stop` | end guidance |
| `GET /status` | JSON: position, speed, destination, next manoeuvre, remaining distance |
| `GET /steps` | the instructions of the current route as text |

An iOS Shortcut needs one action, "Get Contents of URL", on
`http://<device address>:8080/nav?q=<Shortcut Input>`, and can be put on the
share sheet of the Maps apps.

## Map, routing and search services

`navclient.ini` holds three URL templates. The defaults are the keyless
OpenStreetMap services, good for trying things out:

```ini
tile_url=https://tile.openstreetmap.org/{z}/{x}/{y}.png
route_url=https://router.project-osrm.org/route/v1/driving/{from};{to}?steps=true&geometries=polyline6&overview=full
geocode_url=https://nominatim.openstreetmap.org/search?format=jsonv2&limit=5&q={q}
```

They are run by volunteers for light use: the tile and Nominatim usage
policies ask for an identifying `user_agent` (set one) and no bulk
downloads, and the OSRM server is a demo without traffic data or any
guarantee. For daily driving put in a provider with an API key; the
commented examples in `navclient.ini` show Mapbox (tiles, traffic-aware
routing in the same JSON format, search) and TomTom raster tiles. The key
then lives in that file on the device, so restrict it in the provider's
console. Check the provider's terms for in-car turn-by-turn use; Google's
do not allow it.

Only the OSRM / Mapbox route format is parsed. TomTom and HERE routing use
other formats and would need a parser of their own in `route.c`.

## Build and run

```sh
cd Devkit
CEGCC=/opt/cegcc-arm make navclient      # fetches mbedTLS and stb_image, builds bin/NavClient/
make navclient-test                      # host test of the guidance core on a real 227 km route
```

`bin/NavClient/` is the complete app folder: `navclient.exe` (675 KB with
TLS and 118 CA roots), `navclient.ini`, `NgAppInfo.xml`, the icon and
`voice/` (1.2 MB; needs `espeak-ng` on the build machine).

In the emulator (after `Emulator/build-navigon.sh`, which puts the folder
on the disk and points it at the tunnel's proxy):

```sh
Emulator/start-vw.sh --nav                         # boot, tunnel, client; phone interface on :8080
python3 Emulator/tools/nmea.py --lat 52.52286 --lon 13.41449 &       # the car stands on Alexanderstraße
curl "http://127.0.0.1:8080/nav?q=Olympiastadion+Berlin"             # what the phone would send
curl http://127.0.0.1:8080/steps
pkill -f nmea.py; python3 Emulator/tools/nmea.py --route "52.52198,13.41364;52.51458,13.23981" --speed 50 &
python3 Emulator/tools/vnc.py shot drive                             # look at it
```

`nmea.py --route` asks the same OSRM server for the road route and drives
along it, so the guidance can be watched without a car; give it other
points to leave the route and see the recalculation.

## What was verified in the emulator

- Tiles over TLS 1.3 from tile.openstreetmap.org, cached on the disk and
  read back after a restart.
- A 35 km route in the Netherlands sent as `/nav?q=...`: geocoded, routed
  (20 steps) and on screen 2 to 4 seconds after the request.
- Driving that route with the GPS simulator: every turn announced, the
  roundabout with its exit number, the lane bar at two motorway exits,
  "You have arrived at your destination" at the end.
- Leaving the route on purpose: detected at 67 m, new route calculated and
  announced.
- The composed audio fetched back from the guest (`voice_dump=1` writes
  `voice_last.wav`): the right clips, 11 kHz, 16 bit. `waveOutOpen`
  succeeds in the emulator, but nobody can hear it there.
- `make navclient-test`: 53 announcements over 227 km Wolfsburg to Berlin
  at sensible distances, arrival, and a detected deviation, with
  AddressSanitizer on.

## On the device

Copy `bin/NavClient` into `\My Flash Disk\Apps` over USB like the other
apps in this repository; it appears in the app drawer as "Online
Navigation". Open questions that only a real unit can answer:

- **The data link.** The client needs an IP route to the internet (the
  Bluetooth tether Navigon dials) and name resolution. If nothing dials
  the link while Navigon is not running, the client has to do it itself
  (the RAS entry is in `ConConf.ini`); that is not implemented.
- **GPS port.** `gps_port` and `gps_baud` in the ini. Navigon uses port 2
  on the device (`UserSettings`), and only one program can have the port
  open, so run one of the two navigation apps at a time.
- **Audio.** Playback goes through `waveOut`. Whether the amplifier needs
  to be switched on through the hardware layer, as Navigon does, is unknown.
- **Speed.** A PNG tile decode, a rotated frame and a 600 KB route parse
  are all untested on the 400 MHz ARM1176; `heading_up=0` and a smaller
  `mem_tiles` are the knobs if it is tight.
- **Reaching port 8080 from the phone** depends on how the tether presents
  the device to the phone; AppCom message 12 and the on-screen keyboard do
  not depend on it.

## Limits of version 0.1

Street names are not spoken. No traffic unless the routing service
includes it in its durations. Metric units and English prompts only (the
voice table in `guide.c` and `mkvoice.sh` are the places to translate). No
favourites or history. One route, no alternatives and no via points. When
the link drops, guidance continues on the route and the tiles it has, and
a recalculation waits for the link.

## Source map

| | |
|---|---|
| `navcore.h`, `json.c`, `route.c`, `guide.c` | portable core: JSON parser, route parsing (polyline, steps, lanes), map matching, announcement scheduling, the voice clip table |
| `test/` | host test that drives a real route through the core |
| `net.c` | HTTP/1.1 over winsock with TLS 1.2/1.3 (mbedTLS), keep-alive connection pool, optional CONNECT proxy |
| `tiles.c` | tile memory cache, flash cache, two loader threads, night colours |
| `gps.c` | NMEA reader (RMC, GGA) |
| `voice.c` | clip loading, joining and `waveOut` playback |
| `search.c` | geocoding (Nominatim and GeoJSON answers) |
| `httpd.c`, `appcom.c` | destinations from the phone and from the VW apps |
| `main.c` | window, drawing, screens, input, routing requests |
| `mkvoice.sh` | renders the voice clips with espeak-ng |
