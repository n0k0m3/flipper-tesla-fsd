# Bench car

The bench car is a test firmware for a LilyGO T-2CAN. It plays a car for one BLE board on a bench. It sends the car frames that [Torque Ack](../README.md#torque-ack) needs, reads each frame that the board sends, and prints PASS or FAIL on the USB console.

**Warning:** never connect the bench car to a car. It sends false steering and Autopilot frames.

**Status: not tested on hardware.** The host test passes, and the project builds.

## Wiring

Connect the T-2CAN to the board under test only. No car and no third board on the bus.

| T-2CAN, CAN B terminal | Unit Mini CAN of the board under test |
|---|---|
| H | CAN-H |
| L | CAN-L |
| GND | GND |

Termination: the T-2CAN has a fixed 120 ohm resistor. The Mini CAN has 120 ohm (R1) while R1 is still fitted. With no power, measure about 60 ohm between H and L. If R1 is removed, add 120 ohm between H and L.

Power each board over its own USB port. The T-2CAN goes to the laptop.

## Build and flash

1. Install ESP-IDF v5.5 with the target `esp32s3`, and run `. $IDF_PATH/export.sh`.
2. Go to `ble-board/bench-car/`.
3. Run `idf.py -B build build`.
4. Run `idf.py -B build -p <port> flash monitor`. The report starts.

The image is `build/bench-car.bin`. `tools/build-boards.sh` does not build this project.

## Run

1. Flash the board under test with the firmware that you want to test. Pair the phone with it.
2. In the app, turn Torque Ack off and set the mode to Listen-Only.
3. Start the bench car: flash it, or press RST.
4. Do what the last `DO` line says. The bench car sees the result on the bus and goes on by itself. It repeats the line every 10 s.
5. After a `WAIT` line, do not touch the app for the time in that line. A write of the settings can delay an echo.
6. Read the `RESULT` line. Then turn Torque Ack off.

You act 5 times: turn Torque Ack on and set Active, set Listen-Only, set Active, turn Torque Ack off, turn Torque Ack on. The time limit is 10 minutes for the first step and 3 minutes for each other step. The part with no owner step takes 79 s.

## Read the output

| Line | Meaning |
|---|---|
| `DO` | Your next step |
| `WAIT` | Do nothing in the app |
| `PASS`, `FAIL` | One phase: what the bench car wanted and what it got. `slowest` is the longest time from a car frame to its echo |
| `BAD` | A wrong frame of the board, the car frame before it, the time between them, and each rule that it breaks |
| `RESULT PASS` | All phases passed |
| `RESULT FAIL` | The board broke a rule, or an owner step had no effect. Do not connect the board to a car |
| `BENCH`, `RESULT NONE` | The bench has a problem, for example the wiring. This is no result for the board |
| `INFO` | Bus errors in this run. 0 is normal. A few can come when the board changes its mode |

A line `late: the car already sent its next frame with this counter` is the most important one to report. The board must remove an echo before that can happen.

If bursts are missing, read the event log of the board in the app. The line `TORQ an echo did not leave the board` means that the board could not send an echo in time and started its CAN controller again.

## What it checks

The phases are in `BENCH_SCENARIO` in `main/bench_car.h`. The limits come from the README of the BLE board. They are written there a second time, and not taken from `scrl_torque.h`, so an error in that file shows here.

- **Each echo.** ID `0x370`, 8 bytes, the counter, the checksum, the torque value, and no change in any other bit. At most one echo for each car frame.
- **Delay.** An echo ends at most 25 ms after the start of its car frame. The board gives an echo to its controller only while the car frame is at most 10 ms old. It removes an echo that waits in its controller for 10 ms, and its CAN task then looks every 2 ms. A normal echo needs a few ms. After 40 ms the car sends its next frame, with the counter of the echo.
- **Bursts.** One torque value in a burst, in the order 2200, 2230, 1900, 1870. A burst lasts at most 1.5 s. Then no echo for 1.5 s. The first burst can have any of the four values, because the board can be on since before the run.
- **Silence.** Each silent phase closes one gate and leaves the others open: EPAS AP bits, DAS AP state, hands-on state, an old `0x39B`, the car torque, Listen-Only, and the Torque Ack switch. After a wrong checksum, a counter jump or a wrong length, no echo comes before 25 good frames. After a pause of all car frames for 400 ms, no echo comes for 200 ms.
- **Other frames.** Any frame that is not a standard `0x370` is a FAIL.

The bench car sends `0x370` every 40 ms, `0x39B` every 480 ms and `0x257` (80 km/h) every 120 ms. Without the speed, the board takes AP state 6 for Autopark and sends nothing.

It does not check these points:
- The reaction of a car to the echoes.
- The new count of 25 frames after a mode change or a bus-off. The bench car does not see when these happen.
- How the board removes an echo that waits in its controller. The bench car only sees that no late echo comes.
- The Autopark pause and the Tesla update pause.
- The block of the scroll ticks on this bus. The bench car sends no `0x3C2`, so the board has no frame to make a tick from.

## ACK

The board under test sends no ACK bit in Listen-Only. A normal CAN sender then repeats its frame without end, and the board sees the same counter again and again. So the bench car runs its CAN controller in self-test mode (`enable_self_test`): a missing ACK is no error there.

The ESP-IDF v5.5.6 sources and the ESP32-S3 manual (section 31.5.1) show these points:
- Self-test mode is like normal mode, but a missing ACK makes no error. The driver gives the send command once for each frame.
- `fail_retry_cnt = -1` repeats a frame only after a real bus error or a lost arbitration. The board did not get that frame. Single shot (`0`) would lose it.

Only the hardware can show these points:
- The bench car sends the ACK for the echoes in self-test mode. The manual names no difference to normal mode here.
- A board in Listen-Only takes a frame that has no ACK.

If the first point is wrong, the board drops each echo after one attempt. The run then fails with missing echoes, and the `INFO` line shows many bus errors. If the second point is wrong, the frame count in the app does not go up in Listen-Only. The phase `Listen-Only` then proves less.

## Put the normal firmware back

Do one of these:

- In `ble-board/`, run `tools/build-boards.sh lilygo-t2can`. Then run `esptool.py --chip esp32s3 -p <port> write_flash 0x0 build/out/scrl-lilygo-t2can-full.bin`.
- Use the flash site https://scrl-flash.surge.sh.

Both erase the settings and the passkey of the T-2CAN. Read the new passkey on the USB console and pair again.

To keep them, run `idf.py -B build/lilygo-t2can -D SDKCONFIG=build/lilygo-t2can/sdkconfig -p <port> flash` in `ble-board/` after the build. The bench car uses the partition table of the BLE board and does not write to its settings partition. This helps only when the T-2CAN had the BLE board firmware before.

## Test

`make -C test check` in the repo root runs `test_bench_car`. It plays the same scenario against the real frame code of the board (`scrl_proc.cpp`) on the host. Then it runs boards with one defect each, and the bench car must fail every one.
