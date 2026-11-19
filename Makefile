CC      ?= clang
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter
ARCHS   := -arch arm64 -arch x86_64
BUILD   := build
DRIVER  := $(BUILD)/ClearlyMic.driver
HAL_DIR := /Library/Audio/Plug-Ins/HAL
APP     := $(BUILD)/Clearly.app

DSP_SRC := dsp/fft.c dsp/resampler.c dsp/features.c dsp/gmm.c dsp/voiceprint.c dsp/processor.c dsp/extract.c
WEIGHTS := $(BUILD)/extract_weights.h
CLI_SRC := cli/main.c cli/common.c cli/web.c cli/devices.c cli/engine.c cli/wav.c cli/config.c cli/tuning.c
FRAMEWORKS := -framework CoreAudio -framework CoreFoundation
APP_SRC := app/main.m app/graph.m app/enroll.m app/settings.m app/prefs.m
APP_LIB_SRC := $(DSP_SRC) cli/common.c cli/devices.c cli/engine.c cli/wav.c cli/config.c cli/tuning.c
APP_FRAMEWORKS := $(FRAMEWORKS) -framework AppKit -framework AVFoundation -framework ServiceManagement -framework UniformTypeIdentifiers

.PHONY: all driver cli app lib test e2e web install uninstall install-app clean

all: driver cli

driver: $(DRIVER)/Contents/MacOS/ClearlyMic

$(DRIVER)/Contents/MacOS/ClearlyMic: driver/ClearlyDriver.c driver/Info.plist shared/clearly_ids.h
	@mkdir -p $(DRIVER)/Contents/MacOS
	cp driver/Info.plist $(DRIVER)/Contents/Info.plist
	$(CC) $(CFLAGS) $(ARCHS) -bundle -o $@ driver/ClearlyDriver.c $(FRAMEWORKS)
	codesign --force --sign - --timestamp=none $(DRIVER)

cli: $(BUILD)/clearly

$(BUILD)/web_index.h: cli/web/index.html
	@mkdir -p $(BUILD)
	cd cli/web && xxd -i index.html > ../../$@

$(WEIGHTS): dsp/extract_weights.bin
	@mkdir -p $(BUILD)
	cd dsp && xxd -i extract_weights.bin > ../$@

$(BUILD)/clearly: $(DSP_SRC) $(CLI_SRC) $(BUILD)/web_index.h $(WEIGHTS) $(wildcard dsp/*.h cli/*.h shared/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -o $@ $(DSP_SRC) $(CLI_SRC) $(FRAMEWORKS) -lm

$(BUILD)/test_dsp: tests/test_dsp.c $(DSP_SRC) $(wildcard dsp/*.h) $(WEIGHTS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -o $@ tests/test_dsp.c $(DSP_SRC) -lm

app: $(APP)/Contents/MacOS/Clearly

$(APP)/Contents/MacOS/Clearly: $(APP_SRC) $(wildcard app/*.h) app/Info.plist $(APP_LIB_SRC) $(WEIGHTS) $(wildcard dsp/*.h cli/*.h shared/*.h) $(BUILD)/clearly driver
	@mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources
	cp app/Info.plist $(APP)/Contents/Info.plist
	$(CC) $(CFLAGS) -I$(BUILD) -fobjc-arc -mmacosx-version-min=13.0 $(ARCHS) -o $@ $(APP_SRC) $(APP_LIB_SRC) $(APP_FRAMEWORKS) -lm
	cp $(BUILD)/clearly $(APP)/Contents/Resources/clearly
	rm -rf $(APP)/Contents/Resources/ClearlyMic.driver
	cp -R $(DRIVER) $(APP)/Contents/Resources/
	codesign --force --deep --sign - --timestamp=none $(APP)

install-app: app
	rm -rf /Applications/Clearly.app
	cp -R $(APP) /Applications/
	@echo "installed /Applications/Clearly.app"

lib: $(BUILD)/libclearly_dsp.dylib

$(BUILD)/libclearly_dsp.dylib: $(DSP_SRC) $(wildcard dsp/*.h) $(WEIGHTS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I$(BUILD) -dynamiclib -o $@ $(DSP_SRC) -lm

test: $(BUILD)/test_dsp
	./$(BUILD)/test_dsp

e2e: cli
	./tests/e2e.sh

web: cli
	./$(BUILD)/clearly web

install: driver
	sudo rm -rf $(HAL_DIR)/ClearlyMic.driver
	sudo cp -R $(DRIVER) $(HAL_DIR)/
	sudo killall -9 coreaudiod
	@echo "installed; coreaudiod restarted"

uninstall:
	sudo rm -rf $(HAL_DIR)/ClearlyMic.driver
	sudo killall -9 coreaudiod

clean:
	rm -rf $(BUILD)
