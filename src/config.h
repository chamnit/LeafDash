// LeafDash build-time settings.
// Most users never need to edit this file: Wi-Fi, battery size, units and
// logging are set on the setup web page (see README). Values here marked
// "default" are only what a brand-new board starts with.
#pragma once

// ---------- Dongle ----------
// Default. Leave empty to auto-find the dongle by name or by its BLE service.
// If auto-find picks the wrong device, open the serial monitor, find your
// dongle's address in the scan list, and paste it here, e.g. "aa:bb:cc:dd:ee:ff".
#define DONGLE_MAC ""

// Name fragments that count as a match (upper case). Checked before services.
#define DONGLE_NAME_HINTS { "VEEPEAK", "OBD", "ELM", "VLINK", "V-LINK" }

// ---------- Battery ----------
// Default capacity of a new pack, in Ah. Used to estimate SOH (state of health).
// 30 kWh AZE0 = 79 Ah (same value OVMS uses). 24 kWh = 66 Ah.
#define NEW_PACK_AH 79.0f

// Default time zone (POSIX). The setup page picks yours from your phone.
#define TZ_DEFAULT "UTC0"

// Default for the big number on the main page: 1 = pack kWh, 0 = SOC %.
#define BIG_KWH 0

// Wh per GID, to turn the car's GIDs into kWh. 77.5 is Leaf Spy's default
// (LeafSpy Help, Settings/Battery), so pack kWh matches what Leaf Spy shows;
// OVMS uses 80. Without GIDs, kWh is estimated from SOC x capacity (Ah) x
// PACK_NOMINAL_V. Only used for display: trips store raw GIDs.
#define WH_PER_GID 77.5f
#define PACK_NOMINAL_V 360.0f

// Battery current sign: the LBC reports discharge as negative, so flip it to
// make power out of the pack positive (confirmed in the car: with +1 the
// power bar ran backward). The scale (/1024) is still to be checked against Leaf Spy.
#define CURRENT_SIGN -1

// ---------- Board ----------
// Selected by the PlatformIO environment (BOARD_CROWPANEL_213 = 0 or 1).
// If you use the Arduino IDE, set it here instead.
#ifndef BOARD_CROWPANEL_213
#define BOARD_CROWPANEL_213 0
#endif
// Waveshare ESP32-C6-Touch-LCD-1.47 (color touch LCD). With both 0: the OLED build.
#ifndef BOARD_WAVESHARE_C6_147
#define BOARD_WAVESHARE_C6_147 0
#endif

// ---------- CrowPanel 2.13" e-paper (only used when BOARD_CROWPANEL_213 = 1) ----------
// Elecrow ships this board with one of two display controllers. 0 = detect at
// boot (by the BUSY pin's idle level), 1 = force SSD1680, 2 = force JD79661.
#define EPD_CONTROLLER 0
#define EPD_ROTATE_180 0         // 1 if the picture comes out upside down
#define EPD_MIRROR 0             // 1 if the picture comes out mirror-imaged (left-right)
#define EPD_INVERT 0             // 1 if the picture comes out white-on-black
#define EPD_MIN_UPDATE_MS 2000   // fastest screen update rate
#define EPD_FULL_EVERY 150       // full (flashing) refresh after this many quick ones (~5 min of driving)

// ---------- OLED (only used when both boards above are 0) ----------
// 0 = SSD1306 / SSD1315 (most 0.96" boards), 1 = SH1106 (many 1.3" boards)
#define OLED_SH1106 0
#define OLED_SDA 21
#define OLED_SCL 22
#define TEMP_FAHRENHEIT 1   // default: 1 = show °F, 0 = show °C
#define DIST_UNITS 0        // default distance units: 0 = same as the car, 1 = km, 2 = mi
#define CAR_UNITS 2         // car's odometer units until it has been read: 1 = km, 2 = mi
#define CLOCK_24H 0         // default: 0 = 12-hour clock, 1 = 24-hour
#define DATE_FORMAT 0       // default: 0 = M/D/Y, 1 = D/M/Y, 2 = Y-M-D

// ---------- Button (OLED build) ----------
// The CrowPanel build uses its own MENU / EXIT / rotary buttons instead.
// GPIO 0 is the BOOT button on the dev board, so it works with no extra parts.
// Wire your own button between this pin and GND.
#if BOARD_WAVESHARE_C6_147
#define BUTTON_PIN 9        // its BOOT button
#else
#define BUTTON_PIN 0
#endif

// ---------- Color LCD (Waveshare C6 build) ----------
// Default screen direction (setup page): 0 = landscape, 1 = portrait,
// 2 = landscape upside down, 3 = portrait upside down.
#define SCREEN_ROT 0

// ---------- Timing (ms) ----------
#define POLL_G1_MS   1000   // SOC, current, Hx, Ah, 12V
#define POLL_G2_MS   5000   // 96 cell voltages + pack voltage
#define POLL_G4_MS  10000   // pack temperatures
#define STALE_MS    15000   // show "--" if a value is older than this
#define REQ_TIMEOUT_MS 3000

// ---------- Optional DS3231 real-time clock ----------
// CrowPanel: 4-pin header P1 = GND, 3V3, IO41, IO40. OLED build: shares the
// OLED's I2C pins. Detected automatically; nothing to set if you don't fit one.
#define RTC_SDA 41
#define RTC_SCL 40

// ---------- Wi-Fi ----------
#define SETUP_AP_PREFIX "LeafDash-"   // setup network name, plus 4 hex digits
#define MDNS_NAME "leafdash"          // web page at http://leafdash.local

// ---------- Debug ----------
// 1 = print every raw ELM327 reply to the serial monitor (115200 baud).
#define DEBUG_RAW 0

// Firmware/decoder version, saved in every trip record. Bump it whenever a
// decode or calculation changes, so old trips can be corrected on export.
#define LEAFDASH_FW 6
// Build stamp, shown in MENU -> About and on the web page: the git revision
// (set by tools/git_rev.py at build time; "+" = uncommitted changes) and
// when it was compiled.
#ifndef LEAFDASH_GIT
#define LEAFDASH_GIT "dev"
#endif
#define LEAFDASH_BUILT __DATE__ " " __TIME__
// History: 1 = current sign flipped (energy out/in and peaks swapped; fixed
//              automatically at boot, see storage.cpp)
//          2 = sign corrected
//          3 = energy kept counting when the pack-voltage reading lags (up to
//              2 min old) and across reading gaps up to 30 s; before, both
//              undercounted energy (efficiency read too high)
//          4 = pack voltage estimated for each current reading from the
//              learned pack resistance (was the last 5 s reading as-is)
//          5 = current corrected by the factor learned from the SOC drop
//              (curK10k in the record; 0 before). Wrong: undone in firmware 6
//          6 = the LBC's second current value (first read 1.36x high); older
//              trips rescaled once at boot (TRIP_RESCALED)
