# Host-side checks for LeafDash. Run from the repo root:
#
#   make -C test            syntax + distance simulation (no extra downloads)
#   make -C test syntax     every firmware source compiles against the host shims
#   make -C test sim        trip distance simulation (odometer steps, wheel speed)
#   make -C test import     backup and Leaf Spy import, merging, power cuts
#   make -C test ui         e-paper layout test (needs Adafruit GFX, see below)
#   make -C test ui-lcd     color LCD layout test, landscape and portrait
#   make -C test snapshots  README pictures of the e-paper screens
#   make -C test snapshots-lcd  README pictures of the color LCD screens
#   make -C test web        web page screenshots against a mock LeafDash
#   make -C test readme-web README pictures of the web pages
#
# The shims in shims/ stand in for Arduino, NimBLE, WiFi, LittleFS and NVS,
# just enough to compile the sources and run the trip logic on a computer.
# They don't talk to hardware: anything about the car or the radio still
# needs a real build and a drive.

SRC   := ../src
BUILD := build
CXX   ?= g++
FLAGS := -std=gnu++17 -DBOARD_CROWPANEL_213=1 -Ishims -I$(SRC)

# The layout test draws with the real Adafruit GFX library. After one
# `pio run -e crowpanel213` it's in .pio/libdeps; or point GFX_DIR at a clone
# of github.com/adafruit/Adafruit-GFX-Library.
GFX_DIR ?= ../.pio/libdeps/crowpanel213/Adafruit GFX Library

.PHONY: all syntax sim import ui ui-lcd snapshots snapshots-lcd web readme-web clean
all: syntax sim import

syntax:
	@fail=0; for f in $(SRC)/*.cpp; do \
	  case $$f in */ui_epd.cpp|*/ui_oled.cpp|*/ui_lcd.cpp) continue;; esac; \
	  $(CXX) $(FLAGS) -fsyntax-only $$f || fail=1; \
	done; \
	if [ $$fail = 0 ]; then echo "syntax: all sources compile"; else exit 1; fi

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/sim_distance: sim_distance.cpp $(SRC)/trip.cpp $(SRC)/storage.cpp $(SRC)/clock.cpp $(SRC)/metrics.cpp $(SRC)/soccurve.cpp $(SRC)/*.h | $(BUILD)
	$(CXX) $(FLAGS) -O1 -w -o $@ sim_distance.cpp $(SRC)/trip.cpp $(SRC)/storage.cpp $(SRC)/clock.cpp $(SRC)/metrics.cpp $(SRC)/soccurve.cpp

sim: $(BUILD)/sim_distance
	LEAFDASH_QUIET=1 ./$(BUILD)/sim_distance

$(BUILD)/import_test: import_test.cpp $(SRC)/backup.cpp $(SRC)/storage.cpp $(SRC)/soccurve.cpp $(SRC)/*.h | $(BUILD)
	$(CXX) $(FLAGS) -O1 -w -o $@ import_test.cpp $(SRC)/backup.cpp $(SRC)/storage.cpp $(SRC)/soccurve.cpp

# LEAFSPY=file also runs a real Leaf Spy export through the import (don't commit it: it has part of the VIN).
import: $(BUILD)/import_test
	LEAFDASH_QUIET=1 ./$(BUILD)/import_test $(LEAFSPY)

$(BUILD)/ui_overlap: ui_overlap.cpp $(SRC)/ui_epd.cpp $(SRC)/metrics.cpp $(SRC)/*.h | $(BUILD)
	@test -f "$(GFX_DIR)/Adafruit_GFX.cpp" || { echo "Adafruit GFX not found at '$(GFX_DIR)'. Run 'pio run -e crowpanel213' once, or set GFX_DIR."; exit 1; }
	$(CXX) -std=gnu++17 -w -DARDUINO=200 -DBOARD_CROWPANEL_213=1 -Iepd -I"$(GFX_DIR)" -I$(SRC) \
	  -o $@ ui_overlap.cpp "$(GFX_DIR)/Adafruit_GFX.cpp" $(SRC)/metrics.cpp

ui: $(BUILD)/ui_overlap
	cd $(BUILD) && ./ui_overlap

# Color LCD (Waveshare C6): lcd/ adds a few stand-ins on top of epd/.
$(BUILD)/ui_lcd: lcd_layout.cpp $(SRC)/ui_lcd.cpp $(SRC)/metrics.cpp $(SRC)/*.h lcd/*.h | $(BUILD)
	$(CXX) -std=gnu++17 -O1 -w -DARDUINO=200 -DBOARD_WAVESHARE_C6_147=1 -Ilcd -Iepd -I$(SRC) \
	  -o $@ lcd_layout.cpp $(SRC)/metrics.cpp

ui-lcd: $(BUILD)/ui_lcd
	cd $(BUILD) && ./ui_lcd

# README pictures of the e-paper screens -> docs/images/screen_*.png (needs Python Pillow)
$(BUILD)/ui_snapshots: ui_snapshots.cpp $(SRC)/ui_epd.cpp $(SRC)/metrics.cpp $(SRC)/*.h | $(BUILD)
	@test -f "$(GFX_DIR)/Adafruit_GFX.cpp" || { echo "Adafruit GFX not found at '$(GFX_DIR)'. Run 'pio run -e crowpanel213' once, or set GFX_DIR."; exit 1; }
	$(CXX) -std=gnu++17 -w -DARDUINO=200 -DBOARD_CROWPANEL_213=1 -Iepd -I"$(GFX_DIR)" -I$(SRC) \
	  -o $@ ui_snapshots.cpp "$(GFX_DIR)/Adafruit_GFX.cpp" $(SRC)/metrics.cpp

snapshots: $(BUILD)/ui_snapshots
	cd $(BUILD) && ./ui_snapshots && python3 ../../tools/pbm_to_png.py screen_*.pbm --out ../../docs/images

# README pictures of the color LCD screens -> docs/images/lcd_*.png (needs Python Pillow)
snapshots-lcd: $(BUILD)/ui_lcd
	cd $(BUILD) && ./ui_lcd readme && python3 ../../tools/ppm_to_png.py lcd_readme_*.ppm --out ../../docs/images

# Needs Python 3 with Playwright (pip install playwright; playwright install chromium).
web:
	cd web && python3 run_screenshots.py

# README pictures of the web pages -> docs/images/web_*.png (Playwright)
readme-web:
	cd web && python3 readme_shots.py

clean:
	rm -rf $(BUILD)
