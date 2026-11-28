# AppCom: how the VW apps talk to each other, and how to make Navigon navigate

The applications on the 4NSF ("maps + more": the VW shell, Navigon,
the Bluetooth phone app, media player, picture viewer, manual reader) do not
share a process; they talk over a small UDP protocol on the loopback
interface that Navigon's SDK calls **AppCom** (`NgAppCom.dll` /
`ACAppCom.dll`). This document is the result of probing it in the emulator
with the tools in `Devkit/tools/`: the wire format, the message IDs that
were seen, and the one message that matters most for a companion: **message
12, sub-command 0, starts navigation to an address.**

![Navigon after receiving message 12/0 for Unter den Linden 1, Berlin](../Emulator/screenshot-appcom-myroutes.png)

## Participants and ports

Every app carries an `NgAppCom.xml` (next to its exe) that lists all
applications, their executables, window class names, groups and UDP ports.
The ports are the same in every copy:

| Application (`Name=`) | Exe | Port | Groups |
|---|---|---|---|
| MobileNavigator | NAVIGON\navigon.exe | 27011 | Bluetooth, Volume, Settings, StatusIndicators, Temperature |
| Bluetooth | BT\PhoneApplication.exe | 27015 | Bluetooth, Volume, Settings, StatusIndicators, Temperature |
| ManualReader | ManualReader\ManualReader.exe | 27016 | |
| VwUserShell | VWUserShell\VwUserShell.exe | 27017 | Bluetooth, Settings, Volume, StatusIndicators |
| MMPMediaPlayer | MediaPlayer\MediaPlayer.exe | 27018 | Settings, Volume, StatusIndicators, Temperature |
| MMPPictureViewer | PictureViewer\PictureViewer.exe | 27019 | Settings, StatusIndicators, Volume, Temperature |
| VolumeUI | NAVIGON\VolumeUI.exe | 27021 | Settings |

`SendMessageToApp(name)` sends one datagram to that app's port,
`SendMessageToGroup(group)` to every member, `BroadcastMessage` to all.
`StartApplication(name)` runs the exe from the table if `FindWindow` on the
class name fails, so an app does not need to be running to be addressed.

Third-party apps join the same table: `CACApplicationLayer::Initialize`
also scans `\My Flash Disk\Apps\*\NgAppInfo.xml` (the ManualReader in this
repository's `Apps/` is the example: `Port 27103`, `IsVisible`, `IconName`,
`AppNamesFile`). An app registered that way is a first-class AppCom
participant and can be listed by the shell.

## Wire format

One UDP datagram per message, little-endian throughout:

```
u32  ticket        0 for a plain message; sync requests carry a counter
u32  sender_port   the sender's own port from the table (used to route answers)
variant            List[ Int(message_id), payload... ]
```

A variant is `u32 type` followed by its data:

| type | meaning | data |
|---|---|---|
| 4 | List | `u32 count`, then `count` variants |
| 6 | Binary | `u32 length`, `length` bytes, zero padding to a multiple of 4 |
| 8 | Int | `i32` |

Strings are Binary fields holding UTF-8 without a terminator (the library's
own log prints them as UTF-16, which is why they look like CJK garbage in
`MobileNavigator_Log.txt`). `CACVariant` also knows Int64, Float, Pair,
Point and Rectangle, but none appeared on the wire; their type numbers are
not confirmed. Message payloads are either one bare variant (`[20, 0]`) or,
for messages with several fields, one nested list (`[37, [4, "VwUserShell"]]`).
A sync request (`SendSyncMessageToApp`) appends `Int(ticket)` and
`Int(sender_port)` to the root list and the answer repeats the same ticket.

Two things that make a datagram silently disappear: a Binary field that is
not padded to 4 bytes, and a root list whose first element is not
`Int(message_id)` (`IACMessage::ValidateData` checks exactly that). The
receiver only accepts message IDs it has registered with `RegisterMessage`
at startup; Navigon registers 0–8, 10–12, 14, 16, 18–21, 23, 28–31, 34, 39,
41, 43–46, 49, 51, 52 and a few SDK-internal ones.

`Devkit/tools/acdecode.py` parses this format from an `acspy.log` dump and
`Devkit/tools/acsend.c` builds it from command-line tokens.

## Message 12: an address for Navigon

Sent by the Bluetooth phone app when the user picks a contact's address
("Navigating to a contact from the phone book", manual §13.6.1). Layout:

```
[ 12, [ Int(action),
        Bin(name), Bin(street), Bin(house number), Bin(city), Bin(postal code),
        Bin(country, ISO 3166-1 alpha-3, e.g. "DEU"), Bin(region) ] ]
```

Empty strings are allowed (`Bin` with length 0). Navigon geocodes the
address against its map; the action selects what happens with it
(`navigon.exe` 0x4dba94 dispatches by ID, 0x4370a8 switches on the
action). Verified in the emulator with the Central Europe map and a GPS
feed at Wolfsburg:

| action | effect |
|---|---|
| 0 | **Start navigation**: geocodes, calculates the routes and shows the MyRoutes choice; picking one starts guidance |
| 1 | adds the address as a route point (no UI) |
| 2 | opens route planning with the address appended |
| 3 | back to the map / show route |
| 4 | "Parking close to destination" list for that address |
| 5–7 | nothing visible here (the manual lists charging-station searches in this menu) |
| 8 | "Save destination as" dialog (favourite) |
| 9 | nothing visible |
| 10 | ignored by Navigon's dispatcher |
| 11 | check the address: ambiguous → "Select instead" list, unknown → error dialog, exact match → nothing |

![Route planning after actions 0, 1 and 2 with the same address](../Emulator/screenshot-appcom-routepoints.png)

If the address is ambiguous Navigon asks the user to pick from candidates;
if it is unknown it shows "The address for this contact was not found in
the map database". After an error dialog is dismissed, Navigon hands the
screen back to the application named by `sender_port`, so a companion app
should put its own port there (or 27017 for the shell).

From the command line in the emulator (`acsend.exe` lives in
`\My Flash Disk\dev` after `build-navigon.sh`; `+` stands for a space):

```sh
python3 Devkit/deploy.py run "\\My Flash Disk\\dev\\acsend.exe" --wait 5 -- \
    27011 27017 12 [ i:0 s:Hotel+Adlon s:Unter+den+Linden s:77 s:Berlin s:10117 s:DEU _ ]
```

From your own program on the device it is ten lines of winsock: build the
bytes as above and `sendto` them to `127.0.0.1:27011`. In these tests
Navigon was in the foreground; whether it raises itself from the background
on action 0 was not checked (the shell's message 37 is how the apps ask for
the foreground).

## Other messages seen on the wire

Captured with `acspy.exe` between the shell and Navigon during start-up and
a navigation. Meanings are inferred from context, not from source.

| ID | direction | payload | meaning |
|---|---|---|---|
| 37 | all | `[[state, appname]]` | application lifecycle: shell sends `0`, then `4` for itself; Navigon answers `1` then `3` (running, foreground) |
| 48 | Navigon → StatusIndicators group | `[[1]]` | status indicator update |
| 2 | Settings group | `[[setting, value]]` | setting changed, e.g. `[2, "eng-GBR"]` language; `[[6]]`, `[[13]]`... are refresh notices |
| 10 | Navigon → Bluetooth/shell | `[[8, "eng-GBR", "", 0, 0]]`, `[[22, "", "", 0, 0]]` | language / state hand-over |
| 14 | Bluetooth ↔ Navigon (sync) | request `[[16, "", "", 31, 0]]`, answer `[[2, "", "", 0, 0]]` | phone-app ↔ navigation status query |
| 16 | Navigon → shell | `[6]`, `[7]` | Navigon state |
| 20 | shell → Navigon | `[0]` | |
| 22 | Navigon → shell | `[[2, "DEU", 0]]` | current country |
| 29 | Navigon → shell | `[[3, 1, 0, -1, -1]]` | sent when a route has been calculated (navigation state) |
| 31 | shell → Navigon | `[0]`, `[13]` | |
| 34 | shell → Temperature group | `[[0, "--.- °C"]]` | outside temperature as text |
| 40 | Navigon → shell | `[0]` | |
| 11011, 11012 | Navigon → groups SpeedInfoGps, PositionInfo | every second | GPS speed and position broadcast; join the group (NgAppInfo.xml) to receive it |

## Turning on the library's own log

Add to the `<AppCom>` root of the application's `NgAppCom.xml` (the element
text is the switch; the file name is `<AppName>_Log.txt` in the given
directory, so end the path with a backslash):

```xml
<AppComLogging>1</AppComLogging>
<AppComLogfilePath>\My Flash Disk\dev\</AppComLogfilePath>
```

The log lists every datagram sent and received with its message ID and a
`VARIANT:` dump of the payload. In the emulator it stopped growing after
about a thousand lines, so re-enable it per experiment.

## Tools

| | |
|---|---|
| `Devkit/tools/acspy.c` | transparent UDP proxy with hex dump: edit the target `<Port>` in the sender's `NgAppCom.xml` to point at it (e.g. 27111 for Navigon, 27117 for the shell) and run `acspy.exe 27111:27011 27117:27017`; log in `\acspy.log` |
| `Devkit/tools/acdecode.py` | decodes an `acspy.log` into `id=... payload=...` lines |
| `Devkit/tools/acsend.c` | `acsend.exe PORT FROMPORT ID [i:N s:text w:text _ [ ... ]]` sends one message |
| `Devkit/tools/pskill.c` | `pskill.exe WindowClass` terminates the process that owns the window, to restart an app after editing its XML |

The sender/receiver apps read `NgAppCom.xml` once at start, so after editing
a port the app has to be restarted (`pskill.exe VwUserShell` followed by
`launch-shell.exe`, or `pskill.exe "Mobile Navigator"` and the Navigation
tile).

## Where this came from

- Message layout: `PhoneApplication.exe`, class constructed at 0x1b16f0
  (`IACMessage(12)`, one int and seven strings at offsets 0xc…0x84),
  serialised at 0x1b17a8, sent from vtable slots 28/36 of the phone app's
  controller (functions 0x5ac0c and 0x5b298) to `"MobileNavigator"`.
- Navigon side: `RegisterMessage` calls at 0x381e1c, dispatcher 0x4dba94
  (jump table over IDs 0–52), message-12 handler 0x4370a8 (jump table over
  actions 0–11; each action builds Navigon-internal command objects; action
  0 ends in `CStartNavigationCmd`).
- Wire format: datagrams captured with `acspy`, cross-checked against
  `IACMessage::ValidateData` and the library's `VARIANT:` log lines.
- Field order: by trying permutations; the geocoder's "Select instead"
  list for a mis-ordered message shows which field it treated as the street.
