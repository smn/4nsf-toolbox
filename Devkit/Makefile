# Builds the samples and the deploy agent for Windows CE ARM with CeGCC.
#
#   make                 everything into Devkit/bin/
#   make hello agent     selected targets
#   CEGCC=/opt/cegcc-arm make      native toolchain instead of Docker
#   make deploy          copy bin/*.exe into the running emulator (needs ceagent on COM1:)
#
# Flags: _WIN32_WCE=0x600 selects the CE 6 API surface in the headers (the
# device runs CE 6.0; the emulator CE 7). -static keeps libgcc/libstdc++
# inside the binary, the device has no GCC runtime DLLs. The subsystem
# (9 = WINDOWS_CE_GUI) and the WinMainCRTStartup entry are the toolchain's
# defaults.
TOOL   := $(dir $(lastword $(MAKEFILE_LIST)))cegcc.sh
CC     := $(TOOL) arm-mingw32ce-gcc
CXX    := $(TOOL) arm-mingw32ce-g++
STRIP  := $(TOOL) arm-mingw32ce-strip
AR     := $(TOOL) arm-mingw32ce-ar
CFLAGS := -O2 -Wall -D_WIN32_WCE=0x600 -DUNICODE -D_UNICODE
LDFLAGS := -static -Wl,--image-base,0x10000
BIN    := bin

all: hello hellocpp agent ports tunnel tools

# --- mbedTLS (TLS 1.2 client) -------------------------------------------
# Sources are fetched by lib/fetch-mbedtls.sh (not committed); configured by
# lib/mbedtls_config_ce.h; lib/mbedtls_ce.c supplies entropy and the clock.
MBEDTLS_DIR := lib/mbedtls
MBEDTLS_SRC := $(wildcard $(MBEDTLS_DIR)/library/*.c) lib/mbedtls_ce.c
MBEDTLS_OBJ := $(patsubst %.c,$(BIN)/mbedtls-obj/%.o,$(notdir $(MBEDTLS_SRC)))
# the device's processor is an ARM1176 (ARMv6): the big-number code of mbedTLS
# has a faster multiply for it, and a TLS handshake is all big-number work.
# Only mbedTLS and the programs that use it are built this way.
# -mno-unaligned-access is required with it: from ARMv6 on GCC assumes words
# may be stored at odd addresses, and Windows CE raises a misalignment
# exception for that (the device's ErrorReporter then resets the unit).
MBEDTLS_ARCH := -march=armv6 -mtune=arm1176jzf-s -mno-unaligned-access
MBEDTLS_CFLAGS := $(MBEDTLS_ARCH) -I$(MBEDTLS_DIR)/include -I$(MBEDTLS_DIR)/library -Ilib \
                  -DMBEDTLS_CONFIG_FILE='"mbedtls_config_ce.h"'
MBEDTLS_LIB := $(BIN)/libmbedtls_ce.a

# the wildcard above is evaluated when make starts, so fetch first and build
# the library in a sub-make that sees the sources
mbedtls:
	@lib/fetch-mbedtls.sh
	@$(MAKE) --no-print-directory $(MBEDTLS_LIB)

$(BIN)/mbedtls-obj:
	mkdir -p $(BIN)/mbedtls-obj

$(BIN)/mbedtls-obj/%.o: $(MBEDTLS_DIR)/library/%.c lib/mbedtls_config_ce.h lib/threading_alt.h | $(BIN)/mbedtls-obj
	$(CC) $(CFLAGS) $(MBEDTLS_CFLAGS) -c -o $@ $<

$(BIN)/mbedtls-obj/mbedtls_ce.o: lib/mbedtls_ce.c lib/mbedtls_config_ce.h lib/threading_alt.h | $(BIN)/mbedtls-obj
	$(CC) $(CFLAGS) $(MBEDTLS_CFLAGS) -c -o $@ $<

$(MBEDTLS_LIB): $(MBEDTLS_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

# Mozilla CA roots as a C array (lib/pem2c.py)
$(BIN)/ca_bundle.c: lib/cacert.pem lib/pem2c.py | $(BIN)
	python3 lib/pem2c.py $< $@

https_get:
	@lib/fetch-mbedtls.sh
	@$(MAKE) --no-print-directory $(BIN)/https_get.exe

$(BIN)/https_get.exe: samples/https_get/https_get.c $(BIN)/ca_bundle.c $(MBEDTLS_LIB) | $(BIN)
	$(CC) $(CFLAGS) $(MBEDTLS_CFLAGS) $(LDFLAGS) -o $@ samples/https_get/https_get.c $(BIN)/ca_bundle.c $(MBEDTLS_LIB) -lws2
	$(STRIP) $@

# serial TCP tunnel: the emulator has no NIC, sertun.exe is a CONNECT proxy on
# 127.0.0.1:8443 that relays through COM3: to tunnel.py on the host
tunnel: $(BIN)/sertun.exe

$(BIN)/sertun.exe: tunnel/sertun.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< -lws2
	$(STRIP) $@

# --- navclient: serverless turn-by-turn navigation --------------------------
# bin/NavClient/ is the folder to copy into \My Flash Disk\Apps on the device
NAV := navclient
NAV_SRC := $(NAV)/main.c $(NAV)/util.c $(NAV)/net.c $(NAV)/tiles.c $(NAV)/gps.c $(NAV)/voice.c \
           $(NAV)/search.c $(NAV)/httpd.c $(NAV)/share.c $(NAV)/appcom.c $(NAV)/link.c $(NAV)/vmap.c $(NAV)/places.c $(NAV)/traffic.c $(NAV)/json.c $(NAV)/route.c $(NAV)/guide.c $(NAV)/gfx.c
NAV_OUT := $(BIN)/NavClient

navclient:
	@lib/fetch-mbedtls.sh
	@lib/fetch-stb.sh
	@$(MAKE) --no-print-directory $(NAV_OUT)/navclient.exe navclient-files

$(NAV_OUT):
	mkdir -p $(NAV_OUT)

$(NAV_OUT)/navclient.exe: $(NAV_SRC) $(NAV)/nav.h $(NAV)/navcore.h $(NAV)/gfx.h $(BIN)/ca_bundle.c $(MBEDTLS_LIB) | $(NAV_OUT)
	$(CC) $(CFLAGS) -Wno-format-truncation -Wno-stringop-truncation $(MBEDTLS_CFLAGS) -Ilib/stb $(LDFLAGS) -o $@ $(NAV_SRC) $(BIN)/ca_bundle.c $(MBEDTLS_LIB) -lws2 -liphlpapi
	$(STRIP) $@

navclient-files: $(NAV_OUT)/voice/arrive.wav | $(NAV_OUT)
	cp $(NAV)/navclient.ini $(NAV)/NgAppInfo.xml $(NAV)/icon_navclient-app.png $(NAV_OUT)/

# the voice clips are rendered once; "make navclient-voice" renders them again,
# e.g. PIPER_MODEL=en_GB-alba-medium.onnx make navclient-voice for the neural voice
$(NAV_OUT)/voice/arrive.wav: | $(NAV_OUT)
	@if [ -n "$$PIPER_MODEL" ] || command -v espeak-ng >/dev/null; then $(NAV)/mkvoice.sh $(NAV_OUT)/voice; \
	 else echo "no voice clips: install espeak-ng, or set PIPER_MODEL (see navclient/mkvoice.sh)"; fi

navclient-voice: | $(NAV_OUT)
	$(NAV)/mkvoice.sh $(NAV_OUT)/voice

# the portable core (JSON, route, guidance) on the host, against a live OSRM route,
# and a picture of the pictograms and cards (PPM) to judge the drawing code
navclient-test:
	$(NAV)/test/run.sh
	cc -O1 -g -Wall -fsanitize=address,undefined -o $(BIN)/share_test $(NAV)/share.c $(NAV)/test/share_test.c -lm
	$(BIN)/share_test
	cc -O1 -Wall -o $(BIN)/gfx_test $(NAV)/gfx.c $(NAV)/test/gfx_test.c -lm
	$(BIN)/gfx_test $(BIN)/gfx_test.ppm
	@echo "drawing sample: $(BIN)/gfx_test.ppm"

# small guest utilities: AppCom UDP spy, kill-by-window
tools: $(BIN)/acspy.exe $(BIN)/pskill.exe $(BIN)/acsend.exe

$(BIN)/acspy.exe: tools/acspy.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< -lws2
	$(STRIP) $@

$(BIN)/acsend.exe: tools/acsend.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< -lws2
	$(STRIP) $@

$(BIN)/pskill.exe: tools/pskill.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) $@

hello: $(BIN)/hello.exe
hellocpp: $(BIN)/hellocpp.exe
agent: $(BIN)/ceagent.exe

$(BIN):
	mkdir -p $(BIN)

$(BIN)/hello.exe: samples/hello/hello.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) $@

$(BIN)/hellocpp.exe: samples/hello/hellocpp.cpp | $(BIN)
	$(CXX) $(CFLAGS) -std=gnu++17 $(LDFLAGS) -o $@ $<
	$(STRIP) $@

$(BIN)/ceagent.exe: agent/ceagent.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) $@

# extra serial ports for the emulator: polled PL011 driver + registration tool
ports: $(BIN)/pl011poll.dll $(BIN)/addport.exe

$(BIN)/pl011poll.dll: drivers/pl011poll/pl011poll.c | $(BIN)
	$(CC) $(CFLAGS) -shared -static -o $@ $<
	$(STRIP) $@

$(BIN)/addport.exe: drivers/pl011poll/addport.c | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) $@

# push everything to \My Flash Disk\dev in the emulator and run hello
deploy: all
	python3 deploy.py push $(BIN)/hello.exe $(BIN)/hellocpp.exe "\\My Flash Disk\\dev" --run --wait 10

clean:
	rm -rf $(BIN)

.PHONY: all hello hellocpp agent ports mbedtls https_get tunnel tools navclient navclient-files navclient-voice navclient-test deploy clean
