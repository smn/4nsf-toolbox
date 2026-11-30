# Devkit: building your own software for the 4NSF

Everything needed to compile, deploy and run C/C++ programs for the device
(Windows CE 6.0, ARM1176) and for the [emulator](../Emulator/README.md)
(Windows Embedded Compact 7 on QEMU).

| Piece | What it is |
|---|---|
| `cegcc.sh` | Runs the CeGCC cross-compiler (`arm-mingw32ce-gcc`, `g++`, binutils, gdb) from a Docker image, or natively with `CEGCC=/path/to/toolchain` |
| `Makefile` | Builds the samples and the agent into `bin/` with the right flags |
| `samples/hello/` | `hello.c` (plain Win32 CE) and `hellocpp.cpp` (libstdc++, exceptions) |
| `agent/ceagent.c` | In-guest deploy agent: file transfer, directory listing and process start over a serial port or TCP |
| `drivers/pl011poll/` | `pl011poll.dll`, a polled PL011 UART stream driver (kernel mode, loaded at run time), and `addport.exe`, which registers it as `COM2:`/`COM3:` in the emulator and moves `COM1:` onto it, so GPS, the agent and a third channel each get a port |
| `deploy.py` | Host side of the agent: `put`, `get`, `ls`, `rm`, `mkdir`, `run`, `kill`, `push --run` |
| `lib/` | mbedTLS 3.6 for CE: `fetch-mbedtls.sh` (sources + Mozilla CA bundle, not committed), `mbedtls_config_ce.h`, the platform glue `mbedtls_ce.c`, `pem2c.py` |
| `samples/https_get/` | `https_get.exe`: fetches a URL over TLS 1.2 or 1.3 with certificate verification, through winsock or an HTTP CONNECT proxy |
| `tunnel/` + `tunnel.py` | TCP over the emulator's third UART: `sertun.exe` is a CONNECT proxy on `127.0.0.1:8443` in the guest, `tunnel.py` opens the real connections on the host and can forward host ports into the guest |
| `navclient/` | [Online turn-by-turn navigation](navclient/README.md) without a server: offline vector map, routing, search, guidance, voice, traffic warnings |
| `tools/` | AppCom probes: `acspy.exe` (UDP proxy with hex dump), `acsend.exe` (send one AppCom message), `acdecode.py` (decode a capture), `pskill.exe` (kill a process by window class) |

## Toolchain

The target triple is `arm-mingw32ce`: GCC configured for Windows CE on ARM,
linking against `coredll.dll` like every binary on the device. Two
maintained builds exist as Docker images; both were pulled and checked here:

- `ghcr.io/enlyze/windows-ce-build-environment-arm:latest`: GCC 9.3.0 and
  binutils 2.34 (ENLYZE's [cegcc-build](https://github.com/enlyze/cegcc-build),
  2024). 1.75 GB. The default in `cegcc.sh`.
- `ghcr.io/palian-tech/cegcc:v16.2.0-ce.4`: GCC 16.2 with win32 threads
  (`std::thread`), C++20 libstdc++ and `arm-mingw32ce-gdb`
  ([palian-tech/cegcc-build](https://github.com/palian-tech/cegcc-build),
  2026). 5.4 GB. Select with `CEGCC_IMAGE=...`.

Docker Hub (`paliantech/cegcc`) also carries the second one but rate-limits
anonymous pulls. Without Docker, copy `/opt/cegcc-arm` out of the ENLYZE
image (`docker create` + `docker cp`) or build from source with the
`build_cf.sh` script in either repository; expect an hour or more.

Facts about the generated code that matter on this device:

- Machine type ARM (0x1C0), subsystem 9 (`WINDOWS_CE_GUI`), entry
  `WinMainCRTStartup` which calls your `WinMain` or `main`. The device's own
  binaries are Thumb (0x1C2); the CE loader accepts both.
- Code is ARMv4 (`-marm -msoft-float`), so it runs on the ARM1176 and on
  the emulator's Cortex-A15. Do not pass `-mthumb`: ARMv4T Thumb interworks
  badly with the CE 6 kernel's assumptions, and Thumb-2 does not exist on
  ARM11 (which also rules out LLVM's `arm-windows` target, machine 0x1C4).
- `wchar_t` is 16 bits, `UNICODE`/`_UNICODE` are the norm, and the API is
  Unicode-only. `_WIN32_WCE` is not predefined: pass `-D_WIN32_WCE=0x600`.
- Link with `-static`: there is no `libgcc`/`libstdc++` DLL on the device.
  C++ exceptions are SJLJ and do not cross DLL boundaries.
- No console on the device. Print with `OutputDebugStringW` (the kernel's
  debug UART, `work/serial.log` in the emulator) or write a file.
- MFC 8/9 and `MSVCR80.DLL` ship in Navigon's folders if you ever need them,
  but CeGCC code does not.
- With GCC 9.3 use `-std=gnu++17`, not `-std=c++17`: strict ANSI mode hides
  `atoll` from mingw's `stdlib.h` and `<cstdlib>` then fails to compile.
- `logf` is a math.h builtin; do not name your own functions after it.

## Build

```sh
cd Devkit
make                          # bin/hello.exe bin/hellocpp.exe bin/ceagent.exe
CEGCC=/opt/cegcc-arm make     # with a native toolchain
```

## Deploy and run

In the emulator: `build-navigon.sh` copies `Devkit/bin/*` to
`\My Flash Disk\dev`, and `launch-all.exe` runs `addport.exe` (adds `COM2:`
and `COM3:`) and the agent on `COM2:` before the VW apps. So:

```sh
Emulator/start-vw.sh --gps                        # boot + launch-all + GPS feed
python3 Devkit/deploy.py ping                     # -> ceagent 1  (COM2: = port 5556)
python3 Devkit/deploy.py push bin/hello.exe "\My Flash Disk\dev2" --run --wait 10
python3 Devkit/deploy.py get "\My Flash Disk\dev2\hello.txt" hello.txt
grep -a -o "EMUHELLO[^P]*" Emulator/work/serial.log
```

Without `launch-all`, the `0 agent COM1` shortcut (first icon in `0emu`)
runs the agent on `COM1:` instead (`deploy.py --port 5555`). The kernel
log shows `ADDPORT: COM2: at 910b0000 -> ok` and `CEAGENT: starting on
COM2:` when the ports came up.

Verified here: `hello.exe` reports "Windows CE 7.0, cpu type 3087, 115 MB
RAM" and writes its file; `hellocpp.exe` sorts, throws and catches, and its
static destructor runs; a 74 KB push takes 1.6 s over the emulated UART.

How the extra ports work: the image's own `pl011.dll` reads a kernel
virtual address (`IoBase`, 0x910a0000 for UART1) and an interrupt from the
registry. `addport.exe` creates `HKLM\Drivers\BuiltIn\PL011POLLn` keys
with `IoBase` + n*0x10000, copies `pl011poll.dll` into `\Windows` (device
manager loads kernel-mode drivers by name from there) and calls
`ActivateDeviceEx`. The driver polls the receive FIFO from a thread, so no
interrupt mapping is needed; it implements the serial IOCTLs that
`SetCommState`, `SetCommTimeouts`, `WaitCommEvent` and friends use. The
registry is not persisted in this image, hence once per boot.

On the device: copy the files over USB mass storage, start them from
`autorunce.mscr` or a `.lnk`, and run the agent on the debug UART with a
USB-serial adapter (`deploy.py --serial /dev/ttyUSB0`). The protocol is
transport-agnostic, so a Bluetooth SPP channel can carry it later.

## HTTPS with mbedTLS

The device's own TLS (`schannel`/WinInet on CE 6) stops at TLS 1.0, which
no public API accepts any more. The fix is to carry a TLS library in the
app, and mbedTLS compiles for this platform unchanged: `lib/` holds a
client-only configuration (TLS 1.2 and 1.3, ECDHE-RSA/ECDSA, RSA and
RSA-PSS, AES-GCM/CBC, ChaCha20-Poly1305, SHA-2, X.509 with SNI and ALPN; no
file system, sockets or server code) and a page of glue in `mbedtls_ce.c`
(`CeGenRandom` as the entropy source, `gmtime`, `GetTickCount`, a
volatile-loop `zeroize`, critical sections as mutexes). `make mbedtls`
fetches the pinned release, compiles `library/*.c` with CeGCC into
`bin/libmbedtls_ce.a` (600 KB, ARM `umlal` bignum asm on) and `make
https_get` links the sample with the Mozilla root set from `cacert.pem`
turned into a C array by `pem2c.py` (118 roots, 178 KB; `https_get.exe` is
560 KB in total).

TLS 1.3 is not optional any more: some services have dropped 1.2 (the
public OSRM router is one), and a 1.3 server with an RSA certificate signs
with RSA-PSS, so both are on. 1.3 pulls in mbedTLS's PSA crypto core, which
is why `mbedtls_ce_init()` must be called once before anything else.

```sh
cd Devkit
CEGCC=/opt/cegcc-arm make mbedtls https_get tunnel
```

Using it in your own code: include `lib/mbedtls/include`, define
`MBEDTLS_CONFIG_FILE='"mbedtls_config_ce.h"'`, link
`bin/libmbedtls_ce.a -lws2`. Open the socket yourself (`ws2.dll`, as on any
Windows), hand `send`/`recv` to `mbedtls_ssl_set_bio`, give the parsed
`ca_bundle_pem` to `mbedtls_ssl_conf_ca_chain` and set the host name with
`mbedtls_ssl_set_hostname`; `samples/https_get/https_get.c` is the complete
pattern in 400 lines; `navclient/net.c` is the same with keep-alive
connections shared between threads.

Testing it in the emulator, which has no network card: `sertun.exe` runs in
the guest and turns `COM3:` into an HTTP CONNECT proxy on
`127.0.0.1:8443`; `tunnel.py` sits on the other end of that UART
(`127.0.0.1:5557`) and opens the real TCP connections, directly or through
the proxy in `$HTTPS_PROXY`. Any program that can use a proxy gets the
internet this way. Up to eight connections share the line, and
`tunnel.py --forward 8080:8080` goes the other way: a port on the host
that reaches a server listening in the guest.

```sh
Emulator/start-vw.sh --resume vw                            # or a fresh boot
python3 Devkit/tunnel.py &                                  # host end of COM3:
python3 Devkit/deploy.py run "\\My Flash Disk\\dev\\sertun.exe"   # guest end (COM3: 8443)
python3 Devkit/deploy.py run "\\My Flash Disk\\dev\\https_get.exe" --wait 60 -- \\
    https://www.howsmyssl.com/a/check --proxy 127.0.0.1:8443 --quiet
python3 Devkit/deploy.py get "\\My Flash Disk\\dev\\https_get.log" https_get.log
python3 Devkit/deploy.py get "\\My Flash Disk\\dev\\https_get.out" check.json
```

Results from the emulator (Compact 7, Cortex-A15 emulated by TCG):

| Site | Chain | Negotiated |
|---|---|---|
| www.howsmyssl.com | Let's Encrypt, RSA | TLS 1.3, CHACHA20-POLY1305-SHA256 |
| router.project-osrm.org (1.3 only) | Let's Encrypt, ECDSA P-384 | TLS 1.3, AES-256-GCM-SHA384 |
| nominatim.openstreetmap.org | RSA, PSS signature | TLS 1.3, CHACHA20-POLY1305-SHA256 |
| tile.openstreetmap.org | | TLS 1.3, CHACHA20-POLY1305-SHA256 |
| api.mapbox.com, api.tomtom.com | | TLS 1.3 |
| www.google.com (with the 1.2-only build) | Google Trust Services, ECDSA P-256 | TLS 1.2, ECDHE-ECDSA-AES128-GCM |

All chains verified against the built-in roots. A handshake takes 0.25 to
0.45 s of host time here; guest-side timings are not trustworthy because
this image's clock leaps ahead under QEMU (see the emulator README), which
is also why the earlier figures of several seconds for ECDSA were wrong.
Expect more on the device's 400 MHz ARM1176, so keep connections open
(HTTP keep-alive) rather than handshaking per request. The sample writes
`https_get.log` next to itself with the chain, timings and any verify
failure, and shows the result in a MessageBox unless `--quiet`.

![https_get in the emulator](../Emulator/screenshot-https-get.png)

`--cafile FILE` swaps the built-in roots (a corporate TLS-inspecting proxy,
or a private CA for your own relay), `--insecure` reports but does not
enforce verification, `--debug 1..4` dumps the handshake into the log. The
clock matters: certificate validity is checked against `time()`, and the
device sets its clock from GPS.

On the device the same binary talks to the real network: the Bluetooth
tether to the phone shows up as a network adapter (`GRM_Miniport1`, with
an address from the phone's hotspot), and `https_get.exe https://...` with
no `--proxy` goes straight out through winsock. Measured on a real unit,
that link carries only about 1.35 KB/s.

## Navigation client

`make navclient` builds `bin/NavClient/`, an app folder for the device's
`Apps` directory: an offline vector map built from OpenStreetMap, routes
from an OSRM or Mapbox compatible service, turn-by-turn guidance with
lanes, road shields and voice in the style of the phone navigation apps,
and destinations typed on the screen with suggestions. It talks
to the services directly over TLS, with no server of your own. Everything
about it, including what has and has not been verified, is in
[navclient/README.md](navclient/README.md).

![Lane guidance in the navigation client](../Emulator/screenshot-nav-berlin-lanes.png)

## Talking to the VW apps (AppCom)

The shell, Navigon and the phone app exchange UDP datagrams on loopback;
[docs/appcom.md](../docs/appcom.md) documents the wire format, the ports,
the messages seen in the emulator and, verified end to end, the message
that makes Navigon navigate to an address:

```sh
python3 Devkit/deploy.py run "\\My Flash Disk\\dev\\acsend.exe" --wait 5 -- \
    27011 27017 12 [ i:0 s:Hotel+Adlon s:Unter+den+Linden s:77 s:Berlin s:10117 s:DEU _ ]
```

`make tools` builds the probes; `build-navigon.sh` puts them on the
emulator disk with the rest of `bin/`.

## Where to go from here

The emulator README lists the device-side interfaces an app will want:
AppCom (how the VW shell launches and talks to apps), the vehicle-data
shared memory written by `VwCommunicationExe`, `HWLHardwareLayer.dll` for
brightness/power/cradle, and the Bluetooth stack behind `BTCore.exe`. Small
wrapper libraries for those, built with this toolchain and tested in the
emulator, are the next layer.
