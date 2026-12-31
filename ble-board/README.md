# BLE Scroll Ack board

Firmware for a small board that runs Scroll Ack with BLE control and no Wi-Fi.

| Item | Value |
|---|---|
| Hardware | Every hypery ESP32 board, plus the M5Stack NanoH2 + Unit Mini CAN. See [Boards](#boards) |
| Bus | One bus only, 500 kbit/s. Vehicle CAN for Scroll Ack and the car features. Party CAN for [Torque Ack](#torque-ack) only (0.9.0). On a T-2CAN the other channel stays off the bus |
| Control | BLE only. No Wi-Fi |
| Framework | ESP-IDF v5.5 (built with v5.5.6) |
| Status | **All builds compile. 0.6.1 on the NanoH2 (`nanoh2-minican`, TX GPIO2, RX GPIO1) and on the T-2CAN (`lilygo-t2can`, Vehicle CAN on can0): the owner tested every feature on both boards on 2026-11-22, and all worked. That covers Scroll Ack, the TSL6 car features engine (0.5.0), the TSL6 app protocol and BLE remotes (0.6.0), and the BLE update. The NanoH2 (0.3.2) also passed every check of [Validation](#validation) on 2026-11-20, in the car. Other boards: not tested on hardware.** |

The Scroll Ack code sends one frame ID only: `0x3C2`, the tick. Since firmware 0.5.0 the board also runs the TSL6 car features ([TSL6 car features engine](#tsl6-car-features-engine)). They send only the frames of the features that the owner turns on in the app, and never `0x370`. With the factory settings every car feature is off.

Since firmware 0.9.0 the board has one more sender: on a bus that carries `0x370` (Party CAN) it sends only `0x370` frames, and only when the owner turns Torque Ack on ([Torque Ack](#torque-ack)). On that bus it sends no tick and no car feature frame.
The Scroll Ack logic is not copied. This app includes `esp32/.firmware/scroll_ack.h` and compiles `esp32/.firmware/fsd_handler.cpp` from their own place.

## Boards

One source tree, one build per board. The pins come from hypery (`esp32/platformio.ini`, `esp32/.firmware/config.h`), so a board uses the same wires with both firmwares. The board ID goes into the image, and a BLE update refuses an image for another board.

| Build ID | Board ID | Chip | CAN controller | Button |
|---|---|---|---|---|
| `nanoh2-minican` | same | ESP32-H2 | TWAI, Grove: TX GPIO2, RX GPIO1 (see [NanoH2](#nanoh2-before-the-first-power-up-with-the-grove-cable)) | GPIO9 |
| `m5stack-atom` | same | ESP32 | TWAI, TX 22, RX 19 | GPIO0 |
| `m5stack-atom-matrix` | same | ESP32 | TWAI, TX 22, RX 19 | GPIO39 |
| `m5stack-atom-swap-pins` | same | ESP32 | TWAI, TX 19, RX 22 | GPIO0 |
| `esp32-generic-twai` | same | ESP32 | TWAI, TX 21, RX 22 | GPIO0 |
| `esp32-generic-twai-sniffer` | same | ESP32 | TWAI, TX 21, RX 22. Never transmits | GPIO0 |
| `esp32-mcp2515` | same | ESP32 | MCP2515, SCK 18, MISO 19, MOSI 23, CS 5, no INT, 8 MHz crystal | GPIO0 |
| `esp32-lilygo` | same | ESP32 | TWAI, TX 27, RX 26. GPIO23 low (Rs), GPIO16 high (ME2107) | GPIO0 |
| `ttgo-tdisplay` | same | ESP32 | MCP2515, SCK 33, MISO 32, MOSI 25, CS 26, no INT, 8 MHz crystal. LCD off | GPIO0 |
| `lilygo-t2can` | same | ESP32-S3 | can0: TWAI, TX 7, RX 6. MCP2515 held in reset | GPIO0 |
| `lilygo-t2can-can1` | `lilygo-t2can` | ESP32-S3 | can1: MCP2515, SCK 12, MISO 13, MOSI 11, CS 10, INT 8, RST 9, 16 MHz | GPIO0 |
| `lilygo-t2can-fd` | same | ESP32-S3 | can0: TWAI, TX 7, RX 6. The MCP2518FD gets the Configuration mode request over SPI at boot | GPIO0 |
| `lilygo-t2can-fd-can1` | `lilygo-t2can-fd` | ESP32-S3 | can1: MCP2518FD, same SPI pins, polled, 40 MHz crystal | GPIO0 |
| `waveshare-s3-can` | same | ESP32-S3 | TWAI, TX 15, RX 16 | GPIO0 |

T-2CAN channel: can0 is the TWAI on the CAN B terminal, can1 is the SPI controller on the CAN A terminal. The car-tested T-2CAN install had Vehicle CAN on can0 (CAN B), so the plain T-2CAN builds use can0. Hypery's wiring table puts Vehicle CAN on can1: use a `-can1` build for that wiring.

MCP2515 crystal: hypery assumes 8 MHz on a generic module. Read the crystal. For a 16 MHz crystal, set `MCP2515 crystal` in menuconfig.

The LEDs stay dark. The firmware does not drive the addressable LEDs.

MCP2515 and MCP2518FD builds load the IDs of `main/scrl_rx_ids.h` as hardware filters (the MCP2515 only the first 6: it has 6 filters). The MCP2515 has only two receive buffers and cannot hold the full bus rate. So on these builds the Status count `rx[0]` ("all") and the "bus silent" test of the update gate see only those IDs. TWAI builds take every frame.

## Build

1. Install ESP-IDF v5.5 with the targets `esp32`, `esp32s3` and `esp32h2`.
2. Run `. $IDF_PATH/export.sh`.
3. Run `tools/build-boards.sh` in this directory to build every board, or `tools/build-boards.sh <build-id> ...` for some of them.

Each build has its own directory and sdkconfig in `build/<build-id>/`. The script writes two files for each build:
- `build/out/scrl-<build-id>.bin`: the app image, for a BLE update.
- `build/out/scrl-<build-id>-full.bin`: bootloader, partition table and app in one image at offset 0, for the first flash over USB.

The options come from `sdkconfig.defaults` (all boards), `sdkconfig.defaults.<target>` (console, BLE mode) and `boards/<build-id>.defaults` (target and board). `sdkconfig` is not in git.
A build directory keeps its `sdkconfig`. After a change of a defaults file, delete `build/<build-id>/` to apply it.
To change an option of one board, run `idf.py -B build/<build-id> -D SDKCONFIG=build/<build-id>/sdkconfig menuconfig`, then build that board again.

## Flash site

`flash-site/` is a small web page that flashes the full image over USB (Web Serial, esptool-js 0.7.0), resets the board, reads its USB console and shows the BLE passkey in large digits. It also checks the board ID in the passkey line. "Read passkey only" does the same for a board that has the firmware. It needs Chrome or Edge on a computer.

The same page also updates a board over Bluetooth (Web Bluetooth). It worked from Chrome on a computer (2026-11-20). Chrome on Android is not tested. In Bluefy on an iPhone the board got none of the data writes without response, and the link then blocked. Since 0.4.2 the board also takes the data as write with response (Info `"otaw":1`), and on an iPhone or iPad the page sends that way. It is slower. Since 0.6.1 the page sends a copy of each chunk, not a view into the image: with a view, Bluefy failed with "status 10" and the board got 0 bytes. The update from Bluefy on an iPhone then worked (2026-11-22). A board with older firmware needs one USB flash first. It sends the app image with the protocol of `main/scrl_ota.h`, connects again after the restart, and shows the frame count, the CAN pin state and the time until the rollback. "Confirm the new image" makes the image permanent. `flash-site/scrl.js` is a copy of the codec of the control app (tsl6-webble `public/lib/scrl.js`). `flash-site/ble-update.js` holds the update loop of the app.

1. Run `tools/build-boards.sh`.
2. Run `tools/make-flash-site.py`. It writes `build/flash-site/` with every full image and app image, their SHA-256 and the board ID. It stops when a build has no image or no text in `flash-site/boards.json`, or when the UUIDs, the commands or the OTA values in `flash-site/scrl.js` differ from `main/scrl_ble.h` and `main/scrl_ota.h`.
3. Publish the folder as a test release: `tools/release.sh --beta`. It goes to https://scrl-flash-preview.surge.sh. The preview app (tsl6-app-preview.surge.sh) offers it. The live app does not.
4. After the test, make it stable: `tools/release.sh --promote <version>`. It deploys the same files to https://scrl-flash.surge.sh. See [Releases](#releases).

Live site: https://scrl-flash.surge.sh (stable release). Preview site: https://scrl-flash-preview.surge.sh (test release).

The site has a `CORS` file, so the control app (another origin) reads `builds.json` and the app images. `builds.json` gives each build its board ID and its CAN controller (`can_id`), and since the releases the release `tag`.
"Erase the whole flash first" is on by default: for a first install the board then makes a new passkey. The page checks the SHA-256 of the download and the chip before it writes.

## Releases

The source is public: Forgejo (main repo) and the GitHub fork `n0k0m3/flipper-tesla-fsd`. Each push to the `forgejo` remote goes to both: the remote has two push URLs on the owner's clone. Make tags here, never on GitHub only.

`tools/release.sh [--beta] [SITE_DIR]` publishes the flash site of step 2:

1. It checks the SHA-256 of every image against `builds.json`, and adds the release `tag` to `builds.json`.
2. It makes the signed tag `ble-board-v<version>` on the commit of `builds.json`, and pushes it to Forgejo and GitHub. A stable release must be on `forgejo/main`.
3. It makes the GitHub release with all images, `builds.json` and the flash site as assets. A version with `-` (`0.7.0-rc.1`) or `--beta` makes a pre-release (test release).
4. It deploys the same files to surge: a test release to the preview site, a stable release to the live site. It checks that the site serves the new `builds.json`.

`tools/release.sh --promote <version>` marks a test release stable on GitHub, downloads its assets, checks them, and deploys them to the live site. A version with `-` cannot be stable: make a new release without it.

The control app reads `builds.json` and the images from the flash site: a browser cannot download a GitHub release asset (GitHub sends no CORS header for it). Before it offers an update, the app checks the SHA-256 of the image against the release asset (`digest` in the GitHub API). So the flash site must hold the files of the release. The live app reads only the live site. The preview app also reads the preview site.

## NanoH2: before the first power-up with the Grove cable

The M5Stack sources disagree on which Grove pin is CAN TX (GPIO1 or GPIO2).
A wrong choice puts two outputs against each other.

The `nanoh2-minican` build uses **TX = GPIO2, RX = GPIO1**. This comes from a Unit Mini CAN on the NanoH2 Grove port (2026-11-20): the pin probe, a Listen-Only test of both pin choices, and the full validation in the car.

With another cable or another unit:
1. Measure continuity with nothing powered: NanoH2 GPIO2 must go to TJA1051T/3 pin 1 (TXD), and GPIO1 to pin 4 (RXD) on the Mini CAN.
2. If GPIO1 goes to TXD, do not flash `nanoh2-minican`. Run `idf.py -B build/nanoh2-minican -D SDKCONFIG=build/nanoh2-minican/sdkconfig menuconfig`, open `Scroll Ack BLE board`, set `Grove pins for TWAI TX and RX` to `TX = GPIO1, RX = GPIO2`, and run `tools/build-boards.sh nanoh2-minican`.
3. If you are not sure, set `Not checked yet` instead. That build attaches no TX pin, makes both Grove pins inputs, and cannot go to Active. It listens on one Grove pin for 3 s, then on the other one, until frames arrive. It then writes a line to the event log: `CAN  frames arrive on GPIOx: RX = GPIOx, TX = GPIOy`.
4. After the first flash, stay in Listen-Only and make sure that frames arrive. A wrong pin choice receives nothing. Do not set Active then: in Active it drives the TX pin against the RXD output of the transceiver.

In Listen-Only the TX pin is never attached, in every build.

The other boards have known pins and no probe. In Listen-Only the TWAI backend never attaches the TX pin, and the SPI backends use the listen-only mode of the controller.

## Flash (bench only)

1. Connect the board with a USB data cable. NanoH2: do not feed HPWR+ at the same time.
2. Run `idf.py -B build/<build-id> -D SDKCONFIG=build/<build-id>/sdkconfig flash monitor`. Or write `build/out/scrl-<build-id>-full.bin` at offset 0 with any ESP flasher.
3. Read the line `BLE passkey: nnnnnn (board <id>)` on the console. The line repeats every 3 s in the first 2 minutes after a boot and while the pairing window is open. The USB flash site reads it by itself. Write the 6 digits on the label of the board.

The passkey is random. The board makes it at the first boot and keeps it in NVS. It is not in the source code.
The board never changes it by itself. A factory reset erases the settings, the counters and the bonds, and keeps the passkey, so the label stays correct. A full flash erase over USB makes a new random one.

To change the passkey, use the Board page of the control app (command `06`). Only a phone that is paired can do it.
- The new passkey counts from the next new pairing.
- The phones that are paired stay paired. To remove them, use "Forget bonds" too.
- Write the new number on the label. The board shows it again only on the USB console.
In the car, use a charge-only cable.

## Defaults

- Scroll Ack off.
- Listen-Only.
- Prompt mode, pattern `-1` then `+1`, delay 600 ms, gap 100 ms, interval 2500 ms.
  Prompt mode acts on hands-on 3, 4 and 5. It sends one pair for each prompt level, and one more pair when the nag escalates (3 → 4 → 5), as the TSL6 prompt build v2. The owner tested levels 4 and 5 on the car with the TSL6 (2026-11-18), and with this firmware on the NanoH2 and the T-2CAN (0.6.1, 2026-11-22).
- Left wheel (`lr` 0), random Timer interval (`rand` 1).

## Ported TSL6 settings

Since firmware 0.3.0 the board has some settings of the TSL6 module. Each one is a key in the Settings JSON. The key is the TSL6 setting ID, and the value is the TSL6 raw value, so the control app maps them by name. The app shows a setting only when the board reports its key.

| Key | Values | What it does |
|---|---|---|
| `lr` | 0 left wheel (volume), 1 right wheel (set speed), 2 alternate | Wheel of the tick pair. Both ticks of a pair use the same wheel. TSL6 value 3 sends right-wheel tilt bits, not ticks: not ported |
| `rand` | 0 exact, 1 random | Timer mode: 0 = each interval is the mean, 1 = mean +/- 20 % |
| `pattern` 4, 5 | 4 alternate, 5 random | Tick order (TSL6 `jj` 2 and 3). 4 = the first tick changes direction each pair. 5 = a random first direction |

A value above the maximum of a key is refused, not clamped. The values go in one NVS blob (`feat`), in the order of `SCRL_FEATURES` in `main/scrl_settings.h`. Add new keys only at the end.
The board uses the shared `scroll_ack.h` of the T-2CAN as it is. `main/scrl_scroll_ext.h` changes the pattern before each step, moves a tick to the right wheel, and sets a fixed Timer interval.

## Torque Ack

**Warning:** a `0x370` echo from the T-2CAN (hypery nag killer) faulted the owner's car on 2026-11-11: traction control and VDC went off until the car slept. The cause is not known. Torque Ack is off by default. Firmware 0.9.0 (mode 1 of today) ran on the owner's car on 2026-12-31 on a NanoH2: the prompts cleared, and the car showed no fault. This is one drive on one car. The other modes are not tested on a board and not tested on a car.

Torque Ack answers a hands-on demand of the car with changed copies of `0x370` (EPAS3P_sysStatus). Since firmware 0.9.3 the owner picks the mode: an answer after the message shows, or before it. It is for a board on a bus that carries `0x370`, for example Party CAN (X179 pins 2/3). Code: `main/scrl_torque.h`, test: `test/test_scrl_torque.cpp`.

The first `0x370` frame changes the board for the rest of the power cycle:

| Function | On a bus with `0x370` |
|---|---|
| Scroll Ack ticks (`0x3C2`) | Off |
| TSL6 car features engine | Receives, sends nothing |
| Torque Ack | Available. The settings key `torque` holds the mode: 0 off, 1 to 6 see [the modes](#the-modes-of-torque-ack) |
| Capture, update, pairing | As before |

The board cannot tell Party CAN from Chassis CAN: both carry `0x370`. Connect it to Party CAN only. hypery reports that the echo on the Chassis copy makes AP disengage on car software 2026.14 and later.

The board sends an echo only when all of these are true. The items 4, 5 and 6 are for the modes 1 to 3. In the hypery modes (4 to 6) hypery's code has its own rules in their place: see [the modes](#the-modes-of-torque-ack).

1. The Torque Ack mode is not 0, and the board is Active with every TX gate open: no Autopark pause, no Tesla update, and a complete bus watch (see [TX gates](#tx-gates)).
2. The last 25 car frames in a row had the checksum (`(0x70 + 0x03 + bytes 0..6) & 0xFF` in byte 7) and the counter step (+1 in byte 6 bits 3:0) that the code expects. One bad frame starts the count again, also a `0x370` with DLC 0 to 7. A car with another checksum gets no frame. A start or stop of the CAN controller (mode change, bus-off), a change of the mode, and a lost received frame (queue full) also start the count again.
3. The car frame has a receive time and is at most as old as the mode allows (3 ms in the modes 2 and 3, 10 ms in the other modes) when the board hands the echo to the controller. The board counts whole milliseconds, so the real age can be 1 ms more. This is a test in the CAN task, not a limit on the wire: the task can be late after the test.
4. EPAS reports AP on (byte 6 bits 7:5 = 2).
5. A `0x39B` frame not older than 1 s shows AP state 6, and the mode has something to answer (see [the modes](#the-modes-of-torque-ack)). The frame must have a receive time after the last start of the controller and after the moment when the board saw its last lost frame. No `0x39B` on this bus means no echo. An AP abort (AP state 8 or 9) means no echo.
6. The torque of the car frame is inside 1961..2139 raw (about +/- 0.9 Nm): the driver does not hold the wheel.
7. No echo is still in the controller. While one is, the count of good car frames stays at 0.
8. The CAN controller is the on-chip one (TWAI: NanoH2, T-2CAN `can0`, the ESP32 and S3 TWAI boards). An MCP2515 or MCP2518FD build never sends an echo: its send function refuses each one, and the block reason is `tx_denied` when every other gate is open.

Then, in the modes 1 to 3, it hands one copy of each car frame to the controller for one burst (1.5 s in mode 1, 1.0 s in modes 2 and 3). After each burst, whatever ended it, the board hands over nothing for 1.5 s. Only time ends this rest. The modes 4 to 6 have no bursts and no rest of the board.

Firmware 0.9.1 made three limits shorter: the age of the car frame and the wait in the controller from 10 ms to 3 ms, and the burst from 1.5 s to 1.0 s. Since firmware 0.9.3 these short times are in the modes 2 to 4, and mode 1 has the times of 0.9.0 again. A capture on the owner's car (2026-12-31) shows a `0x370` every 10 ms (4 ms at the shortest), not every 40 ms, and an echo must go out before the next car frame. The shorter limits make a late echo less likely. They do not make it impossible.

### The modes of Torque Ack

Since firmware 0.9.3 the owner picks one mode. The settings key `torque` holds it. `true` and `false` mean 1 and 0, so an app that knows only the switch of 0.9.0 to 0.9.2 still works. The board tells the app the highest mode in its info text (`tmodes`).

| `torque` | Mode | The board answers | Pace | Age of the car frame, wait of an echo | The echo |
|---|---|---|---|---|---|
| 0 | Off | Nothing | | | |
| 1 | Prompt, times of firmware 0.9.0 | Hands-on state 3 to 5: the message shows | Bursts of at most 1.5 s, rest 1.5 s | 10 ms, 10 ms | One torque value for each burst, in turn +1.5, +1.8, −1.5, −1.8 Nm |
| 2 | Prompt, short times | As mode 1 | Bursts of at most 1.0 s, rest 1.5 s | 3 ms, 3 ms | As mode 1 |
| 3 | Early | Also hands-on state 2, after 2 s, at most 2 bursts for one stay in state 2 | As mode 2 | 3 ms, 3 ms | As mode 1 |
| 4 | hypery EPAS-faithful | What hypery's EPAS-faithful model asks for (`fsd_handle_nag_killer` in the shared code, the same text as hypery main 9164e6b): hands-on state 2 after 2 s, states 3 to 5 after 1 s, and 500 ms after each entry into state 1. Its own rules: DAS AP state 2 or higher, driver torque below 2.5 Nm, no AP abort | Each car frame while the model asks. No bursts, no rest | 10 ms, 10 ms | The torque of the model: a random walk of 0.5 to 1.8 Nm in state 2, a ramp to 1.8 Nm in states 3 to 5, against the steering angle (`0x129`) |
| 5 | hypery standard | What hypery's standard nag killer asks for (the same function without its EPAS-faithful option): each car frame while the hands-on state is not 0 and not 8, so also in state 1 and also with AP off. Its own rules: driver torque below 2.5 Nm, no AP abort, hands-on level of the car frame not 1 | Each car frame. No bursts, no rest | 10 ms, 10 ms | The torque of the model: a random walk of 1.0 to 1.8 Nm with a pulse every 5 to 9 s. The hands-on level bits (byte 4 bits 7:6) are set to 1 |
| 6 | hypery standard, bursts | As mode 5, with hypery's burst option: 1 s on and 1.5 s off, by the clock | Each car frame in the 1 s that is on | 10 ms, 10 ms | As mode 5 |

The table is `SCRL_TORQUE_MODE_DEFS` in `main/scrl_torque.h`. Mode 1 is the behavior of firmware 0.9.0. The owner drove with 0.9.0 on 2026-12-31: the prompts cleared, and the car showed no fault. No other mode ran on a car. The 3 ms of the other modes come from the capture of the same day: the car sends `0x370` every 10 ms (4 ms at the shortest), and an echo must go out before the next car frame. With 3 ms a late board ends a burst sooner. How often the NanoH2 is that late is not measured.

The hypery modes run hypery's code as hypery wrote it (the owner's decision, 2026-12-31). The board adds no AP gate, no DAS gate and no driver band to them: the items 4, 5 and 6 of the list above are not in front of a model. What stays from the board in every mode: Active and the TX gates (item 1), the check of 25 car frames (item 2), the age of the car frame (item 3), one echo in the controller at a time with one attempt (items 7 and 8), and a check of each frame of the model. That frame must be the car frame with a torque value inside ±1.8 Nm, the counter + 1 and the checksum. The hands-on level bits (byte 4 bits 7:6) must be as the car sent them, or 1 in the modes 5 and 6. The board refuses and counts every other frame. A host test runs hypery's real code in each of its modes: the board refused none of its frames (`test/test_scrl_torque_model.cpp`).

A hypery build with the standard nag killer, on a T-2CAN, ran when this car had its fault of 2026-11-11. That happened one time, and the cause is not known. Two things of that build are not here: it sent an echo again after a failure (here each echo gets one attempt), and it also changed a frame on Vehicle CAN (this board has one bus).

The mode 3 answers before the message shows. Hands-on state 2 means that the car wants hands and sees none. The message is not on the screen yet: on the owner's car it came 12 s to 38 s later (capture of 2026-12-31). When state 2 lasts 2 s, the board starts a burst. This is the rule of hypery's EPAS-faithful mode, with the bursts and the torque values of mode 2. The burst ends when the car reports hands (state 1), and the rest of 1.5 s follows as after each burst.

The mode 3 has two limits:

- One stay in state 2 gets 2 bursts. If the state is still 2 after them, the echoes did not change the hands-on state, and the board sends no more for this stay. This says nothing about other effects of the echoes in the car. It then waits for the prompt and answers it at once, as before.
- The 2 s start again after each of these: a `0x39B` that is old or does not show AP state 6, another hands-on state, a bad car frame, an echo that is still in the controller, and a start of the controller.

On the capture of 2026-12-31 (472 s with AP on), if the echoes do not change the hands-on state: mode 1 gives at most 614 echoes, mode 2 at most 589, mode 3 at most 2914, mode 4 up to one echo for almost each car frame (about 47 000), mode 5 one echo for almost each car frame of the whole capture (about 56 000, also the frames before AP was on), and mode 6 about 40 % of that.

An echo that goes out late is worse than no echo: the car then already sent a frame with the same counter. So on a bus with `0x370` the board starts the controller again with retransmission off. Each echo gets one attempt: after an error or a lost arbitration it is dropped. This is the limit that the controller itself keeps (ESP32-H2: single-shot transmission, from the ESP-IDF 5.5.6 driver sources; not measured).

A backstop for a bus that stays busy: the CAN task looks at every received frame, and every 2 ms while an echo is in the controller. When an echo is there for the wait of the mode (10 ms in mode 1, 3 ms in the other modes), the task stops the controller, which removes the frame, and starts it again after 250 ms. The log then has the line `TORQ an echo did not leave the board`. This is not a hard limit: the task itself can be late (a flash write, a lock). And if the frame is on the wire at that moment, the stop cuts it, and the other nodes see a bus error for it.

Limits of the checks:
- A `0x370` with a DLC above 8 never reaches the check: the CAN backend drops it.
- With the TWAI controller the board sees a lost frame only when its own receive queue is full. A frame that the controller lost in its hardware buffer does not show. (The MCP2515 and MCP2518FD backends report that overflow, but they send no echo.)
- The bus rule needs the first `0x370` to arrive and to be received in the bus watch (200 ms). A bus where `0x370` starts later, or a first `0x370` that the board loses, is taken for Vehicle CAN until a `0x370` is processed.
- The status flag `TX_ALLOWED` (bit 0) holds the op mode, the Autopark and Tesla update pauses and the abort guard, as before. It does not include the bus watch or the Torque Ack gates. The block reason in bits 19-22 has them.
- No host test covers `scrl_proc.cpp`, the CAN task and the driver calls. The host tests cover the rules in `scrl_torque.h` and `scrl_bus_watch.h`. The copy changes the torque (one value for each burst, in turn +1.5, +1.8, -1.5, -1.8 Nm, the TSL6 table), the counter (+1) and the checksum. The hands-on level bits stay as the car sent them: the T-2CAN build that faulted the car set them to 1.

Status: flag bits 16 (bus with `0x370`), 17 (check passed), 18 (AP on per EPAS) and 19-22 (the reason of the last frame without an echo, `ScrlTorqueBlock`). `tx` counts every frame of the board since power-on: sent, failed and refused. An echo that lost its one attempt counts as failed. An echo that a controller stop removed is in none of the three. The app shows all of this on the Board page.

Torque Ack does not answer the cabin camera.

## TSL6 car features engine

Since firmware 0.5.0 the board runs the code of the TSL6 module (runtime V1.0.00): the C rewrite in the repo `tsl6-firmware`, imported into `components/tsl6/` by `tools/tsl6-import.py`. Since 0.6.0 that includes the TSL6 BLE side: the app protocol, the BLE remote buttons and the light records. `components/tsl6/IMPORT.md` lists the source commit and every patch.

Imported as they are: the car modules m2 to m5 and m8, the command dispatcher and the link table (m7), the replies (status, gauge, tables) and the central role setup (m6), and the needed part of m1. Not imported: the vendor key, the A8 password, the UID activation (AD, AE, AF), the boot flag, the TSL6 OTA. The port adds:

| Part | Job |
|---|---|
| `port/tsl6_tmos.c` | The part of the WCH BLE OS (TMOS) that the code uses: event tasks, timers (0.625 ms ticks), task messages, helpers |
| `port/tsl6_can.c` | The TSL6 CAN filters as a software list (the code sees the frames that the TSL6 sees), the receive path with the CAN sniff (C0), and `can_tx` (only when bus 0 is alive, never `0x370`) |
| `port/tsl6_ble.c` | The TSL6 BLE frame link (`55 7F TYPE LEN PAYLOAD CHK`) on the board characteristic TSL6 |
| `port/tsl6_central.c` | The WCH central API of the remote button code, on the NimBLE central role of the board (`main/scrl_central.cpp`) |
| `port/tsl6_tables.c` | The settings blocks and tables, saved through the board (NVS namespace `tsl6`, one blob per TSL6 flash page) |
| `port/tsl6_engine.*` | Start-up in the stock order, settings |
| `port/tsl6_stubs.c` | The TSL6 hardware that the board does not have: buzzer, LED, RF radio, boot flag; the chip ID (UID14 = `SCRL-H2`, 0, the BLE MAC reversed) |
| `gen/` | The TSL6 RAM globals at their stock offsets in 3 regions (3.2 KB), and the table of the BLE ROM functions |

Rules:
- The engine runs in the CAN task. It reads every received frame that the TSL6 filters pass and sends through `scrl_can_send_tsl6()`: only in Active (the same Listen-Only holds as for the ticks), any standard ID except `0x370`. Since 0.7.0 the engine also sends nothing during in-car Autopark and during a Tesla software update, as the ticks. `can_tx()` refuses `0x370` too, and the patched EPAS handler never sends it.
- The TSL6 scroll tick stays off (patched `tick_start`). The board's Scroll Ack is the only tick source. The app sends A1 (AP assist) to the board, not to the engine.
- Since 0.7.0 the board's Scroll Ack stands in for the TSL6 tick in four places. Before, the TSL6 code saw "tick off" there and did nothing.
  - The lane change confirm (the app setting "EAP assist", TSL6 setting ID `fsd`) acts when Scroll Ack is on and the board is Active.
  - The A0 status reply reports that same state as "tick on".
  - A TSL6 request for the tick (a key gesture, a BLE remote button, the A1 command): off, on or toggle. It sets the Scroll Ack switch of the board, and the board saves it.
  - All other TSL6 code still reads "tick off": the TSL6 tick timer, the follow-AP start and stop, and the torque gestures of the EPAS handler do not run.
- Since 0.7.0 the tick and an engine wheel gesture do not use the same native `0x3C2` frame. When the engine has a gesture for the next page-1 frame, Scroll Ack sends no first tick on that frame.
- The TSL6 app protocol: the board characteristic TSL6 (`000B`, write and notify, authenticated link only) carries the TSL6 frames both ways. A subscribe opens the engine link, as a good A8 password does on a TSL6, and the engine sends its A0 status. Every TSL6 command works as on the TSL6: settings (A3), car actions (A7), shortcuts (AB), BLE buttons (BA, BB), ambient light (B9), gauge stream (B0), CAN tool (C0, C1), vehicle and battery info (D0, D1, D2), BLE remotes (F0), factory reset (A4).
- Settings: the engine keeps the TSL6 settings block. The Settings JSON key `tsl6` (28 bytes as hex: A3 bytes 24-35, then 59-74) mirrors it; firmware 0.5.0 took the settings only that way. The factory value has every car feature off.
- A change that the TSL6 code makes itself (A3, key gestures) goes back to the board settings.
- A TSL6 chip reset (A4, A5, the factory reset by the car keys) restarts the engine from its saved settings. The board and its links stay.
- BLE remotes: the engine scans, pairs and links up to 3 remote buttons as the TSL6 does, through the NimBLE central role. A remote pairs with Just Works or a made-up passkey (legacy pairing allowed for that pairing only). The board keeps the remote addresses (NVS `central`/`rbonds`), so their bonds do not count as phone bonds: still at most 2 phones.
- Ambient light: the whole-car records go to the car on CAN `0x679`. The zone-link records need the TSL6 2.4 GHz radio; the board keeps them and sends nothing.
- BLE signal strength (`BLEPWR`, A3 byte 31 bits 1:0): 0 dBm, -6 dBm or -12 dBm from the next start.
- The engine needs the frames of the bus. The TWAI boards (the NanoH2 among them) give it every frame. The MCP2515 and MCP2518FD boards load the IDs of `main/scrl_rx_ids.h` as hardware filters, so most features do not act there.
- Not on the board: buzzer (beep volume), LED, RF zone light link, TSL6 password and TSL6 firmware update (the board pairs and has its own update).

Host test: `components/tsl6/test/run.sh CAPTURE.log[.gz] [HEX56 | ble | remote]` builds the engine for the host (32-bit, ASan and UBSan) and replays a car capture (candump text). It fails when the factory settings send a frame.
- No argument: each settings bit by itself, and the IDs that it sends. Capture of 2026-11-20 (404 s): the factory settings sent 0 frames; the bits sent only `0x229`, `0x249`, `0x273`, `0x334`, `0x3C2`, `0x3C3`, `0x3E9`.
- `ble`: a phone link sends A0, AB, BA, C1, D0, the gauge stream and the CAN tool; it checks the replies and the A0 status.
- `remote`: a fake central role; the phone scans (F0 01), adds a remote (F0 05); the engine connects, finds the HID report, turns its notifications on, saves the remote and links it again.

Known difference: on the car of the 2026-11-20 capture, `0x334` shows the stopping mode in data[3] bits 3:2 and the regen in data[0] bit 7. The TSL6 code writes data[3] bits 7:6 and data[2] bits 4:0, as the TSL6 does. The owner tested both on the car with 0.6.1 (2026-11-22): stopping mode and regen work.

## TX gates

The board sends a tick only when all of these are true. They are the gates of the T-2CAN build.

| Gate | Source |
|---|---|
| Scroll Ack is on | Setting `enabled` |
| Op mode is Active | Setting `op_mode`, and nothing holds the board in Listen-Only (see below) |
| No Autopark pause, no Tesla OTA | `fsd_can_transmit()`; reads `0x39B`, `0x257`, `0x318` |
| `ap_ok` | AP-First, Soft Engage, Abort Guard. All three are off and allow TX. The board has no setting for them yet |
| HW4 | Fixed at build time. A valid `0x39B` must also be seen |
| Vehicle CAN | No `0x370` since power-on. Before 0.9.0: no `0x370` in the last 2 s. After the first `0x370` the send function itself refuses every tick and every car feature frame |
| Bus watch (0.9.0) | The board received frames for 200 ms with no gap above 300 ms (`main/scrl_bus_watch.h`). On Party CAN a `0x370` comes about every 10 ms, so the first one arrives in the watch. A start of the controller starts the watch again. The tick needs one complete watch since the controller start: a prompt that begins in those 200 ms gets its tick after them, with the full delay. The car feature frames and the Torque Ack echoes need more: a gap above 300 ms (car asleep, wires moved) or a lost received frame starts their watch again, and they do not go out while the last frame is older than 300 ms |
| Native frame fresh | The source `0x3C2` frame is at most 25 ms old. TWAI: the receive interrupt stamps the frame. MCP2515 and MCP2518FD: the stamp is the last poll (1 ms) that found the controller empty, so it is early, never late |
| DAS sample fresh | The last `0x39B` is at most 1 s old, AP state 6 |
| No manual hold | No driver input in the last 5 s. A driver input is a wheel turn, press or tilt (`0x3C2` page 1 not idle) or the left stalk button, while it is down and at its release (`0x249` `data[1]` bits 7:6, the wiper menu). It holds only the first tick of a pair. The status block reason is `native_idle`. MCP2515 boards do not receive `0x249` |

The manual hold keeps a tick out of an open wheel menu (wipers, mirrors, steering column). The TSL6 has a similar 5 s hold. Limits:
- The car does not report a menu that the driver opened on the touchscreen. There the hold starts at the first wheel input, so one tick pair can move the menu before that.
- The stalk button bits are those of cars with a left stalk. On a car with no stalk, the wiper button is in other `0x3C2` bits that the board does not read.
- A stalk button press restarts the hold on each frame, for at most 30 s. A car that keeps the button bits set does not block the ticks forever.
- Since 0.7.0 a wheel gesture or a stalk button press that the TSL6 engine sends starts the hold too. Before, it did not: the board does not receive its own frames.
- The longest wait before the board answers a prompt is 5 s plus the prompt delay. If the prompt escalates in that time, the board answers the new level.
- Since 0.6.3, MCP2518FD boards pass `0x249` to the TSL6 car features engine, as TWAI boards always did. Its left stalk features can act there and can send edited `0x249` frames.
- Not tested on the car. The 5 s value is the TSL6 value. The time that the car keeps the wiper menu open is not measured.

The board stays in Listen-Only, whatever the setting says, while one of these is true:
- 3 bus-off events since power-on. A Settings write that names `op_mode` 1 releases it. The count stays, so the next bus-off locks again.
- A BLE update runs.
- The build has no TX path: the NanoH2 pins are not checked, or the build is `esp32-generic-twai-sniffer`.

`0x318` is not confirmed on Vehicle CAN. If it is absent, the Tesla OTA gate never closes. The status flag `OTA_BLIND` reports this.

## BLE

Name `SCRL-xxxx`. One service, base UUID `e591xxxx-51ba-4d0b-8422-5cb9dc778552`.

| UUID | Name | Properties | Content |
|---|---|---|---|
| `0001` | Service | | |
| `0002` | Info | Read | JSON: `fw`, `build`, `built`, `idf`, `board` (board ID), `chip` (IDF target), `can` (`twai`, `mcp2515` or `mcp2518fd`), `id`, `rst_log` |
| `0003` | Status | Read | JSON, at most 512 bytes. Layout in `main/scrl_status.h` |
| `0004` | Live | Read, Notify (1 Hz) | 19-byte record. Layout in `main/scrl_status.h` |
| `0005` | Settings | Read, Write | JSON. Rules in `main/scrl_settings.h` |
| `0006` | Command | Write | One byte: `01` reset counters, `02` restart, `03` forget bonds, `04` factory reset, `05` confirm image. Or `06` and 6 ASCII digits: set a new passkey. Capture (0.4.0): `07` + mode (0 plan IDs, 1 all IDs, 2 + u16 ID list) starts, `08` stops, `09` + step marks a step |
| `0007` | Log | Notify | Event lines. The last 64 lines come first |
| `0008` | OTA control | Write, Notify | Protocol in `main/scrl_ota.h` |
| `0009` | OTA data | Write without response, write (0.4.2) | Image chunks. Info `"otaw":1` says that a write with response works: Bluefy on iOS delivers no write without response here |
| `000A` | Capture | Notify | Capture packets (0.4.0, TWAI boards). The board stays in Listen-Only while a capture runs. Layout in `main/scrl_capture.h` |
| `000B` | TSL6 | Write, write without response, Notify | The TSL6 app protocol to the TSL6 engine (0.6.0). A subscribe opens the TSL6 link. See `main/scrl_tsl6.h` |

Info is open. Each other characteristic needs an encrypted and authenticated link.

GATT layout: a bonded phone keeps its copy of this table. `SCRL_GATT_LAYOUT` in `main/scrl_ble.cpp` is the number of the table. At boot the board compares it with the number in NVS. When they differ, it sends Service Changed to the bonded phones, and they read the table again. Change the number with each added characteristic and each changed property.

| Layout | Firmware | Change |
|---|---|---|
| none | 0.1.0 – 0.3.x | `0002` – `0009` |
| 2 | 0.4.0 | `000A` Capture |
| 3 | 0.6.1 | `0009` takes write with response (0.4.2) and `000B` TSL6 (0.6.0). Both came without a new number: an iPhone bonded before 0.6.0 did not see `000B` until it paired again |

Security:
- LE Secure Connections only, passkey entry, bonding. Pairing without the passkey is refused.
- The board accepts a new bond only in the first 5 minutes after power-on, or for 2 minutes after a press of the button (see [Boards](#boards)).
- A restart without a power cycle (command, update, crash) does not open the window. The one exception: a board with no bond opens it after each start.
- The board keeps 2 bonds. It never deletes a bond by itself. With 2 bonds, a third phone cannot bond.
- Hold the button for 5 s to delete all bonds. The command `03` does the same.
- The board disconnects a phone that does not reach an authenticated link in 30 s.

## BLE update

Since 0.8.0 an update can start at any time, also in a drive, as on the TSL6. The board is in Listen-Only during the update: no ticks and no car features for a few minutes. Before 0.8.0 the board refused an update when the car moved or AP was engaged, and a new image waited in Listen-Only for a confirm (10 minutes, then a rollback).

1. Connect a paired phone.
2. Send the image (`build/out/scrl-<build-id>.bin`) with the protocol in `main/scrl_ota.h`.
3. The board checks the size, the SHA-256, the image, the chip and the board ID, then restarts into the new image. An image for another board fails with status `07` and the log line `UPD  image is for board ...`.
4. The new image runs on trial for 1 minute. It works at once with the saved settings. The status flag `IMAGE_PENDING` is set, and the board refuses a second update.
5. After the trial, with the BLE stack up, the board makes the image permanent by itself. Command `05` does the same at once.
6. If the image resets in the trial, the bootloader goes back to the old image. The same happens when the BLE stack is not up after 2 minutes: nobody could update such an image again.

Secure Boot is off on purpose. It burns eFuses for good.
If both slots fail, flash the board over USB on the bench.

## Control app

The control app for the board is the TSL6 web app (repo `tsl6-webble`). It shows the board as one more device type: the same tabs as for a TSL6, with only the rows that the board has. This repo has no web page of its own.

| Item | Value |
|---|---|
| Browsers | Chrome or Edge on Android and desktop. Bluefy on iPhone |
| Device name | `SCRL-xxxx` in the Bluetooth list |
| Status | **Checked against a mock board only. The app never talked to a real board.** |

The app repo checks itself against this firmware. Its tool `tools/scrl-fixture.mjs` reads the `#define` values in `main/*.h`, the UUIDs in `scrl_ble.cpp` and the slot size in `partitions.csv`, and it runs `test/scrl_vectors` from this repo (the real status packers, settings reader and passkey reader). After a change of the BLE protocol here, run that tool in the app repo and commit the new fixture there.

## CAN timing

| Controller | Clock, quanta per bit at 500 kbit/s | Sample point | SJW | Source |
|---|---|---|---|---|
| TWAI on ESP32 and ESP32-S3 | 80 MHz, 20 | 80 % | 3 | Same as hypery `TWAI_TIMING_CONFIG_500KBITS()` |
| TWAI on ESP32-H2 | 32 MHz, 16 | 75 % | 2 | ESP-IDF standard timing |
| MCP2515, 8 MHz crystal | 8 quanta | 62.5 % | 1 | autowp-mcp2515 table, as hypery |
| MCP2515, 16 MHz crystal | 16 quanta | 56.25 % | 1 | autowp-mcp2515 table, as hypery |
| MCP2518FD, 40 MHz crystal / 2 | 20 MHz, 40 | 80 % | 8 | ACAN2517FD search, as hypery |

On the H2, 16 quanta cannot make 80 %. The next step is 81.25 %.
The MCP2518FD backend measures its crystal in Listen-Only before the first start, as hypery does. A wrong crystal keeps the chip off the bus.
Watch the event log on the bench and in the car: a line `CAN  bus errors N` that keeps coming can mean a wrong timing.

## Differences from the design note

The design is "4. Firmware plan" in the private note `ble-board/design.md`.

| Topic | Design | This firmware | Why |
|---|---|---|---|
| Grove pin direction | Continuity check before the first power-up | Continuity check, plus a Listen-Only pin probe with both pins as inputs | The probe cannot drive a pin, and it gives a second answer |
| Bus-off | Copy the recovery of `can_driver.cpp` | Delete the controller, wait 250 ms, start it again | A recovery in place would later send ticks that still wait in the controller |
| Bonds | Keep at most 2 | Keep at most 2 and never delete one automatically | The stock handler drops the oldest bond. A stranger could use that to push the owner out |
| Update gate "parked" | Speed 0, no AP state ≥ 3 | No gate since 0.8.0: an update starts at any time | The owner asked for it (2026-12-05): the TSL6 has no gate, and only a paired phone can update |
| New image | Confirm within 10 minutes | Since 0.8.0 no confirm: the image works at once, and the board keeps it after a 1 minute trial with the BLE stack up | The owner asked for it (2026-12-05). The rollback stays for an image that resets or has no BLE |
| Info characteristic | Read | Read, open (no pairing) | It holds only the version and the board ID |
| Command | Reset counters, reboot, forget bonds, factory reset | The same, plus `05` confirm image and `06` set passkey | The design names the confirm but gives it no place. The owner asked for a way to change the passkey |
| Passkey | Static, on a label | Random, made at first boot. A factory reset keeps it. A paired phone can set a new one | A new passkey after a factory reset shows only on the USB console, and in the car that locks the owner out of the board |
| Status: bus errors | — | In the event log, not in the Status JSON | The longest Status JSON is 509 of 512 bytes |

## Source layout

| File | Job |
|---|---|
| `main/app_main.cpp` | Start-up, CAN task, housekeeping task, button |
| `main/scrl_can.*` | CAN glue: state, counters, bus-off rule, TX guard |
| `main/scrl_can_hw.h` | Interface to the CAN backend, receive stamp rule |
| `main/scrl_can_twai.cpp` | TWAI backend: receive stamp in the interrupt, NanoH2 pin probe |
| `main/scrl_can_mcp2515.cpp`, `scrl_mcp2515.h` | MCP2515 backend and its register packing (host-tested) |
| `main/scrl_can_mcp2518fd.cpp`, `scrl_mcp2518fd.h` | MCP2518FD backend and its register packing (host-tested) |
| `main/scrl_spi.*` | SPI link for the two SPI backends |
| `main/scrl_rx_ids.h` | The IDs that the frame logic reads: hardware filters of the SPI backends |
| `main/scrl_proc.*` | Frame logic: a cut-down `process_frame()` with the T-2CAN gates |
| `main/scrl_settings.h` | Settings, the ported TSL6 settings and their JSON codec (host-tested) |
| `main/scrl_scroll_ext.h` | Wheel, tick order and fixed interval around the shared Scroll Ack code (host-tested) |
| `main/scrl_status.h` | Status JSON and Live record (host-tested) |
| `main/scrl_log.h`, `scrl_logbuf.*` | Event log ring (host-tested) and its lock |
| `main/scrl_store.*` | NVS: settings with the T-2CAN keys, the ported settings blob, boot record, passkey |
| `main/scrl_tsl6.*` | The TSL6 engine on the board: HAL, settings sync, the TSL6 characteristic events, NVS namespace `tsl6` |
| `main/scrl_central.*` | The NimBLE central role for the BLE remotes of the engine |
| `components/tsl6/` | The TSL6 car features engine (see above). `vendor/` and `gen/` come from `tools/tsl6-import.py` |
| `main/scrl_passkey.h` | Reader for the set-passkey command (host-tested) |
| `main/scrl_ble.*` | NimBLE service, pairing rules |
| `main/scrl_ota.*` | BLE update and rollback |
| `main/scrl_board.h` | Pin map of each board, ms clock |
| `main/scrl_board_desc.*` | Board ID in the image, checked by a BLE update (host-tested) |
| `main/Kconfig.projbuild`, `boards/` | Board choice and the options of each build |
| `tools/build-boards.sh` | Builds every board |
| `flash-site/`, `tools/make-flash-site.py` | Flash site (USB flash, Bluetooth update): page, board texts, generator |
| `tools/release.sh` | GitHub release of a flash site, and its deploy to surge |

## Tests

Run `make -C test check` in the repo root. It builds and runs on the host:
- `test_scroll_ack`: the shared Scroll Ack state machine.
- `test_scrl_settings`: the settings codec, the ported settings, the `tsl6` bytes and the passkey reader.
- `test_scrl_scroll_ext`: the right wheel, the alternate wheel, the alternate and random tick order, and the fixed interval.
- `test_scrl_status`: the status JSON, the Live record and the event log ring.
- `test_scrl_spi`: MCP2515 and MCP2518FD packing and bit timing, the filter list, and the board check of an update.

`test/scrl_vectors` is a host tool, not a test. It prints what the firmware packers make and what the firmware readers accept. The control app repo uses it (see "Control app"). Build it with `make -C test scrl_vectors`.

## Validation

Do these checks in order on each board, one group at a time.

Rules:
- Each ID is stable. Do not rename an ID. Add new rows with new IDs.
- The Board column is `all`, or the board IDs (Info `board`, `SCRL_BOARD_ID` in `main/Kconfig.projbuild`) that the row is for, with commas between them.
- Go to Active only in the control app. The site only reads the board.
- Do not connect two boards to the bus at the same time. Two Active boards send double ticks.

### Bench

No car. USB power from a computer.

| ID | Board | Action | Pass when |
|---|---|---|---|
| `nanoh2-continuity` | nanoh2-minican | With nothing powered, measure continuity from NanoH2 GPIO1 and GPIO2 to TJA1051T/3 pin 1 (TXD) and pin 4 (RXD) on the Mini CAN. Write down the GPIO that goes to TXD | GPIO2 goes to TXD and GPIO1 to RXD, as in the `nanoh2-minican` build. Else see [NanoH2](#nanoh2-before-the-first-power-up-with-the-grove-cable) |
| `usb-flash` | all | Flash the full image over USB with the flash site, or with `idf.py flash` | The board reads its Info over BLE with the firmware version of this README |
| `passkey-label` | all | Read the line `BLE passkey: nnnnnn (board <id>)` on the USB console. Write the 6 digits on the label | The label has the passkey |
| `ble-pair` | all | Pair a phone in the first 5 minutes after power-on. Type the passkey | A protected read (Status) works |
| `defaults-safe` | all | Read the settings of a new board | Scroll Ack is off and the op mode is Listen-Only |
| `pairing-window` | all | Wait more than 5 minutes after power-on. Try to pair a second phone. Then press the button and try again | The board refuses the bond before the press, and accepts it in the 2 minutes after the press |
| `forget-bonds` | all | Hold the button for 5 s | The phone must pair again |
| `factory-reset` | all | Send a factory reset from the control app. Pair again with the same label | The passkey on the label still works. The settings are the defaults |
| `ble-update` | all | Send an app image over BLE. Connect again after 1 minute | The board runs the new image, in the mode it had before, and `IMAGE_PENDING` is clear |
| `update-rollback` | all | Send an app image over BLE and cut the power in the first minute of the new image | The board runs the old image again |
| `update-wrong-board` | all | Send an app image for another board | The update stops with status `07` and the log line `UPD  image is for board ...` |
| `bench-replay` | all | Replay a car capture into the board with a USB CAN adapter. Record the bus with a second adapter. Compare the `0x3C2` ticks with the T-2CAN output for the same replay | The ticks agree with the T-2CAN ticks |

### Car, Listen-Only

The board replaces the T-2CAN on the same Vehicle CAN wires. USB power from the glovebox port, with a charge-only cable.

| ID | Board | Action | Pass when |
|---|---|---|---|
| `car-install` | all | Unplug the T-2CAN. Connect this board to the same Vehicle CAN wires. Power it with a charge-only cable | The board is on the bus and the T-2CAN is off the bus |
| `can-running` | all | Wake the car. Connect with the site | The CAN controller runs |
| `frames-arrive` | all | Keep the car awake | Frames arrive |
| `nanoh2-rx-pin` | nanoh2-minican | Read the receive pin in the status | The status names GPIO1 or GPIO2 |
| `nanoh2-pins-agree` | nanoh2-minican | Compare the receive pin with the continuity result | The receive pin is the GPIO that goes to RXD, and frames arrive on it |
| `vehicle-bus` | all | Keep the car awake for some minutes | Many frames arrive and no `0x370` arrives. A `0x370` means that the board is not on Vehicle CAN: it sends no tick there ([Torque Ack](#torque-ack)) |
| `see-3c2` | all | Use a steering wheel scroll wheel | `0x3C2` frames arrive |
| `see-39b` | all | Drive with FSD on | A valid `0x39B` arrives (HW4 seen) |
| `see-257` | all | Drive | `0x257` arrives. This confirms that the Autopark pause can read the speed on Vehicle CAN |
| `see-318` | all | Drive. Watch the `0x318` count | `0x318` arrives, so the Tesla OTA gate can close. If it never arrives in a full drive, tick it and write "absent" in the note |
| `drive-listen` | all | Drive once with FSD on, in Listen-Only. Compare the status with the T-2CAN diagnostics of earlier drives | AP state 6 shows while the board is in Listen-Only |
| `no-bus-errors` | all | Read the status after 10 minutes or more on the bus | No bus-off event and no dropped frame |
| `nanoh2-pins-build` | nanoh2-minican | Make sure that the board runs a build that names the CAN pins: `nanoh2-minican`, or your own build with the checked pin choice | The status says that the build names the CAN pins |

### Car, Active

| ID | Board | Action | Pass when |
|---|---|---|---|
| `go-active` | all | In the control app, turn Scroll Ack on and set Active | The effective op mode is Active |
| `tx-allowed` | all | Drive with FSD on | All TX gates are open at the same time |
| `timer-ticks` | all | Set Timer mode. Drive with FSD on | The board sends ticks in Timer mode |
| `prompt-3` | all | Set Prompt mode. Drive with FSD on until a hands-on prompt shows | The board sends ticks at hands-on 3 |
| `prompt-4` | all | Let a prompt go on to level 4 | The board sends ticks at hands-on 4 |
| `prompt-5` | all | Let a prompt go on to level 5 | The board sends ticks at hands-on 5 |
| `prompt-clears` | all | Look at the screen at each prompt | The prompt clears after the ticks. On each new level (3 → 4 → 5) one more pair goes out |
| `tx-no-fail` | all | Read the status after the drive | Ticks went out and no tick failed |
| `car-no-alerts` | all | After the drive, look for new alerts and faults on the car screen | No new alert and no new fault |
| `sleep-check` | all | Let the car sleep. See if the glovebox port stays on | You know if the board stays powered while the car sleeps |

### Control app

| ID | Board | Action | Pass when |
|---|---|---|---|
| `app-android` | all | Connect with the control app in Chrome on Android. Read Status, change one setting, read the log | Each step works |
| `app-desktop` | all | Do the same in Chrome or Edge on a computer | Each step works |
| `app-bluefy` | all | Do the same in Bluefy on an iPhone | Each step works |

## Not done yet

- The validation above, on every board except the NanoH2. The T-2CAN passed the owner's test of every feature (2026-11-22), but has no recorded validation run. The MCP2515 and MCP2518FD backends are new code, not a copy of a library.
- The addressable LEDs (ATOM, T-CAN485, Waveshare) and the T-Display LCD show nothing.
- Settings for AP-First, Soft Engage and Abort Guard.
- Sleep, if the glovebox port stays on while the car sleeps.
