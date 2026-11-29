# navclient: online turn-by-turn navigation without a server

A navigation app for the 4NSF that gets everything it needs straight from
web services over the phone's data link: map tiles, routes and address
search. Map matching, the announcement logic and the voice run on the
device. There is no server of your own in between and nothing to install on
the phone.

Status: version 0.2, developed and verified in the emulator. It has not run
on a physical unit yet; see "On the device" for what is open there.

## A drive across Berlin

Alexanderplatz to the Olympiastadion, sent to the client as
`/nav?q=Olympiastadion+Berlin` and driven with the GPS simulator: 14 km and
27 steps along Unter den Linden, around the Großer Stern and
Ernst-Reuter-Platz and out over the Kaiserdamm.

<p>
<img src="../../Emulator/screenshot-nav-berlin-start.png" width="49%" alt="Guidance starts on Alexanderstraße: a U-turn with its lanes">
<img src="../../Emulator/screenshot-nav-berlin-overview.png" width="49%" alt="Route overview from Alexanderplatz to the Olympiastadion">
</p>
<p>
<img src="../../Emulator/screenshot-nav-berlin-lanes.png" width="49%" alt="Unter den Linden: road shield and lane guidance for the turn into Wilhelmstraße">
<img src="../../Emulator/screenshot-nav-berlin-roundabout.png" width="49%" alt="The Großer Stern roundabout, second exit">
</p>
<p>
<img src="../../Emulator/screenshot-nav-berlin-then.png" width="49%" alt="Steubenplatz: lanes and the turn that follows">
<img src="../../Emulator/screenshot-nav-berlin-steps.png" width="49%" alt="The instruction list">
</p>
<p>
<img src="../../Emulator/screenshot-nav-berlin-night.png" width="49%" alt="Night colours, recoloured from the day tiles">
<img src="../../Emulator/screenshot-nav-berlin-arrived.png" width="49%" alt="Arrived at the Olympiastadion">
</p>

## What it does

- **Map**: raster tiles (256 or 512 px, PNG or JPEG) from any `{z}/{x}/{y}`
  tile service, decoded with stb_image, cached on flash per source, drawn
  north-up or rotated heading-up, optionally at double size, pan by
  dragging, round zoom buttons. Day and night colours switch with the sun
  at the car's position (from the GPS time), using a dark tile style if the
  service has one and recolouring the day tiles if not.
- **Look**: floating dark cards in the manner of the phone navigation
  apps: a manoeuvre card with pictogram, distance, road shield and name,
  lanes inside it and a "then" card below; an arrival card with time,
  minutes and distance; a speed bubble; the current road in a pill. Route
  line, markers and pictograms are drawn anti-aliased by `gfx.c`; the
  roundabout pictogram shows the real exit direction and number.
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
  right", "Follow the road for 20 kilometres". Announcements are joined
  from 48 short clips rendered once on the build machine (`mkvoice.sh`):
  with espeak-ng out of the box, or with a Piper neural voice, which sounds
  natural and costs the device nothing. Street names are shown, not spoken.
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

`navclient.ini` holds the URL templates. It ships with ready-made blocks;
uncomment one.

| Tiles | Key | Notes |
|---|---|---|
| Humanitarian OpenStreetMap style | no | the default: muted colours, worldwide |
| Standard OpenStreetMap style | no | more detail, more clutter |
| PDOK BRT Achtergrondkaart | no | the Dutch national base map: clean, almost label-free, so nothing ends up upside down in the rotated view. Netherlands only |
| Mapbox navigation day and night | yes | sharp 512 px tiles, a real night style |
| MapTiler streets and streets dark | yes | |
| TomTom basic main and night | yes | |

`tile_scale=2` draws the map twice as large (bigger roads and labels for
this small screen): with a 512 px source it stays sharp, with a 256 px
source the tiles of the zoom level below are enlarged smoothly.
`attribution` is the credit line shown on the map; the services require it.

The keyless services are run for light, personal use: their usage
policies ask for an identifying `user_agent` (set one) and no bulk
downloads. CARTO's basemaps, the usual suggestion for this, now need a key
as well. Routing and search default to the public OSRM demo server (no
traffic data, no guarantee) and Nominatim; the ini shows the Mapbox
equivalents. A key lives in that file on the device, so restrict it in the
provider's console, and check the provider's terms for in-car turn-by-turn
use; Google's do not allow it.

Only the OSRM / Mapbox route format is parsed. TomTom and HERE routing use
other formats and would need a parser of their own in `route.c`.

Other look-and-feel settings: `night` (auto, 0, 1), `heading_up`,
`show_speed`, and `font_face` with an optional `font_file` to load first;
the VW typeface that is already on the device works
(`font_file=\My Flash Disk\NAVIGON\NeoTechVWMedium.ttf`,
`font_face=Neo Tech VWNG`).

## Build and run

```sh
cd Devkit
CEGCC=/opt/cegcc-arm make navclient      # fetches mbedTLS and stb_image, builds bin/NavClient/
make navclient-test                      # host test of the guidance core on a real 227 km route
```

`bin/NavClient/` is the complete app folder: `navclient.exe` (690 KB with
TLS and 118 CA roots), `navclient.ini`, `NgAppInfo.xml`, the icon and
`voice/`. The clips are rendered once, with espeak-ng (1.2 MB) unless a
Piper model is given (2.5 MB):

```sh
pip install piper-tts        # and a voice from huggingface.co/rhasspy/piper-voices
PIPER_MODEL=en_GB-alba-medium.onnx make navclient-voice
```

`make navclient-test` also writes `bin/gfx_test.ppm`, a picture of all
pictograms and a sample card, for working on the drawing code without the
emulator.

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
- Version 0.2: the same route with the new look on the humanitarian and
  PDOK maps, double-size tiles, night colours, the VW typeface, road
  shields for motorways and provincial roads, lanes in the card, and the Piper clips
  joined at 22 kHz.
- Alexanderplatz to the Olympiastadion in Berlin (14.3 km, 27 steps): the
  whole drive on the route, both big roundabouts with the right exit
  numbers, lane guidance on Unter den Linden and at Steubenplatz, B 2
  shields, arrival at the stadium.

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

## Limits of version 0.2

Street names are not spoken. No traffic unless the routing service
includes it in its durations. Metric units and English prompts only (the
voice table in `guide.c` and `mkvoice.sh` are the places to translate). No
favourites or history. One route, no alternatives and no via points. When
the link drops, guidance continues on the route and the tiles it has, and
a recalculation waits for the link.

Compared with the phone apps the map still moves once per GPS fix instead
of gliding, it is flat instead of tilted, and labels baked into raster
tiles rotate with the map. Those are the next steps: interpolated motion,
a perspective view, and label-free tiles with labels drawn by the client.
Whether the processor has room for the first two has to be measured on a
real unit.

## Source map

| | |
|---|---|
| `navcore.h`, `json.c`, `route.c`, `guide.c` | portable core: JSON parser, route parsing (polyline, steps, lanes), map matching, announcement scheduling, the voice clip table |
| `test/` | host test that drives a real route through the core |
| `net.c` | HTTP/1.1 over winsock with TLS 1.2/1.3 (mbedTLS), keep-alive connection pool, optional CONNECT proxy |
| `tiles.c` | tile memory cache, flash cache per source, two loader threads, double size, night style or recolouring |
| `gps.c` | NMEA reader (RMC, GGA) |
| `voice.c` | clip loading, joining and `waveOut` playback |
| `search.c` | geocoding (Nominatim and GeoJSON answers) |
| `httpd.c`, `appcom.c` | destinations from the phone and from the VW apps |
| `gfx.h`, `gfx.c` | anti-aliased lines, discs, polygons, rounded cards and the manoeuvre pictograms on RGB565; portable, integer inner loops |
| `main.c` | window, cards and screens, input, routing requests |
| `mkvoice.sh` | renders the voice clips with espeak-ng or Piper |
