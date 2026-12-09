# navclient: online turn-by-turn navigation without a server

A navigation app for the 4NSF. Routes, address search and traffic come
straight from web services over the phone's data link. The map is drawn
from one offline file on the unit, or from raster tiles where that file
has no data. Map matching, the announcement logic and the voice run on the
device. There is no server of your own in between and nothing to install on
the phone.

Status: version 0.2. It runs on a real unit in a car: position, search,
routes, guidance with recalculation, voice and the offline map have all
been used on drives. The mute button, saved places and traffic warnings are
built but have not been tested on the unit yet. See "On the device" for
what was measured there.

## A drive across Berlin

Alexanderplatz to the Olympiastadion, driven in the emulator with the GPS
simulator and raster tiles: 14 km and 27 steps along Unter den Linden,
around the Großer Stern and Ernst-Reuter-Platz and out over the Kaiserdamm.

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

- **Offline map**: one file per country with roads, water, woods, built-up
  areas, railways and place names, built on a PC from an OpenStreetMap
  extract (`mkvmap.py`) and drawn on the unit by `vmap.c`. No map data is
  downloaded where the file has coverage. This is the map to use on the
  unit: its data link is far too slow for raster tiles.
- **Raster tiles**: outside the offline file, or without one, the map comes
  from any `{z}/{x}/{y}` tile service (256 or 512 px, PNG or JPEG), cached
  on flash. Practical in the emulator, not over the unit's data link.
- **Look**: floating dark cards in the manner of the phone navigation
  apps: a manoeuvre card with pictogram, distance, road shield and name,
  lanes inside it and a "then" card below; an arrival card with time,
  minutes and distance; a speed bubble; the current road in a pill. North-up
  or heading-up, day and night colours by the sun at the car's position.
- **Search**: an on-screen keyboard with suggestions while you type, from
  Photon. It forgives typing mistakes and takes street, number and town in
  any order.
- **Saved places**: destinations are remembered automatically (20 recent
  ones) and can be starred as favourites (30). They are kept in `saved.txt`
  next to the program.
- **Routing**: any service that answers in the OSRM / Mapbox Directions v5
  format. The route is requested from the current position, with the
  driving direction as a hint so a reroute does not start with a U-turn.
- **Guidance**: position matched to the route once a second; next-turn
  card with distance and road or signpost text; lanes from the route's lane
  data; arrival time; zoom that follows speed and distance to the turn;
  off-route detection (50 m for four fixes) with automatic recalculation.
- **Voice**: "In 400 metres take the exit", "Now turn left then turn
  right". Announcements are joined from 48 short clips rendered once on the
  build machine (`mkvoice.sh`), with espeak-ng or a Piper neural voice.
  Street names are shown, not spoken. A loudspeaker button on the map mutes
  the voice.
- **Traffic warnings**: jams, incidents and closures from the
  Rijkswaterstaat feed (national roads of the Netherlands) that lie on the
  route. A queue colours its stretch of the route orange (red when
  stationary) with the delay beside its tail; incidents and closures are
  dots. A pill at the top counts down to the tail of the next queue, then
  shows how much of it is left; a tap shows the details. The feed gives one
  coordinate and a length per queue: the coordinate is taken as the head.
  Only the part of the queue on the route counts: the stretch stops where
  the route joins the queue's road, and the delay shown is that share of
  the whole. A queue whose head lies past the exit the route takes is not
  found at all, since the feed has no geometry to follow it back with.
  The route itself is not changed.
- **Position**: from an NMEA receiver on a serial port, or, on the unit,
  from the position Navigon broadcasts to add-on apps once a second.
- **Route overview** and **instruction list** from the menu.

## Setting a destination

On the unit a destination is typed on the screen, picked from the saved
places, or set with a tap on the map.

The client also has a small HTTP interface on port 8080. A phone whose
hotspot the unit uses over Bluetooth can reach it: the unit is a device on
the phone's small network. With an iPhone the unit gets `172.20.10.2` as
long as it is the only device on the hotspot; the menu screen shows the
address in its top right corner. `http://172.20.10.2:8080/` in the phone's
browser gives a page with a text box (seen working on the unit).

| | |
|---|---|
| `GET /nav?q=Olympiastadion+Berlin` | navigate to an address or place |
| `GET /nav?lat=52.5146&lon=13.2398&name=Stadium` | navigate to coordinates |
| `GET /nav?url=...&text=...` | navigate to what a maps app shares: a link from Apple Maps or Google Maps, a `geo:` address, coordinates or plain text; `text` is used when `url` is empty |
| `GET /stop` | end guidance |
| `GET /status` | JSON: position, speed, destination, next manoeuvre, remaining distance |
| `GET /steps` | the instructions of the current route as text |

### Send to car from the iPhone

A Shortcut puts "Send to car" in the share sheet of Apple Maps, Google
Maps and anything else that shares a place or an address. Both apps were
seen working with a unit this way.

Install it by opening [`shortcut/Send to car.shortcut`](shortcut/Send%20to%20car.shortcut)
on the iPhone (AirDrop it, or open it from this page) and allow it to
connect to `172.20.10.2` when asked. It is signed for anyone to add; iOS
shows its actions first. `shortcut/build.py` generates it, for another
address or to see what it does:

1. Get the text of what was shared.
2. Find a link in that text and expand it on the phone. Google Maps shares
   only a short link (`maps.app.goo.gl/...`); the unit could not fetch it
   itself, for a reason not found, and the phone has the fast connection.
3. Call `http://172.20.10.2:8080/nav?url=EXPANDED&text=TEXT`.
4. Show the unit's answer as a notification: "Sent to the car: ...".

The unit works out the destination (`share.c`): coordinates and a name
when the link has them, else the name or address as a search. Apple Maps
shares a name and a directions link with the address; Google's expanded
link is the address of its cookie consent page with the real link inside,
which holds the name and address as text. Both therefore end in the unit's
address search, which took 24 to 36 s on the unit's link. The formats are
covered by a host test (`make navclient-test`).

AppCom message 12 (docs/appcom.md) is accepted as well; receiving it from
the VW phone application on a real unit is untested.

## Building an offline map

```sh
brew install osmium-tool                 # or your system's package
python3 -m venv venv && venv/bin/pip install shapely numpy
venv/bin/python navclient/mkvmap.py netherlands-latest.osm.pbf nl.vmap
```

The extract comes from a provider such as Geofabrik. The Netherlands takes
about three minutes and gives a 47 MB file with 10,700 place names. Copy it
next to the program and name it in `navclient.ini`:

```
map_file=\My Flash Disk\Apps\NavClient\nl.vmap
attribution=© OpenStreetMap contributors
```

`test/vmap_test.c` draws the same file on the PC with the unit's drawing
code, for working on the map style without a device.

Not in the offline map yet: street names, a filled sea, road numbers.

## Services

`navclient.ini` holds the URL templates and documents every setting.

| Purpose | Default | Notes |
|---|---|---|
| Routes | public OSRM demo server | no traffic, no guarantee |
| Search and suggestions | Photon (komoot's public server) | Nominatim also works for search, without suggestions |
| Traffic | Rijkswaterstaat feed | Netherlands only; empty `traffic_url` switches it off |
| Raster tiles | Humanitarian OpenStreetMap style | used only outside the offline map |

The keyless services are run for light, personal use: their usage policies
ask for an identifying `user_agent` and no bulk downloads. The ini also
shows blocks for services with a key. Check a provider's terms before
using it in a car: TomTom, HERE, Mapbox and Google exclude in-car
turn-by-turn navigation in their standard terms.

Only the OSRM / Mapbox route format is parsed.

Other settings: `night` (auto, 0, 1), `heading_up`, `show_speed`,
`tile_scale`, and `font_face` with an optional `font_file`; the VW typeface
that is already on the device works
(`font_file=\My Flash Disk\NAVIGON\NeoTechVWMedium.ttf`,
`font_face=Neo Tech VWNG`).

## Build and run

```sh
cd Devkit
make navclient           # with Docker, or CEGCC=/opt/cegcc-arm for a native toolchain
make navclient-test      # host test of the guidance core on a real 227 km route
```

`bin/NavClient/` is the complete app folder: `navclient.exe` (730 KB with
TLS and 118 CA roots), `navclient.ini`, `NgAppInfo.xml`, the icon and
`voice/`. The clips are rendered once, with espeak-ng (1.2 MB) unless a
Piper model is given (2.5 MB):

```sh
pip install piper-tts        # and a voice from huggingface.co/rhasspy/piper-voices
PIPER_MODEL=en_GB-alba-medium.onnx make navclient-voice
```

In the emulator (after `Emulator/build-navigon.sh`, which puts the folder
on the disk and points it at the tunnel's proxy):

```sh
Emulator/start-vw.sh --nav                         # boot, tunnel, client; HTTP interface on :8080
python3 Emulator/tools/nmea.py --lat 52.52286 --lon 13.41449 &       # the car stands on Alexanderstraße
curl "http://127.0.0.1:8080/nav?q=Olympiastadion+Berlin"
curl http://127.0.0.1:8080/steps
pkill -f nmea.py; python3 Emulator/tools/nmea.py --route "52.52198,13.41364;52.51458,13.23981" --speed 50 &
python3 Emulator/tools/vnc.py shot drive                             # look at it
```

`nmea.py --route` asks the same OSRM server for the road route and drives
along it, so the guidance can be watched without a car.

## On the device

Copy `bin/NavClient` into `Apps` on the unit's USB drive, add the offline
map, and eject the drive properly. The app appears under "more" in the VW
menu as "Online Navigation". On macOS, copy without extended attributes and
remove the `._` files:

```sh
cp -RX bin/NavClient /Volumes/NAVIGON/Apps/
dot_clean -m /Volumes/NAVIGON/Apps/NavClient
diskutil eject /Volumes/NAVIGON
```

Set these in the `navclient.ini` on the unit:

```
gps_port=COM4:
gps_baud=57600
map_file=\My Flash Disk\Apps\NavClient\nl.vmap
```

What a real unit showed (a 2015 VW up! with an iPhone hotspot):

- **Position.** The GPS receiver is built into the unit and Navigon keeps
  its port (`COM2:`) open, so that port cannot be shared. Navigon broadcasts
  position and speed to add-on apps once a second (AppCom messages 11012
  and 11011), and the client has used those on every drive so far. The unit
  also copies the receiver's sentences to `COM4:`, as the
  [4nsf-devkit](https://github.com/mrnfrancesco/4nsf-devkit) project found;
  the client reads that port when it is configured and falls back to the
  broadcasts. On the unit the first fix from `COM4:` arrives within a second
  of starting.
- **The data link is very slow, and it is not clear why.** Internet from
  the phone arrives at 0.7 to 1.4 KB/s and drops for seconds to minutes at
  a time. Everything else follows from this number. What is and is not
  known:
  - Measured with one unit and one phone only. Whether another phone, or
    another way of sharing its connection, is faster has not been tried.
  - Where the limit sits is unknown: the unit's Bluetooth stack, the serial
    line to its Bluetooth chip, the radio link, or the phone.
  - A window setting of the network adapter, which the unit's software
    sets to 300, was a lead. `link_window_test=1` in the ini measured the
    same 30 KB download at 1.4 KB/s as found and with 300, 1.1 with 1200
    and 1.3 with 4800: no difference beyond the noise. The driver accepts
    the command, but whether it applies the value cannot be read back, so
    this rules the setting out less firmly than the numbers suggest.
  - 19200 and 65535 were tried once, on a run where the link was poor from
    the start. No download completed, so they are unmeasured, not ruled out.
  - The speed of the serial line to the Bluetooth chip is disputed: read
    as 115200 baud here, reported as 921600 by 4nsf-devkit. Neither
    matches the measured rate, which is a tenth of the lower figure.
- **TLS.** A fresh handshake takes 4 to 8 seconds, most of it the download
  of the certificates. Resumed sessions (TLS 1.3 tickets) take under a
  second, so the client keeps connections open and resumes where it can.
- **Routes** arrive in about 12 seconds with gzip. Search and route
  requests go before any tile download.
- **Raster tiles** are 8 to 90 KB each and unusable at this speed. The
  offline map replaced them.
- **Drawing.** A tile from the offline map takes 39 to 46 ms, a frame of
  the guidance view 50 to 68 ms.
- **Voice** plays through `waveOut`. So that the car radio plays it while
  the unit is docked, the client can announce each prompt to the VW menu
  (AppCom message 29, `audio_claim` in the ini), a recipe from the
  4nsf-devkit project. **This is off by default, and should stay off.** On
  the one drive with it on (priority 2), while a phone streamed audio over
  Bluetooth, the radio switched to "phone" and nothing brought the audio
  back until the car was restarted. Whether the claim, the release or the
  priority is at fault is not known.
- **Speed limit.** The second number in Navigon's speed broadcast is the
  limit of the current road; it is shown as a sign beside the speed.
  Navigon reports limits on some roads and "unknown" on others.
- **Crashes.** When an add-on app crashes, the unit's error reporter resets
  the whole unit. Code built for ARMv6 must not use unaligned memory
  access (`-mno-unaligned-access`); that was the one crash seen.
- **Battery.** A worn battery makes the unit suspend within seconds off
  external power. Keep it in its powered dock.

`net_debug=1` logs every request with size and time, and the state of the
network adapters. The last five logs are kept next to the program
(`navclient.log`, `navclient-1.log` and so on).

## Limits

- Street names are not spoken, and the offline map does not show them.
- Traffic warnings cover national roads in the Netherlands, are visual
  only, and do not change the route.
- Metric units and English prompts only (the voice table in `guide.c` and
  `mkvoice.sh` are the places to translate).
- One route, no alternatives and no via points.
- When the link drops, guidance continues on the route it has, and a
  recalculation waits for the link.
- The map moves once per position fix instead of gliding, and it is flat,
  not tilted.

## Source map

| | |
|---|---|
| `navcore.h`, `json.c`, `route.c`, `guide.c` | portable core: JSON parser, route parsing (polyline, steps, lanes), map matching, announcement scheduling, the voice clip table |
| `test/` | host tests: a real route through the core, and the offline map renderer |
| `net.c` | HTTP/1.1 over winsock with TLS 1.2/1.3 (mbedTLS), session resumption, gzip, keep-alive, optional CONNECT proxy |
| `link.c` | diagnostics of the data link: adapters, addresses, battery |
| `vmap.h`, `vmap.c`, `mkvmap.py` | the offline vector map: drawing on the unit, and the builder for the PC |
| `tiles.c` | tile memory cache, offline map or download per tile, flash cache, night colours |
| `gps.c` | NMEA reader (RMC, GGA) and the position fed in from Navigon |
| `voice.c` | clip loading, joining and `waveOut` playback |
| `search.c` | geocoding and suggestions (Photon, Nominatim) |
| `places.c` | recent destinations and favourites |
| `traffic.c` | the traffic feed and matching it to the route |
| `httpd.c`, `appcom.c` | the HTTP interface, and messages from Navigon and the VW apps |
| `gfx.h`, `gfx.c` | anti-aliased lines, discs, polygons, rounded cards and the manoeuvre pictograms on RGB565; portable, integer inner loops |
| `main.c` | window, cards and screens, input, routing requests |
| `mkvoice.sh` | renders the voice clips with espeak-ng or Piper |
