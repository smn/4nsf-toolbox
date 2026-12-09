# 4NSF toolbox
Welcome to the Toolbox for the Garmin 4NSF, also known as Navigon 70/71 and VW/Seat/Skoda PID! Here you'll find a collection of applications, tools and information designed for customization and troubleshooting of your device. Feel free to explore!

![image](https://github.com/jilleb/4nsf-toolbox/assets/8352494/95782f95-06b3-440a-8cdf-1f24e532657b)

This repository is there to add some extra flair to your GarminNavigon device, but it's essential to tread carefully. Messing around with the operating system or other files could potentially lead to unintentional mishaps, and nobody wants a bricked device. So, have fun exploring the enhanced features, but proceed with caution. Make sure you've backed up your device before diving into the exciting world of customization. If you're unsure about anything, feel free to reach out via the [Issues section](https://github.com/jilleb/4nsf-toolbox/issues). Happy tinkering, and may your device stay as lively as ever!

## Emulator

Want to try the device's software, or your own, without a device? The [Emulator](Emulator/README.md) folder boots a Windows Embedded Compact ARM virtual machine in QEMU and can load the complete VW "maps + more" software into it from Volkswagen's own update package: the VW shell, Navigon MobileNavigator with a working map and an emulated GPS receiver, and the phone app. Nothing from the device or the package is committed; the scripts rebuild everything.

![Navigon running in QEMU](Emulator/screenshot-navigon-map.png)

```sh
Emulator/run-emulator.sh            # generic CE VM with the Apps folder attached
Emulator/build-navigon.sh           # one-time: download the VW package, build the disk
Emulator/run-emulator.sh --navigon  # the full VW environment
```

The [Devkit](Devkit/README.md) folder adds a Windows CE cross-compiler (CeGCC, Docker image or native), C and C++ samples, and a deploy agent so your own programs reach the emulator or a device with one command. It also builds mbedTLS for the platform, with an `https_get` sample that fetches modern-TLS sites with certificate verification (the device's own TLS stops at 1.0), and a serial tunnel that gives the emulator internet access. [Devkit/navclient](Devkit/navclient/README.md) is an online turn-by-turn navigation app built with it: routing, search and traffic straight from web services over the phone's data link, an offline vector map, guidance and voice on the device. [docs/appcom.md](docs/appcom.md) describes the UDP protocol the VW apps use among themselves, including the message that tells Navigon to navigate to an address.

Everything runs on a stock `qemu-system-arm`; one optional convenience, restoring VM snapshots for a few-seconds restart, needs a one-line QEMU patch that the Emulator folder carries with a build script ([details](Emulator/README.md#vm-snapshots)).

The folder also documents what was needed to get there (hidden-flash pairing, loader and timer quirks, the software map renderer) and ships the tooling used: a mouse-driven VNC controller, an NMEA GPS feeder, a Windows CE API tracer on QEMU's gdbstub, PE patching and stub-DLL generators, and small in-guest test programs. See [Emulator/README.md](Emulator/README.md) for the details and the current limits (no vehicle data, Bluetooth or GL ES yet).

## Online navigation

[Devkit/navclient](Devkit/navclient/README.md) is a new navigation app for the device: routes, address search and traffic warnings come straight from web services over the phone's data link, the map is drawn from one offline file built from OpenStreetMap, and the guidance and the voice run on the device. There is no server in between and nothing to install on the phone; a destination is typed on the screen with suggestions, or picked from recent places and favourites. These pictures are from a drive across Berlin in the emulator, Alexanderplatz to the Olympiastadion (14 km, 27 steps):

<p>
<img src="Emulator/screenshot-nav-berlin-start.png" width="49%" alt="Guidance starts on Alexanderstraße: a U-turn with its lanes">
<img src="Emulator/screenshot-nav-berlin-overview.png" width="49%" alt="Route overview from Alexanderplatz to the Olympiastadion">
</p>
<p>
<img src="Emulator/screenshot-nav-berlin-lanes.png" width="49%" alt="Unter den Linden: road shield and lane guidance for the turn into Wilhelmstraße">
<img src="Emulator/screenshot-nav-berlin-roundabout.png" width="49%" alt="The Großer Stern roundabout, second exit">
</p>
<p>
<img src="Emulator/screenshot-nav-berlin-then.png" width="49%" alt="Steubenplatz: lanes and the turn that follows">
<img src="Emulator/screenshot-nav-berlin-steps.png" width="49%" alt="The instruction list">
</p>
<p>
<img src="Emulator/screenshot-nav-berlin-night.png" width="49%" alt="Night colours">
<img src="Emulator/screenshot-nav-berlin-arrived.png" width="49%" alt="Arrived at the Olympiastadion">
</p>

```sh
Emulator/start-vw.sh --nav                                          # boot, tunnel, client
python3 Emulator/tools/nmea.py --lat 52.52286 --lon 13.41449 &      # the car stands on Alexanderstraße
curl "http://127.0.0.1:8080/nav?q=Olympiastadion+Berlin"            # set a destination from a script
```

It runs on a real unit in a car. The unit's data link turned out to carry only about 1.35 KB/s, for a reason not yet found, which is why the map is offline; [the README](Devkit/navclient/README.md#on-the-device) lists what was measured there and what is still untested.

## Hardware notes

[docs/hardware.md](docs/hardware.md) collects what the firmware reveals about the device: Cartesio+ SoC, CSR BlueCore 5 Bluetooth (classic only), a Mentor MUSB OTG USB controller that the boot loader already drives in host mode, the unsigned boot chain with its SD-card recovery and live-boot modes, and the hidden-flash layout.

## Apps

Additional apps add new features to the device. The following apps are available in the repository.

### How to install?
1. Connect your device to your computer via USB.
2. Open the device storage on your computer.
3. Copy the desired app folder from the "Apps" directory to the Apps folder in the main root of your Navigon device.
4. Safely eject your Navigon device from your computer.
5. Restart your device if necessary.
6. Find the new app in the Apps drawer of your device.

#### Explorer
Explorer is the Windows Explorer application that provides direct access to the operating system of your device. Easily navigate through files and folders to manage and organize your content. After starting the app, you will have a taskbar at the bottom of the screen, which you can use to start various apps and functions within Windows. This app isn't really a new app but a shortcut to the explorer.exe in the Windows folder.

#### GarminTestMode
GarminTestMode is a test application developed by Garmin. This application allows you to perform various tests on your device, ensuring its functionality and performance. This isn't really a new application but a shortcut to the garmintestmode.exe in the Windows folder.

#### VWPaint
VWPaint is a notepad application designed for quick and easy note-taking on your Navigon device. Jot down important information, reminders, or anything you need to remember on the go. This app was originally distributed with VW firmwares and wasn't included in Seat and Skoda distributions. 

#### TotalCommander
TotalCommander is a powerful file management application that provides a user-friendly interface for efficient file and folder operations. This specific version came from digital-eliteboard.com and is not developed by me, but I made a shortcut for it so it would work with the 4NSF menus. 

#### VWBeamlight
VWBeamlight is an app that adds a high beam animation to the screen of your device. This app was originally distributed with VW firmwares and wasn't included in Seat and Skoda distributions. 


## Related work

[mrnfrancesco/4nsf-devkit](https://github.com/mrnfrancesco/4nsf-devkit) is a separate development kit for the same unit, with its own notes on the system (applications, car interface, media and audio). Worth reading alongside this repository.
