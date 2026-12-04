# RemoteTubeAmplifaier

[Русская версия](README.md)

> **Current version — API 13: band-switch reed-zone centering, relative movement and command queue.** The new homing flow still needs a full bench check — see [Project status](#project-status).

![Wiring diagram](img/scheme.svg)

The diagram with the power-up sequence and the pin table (in Russian): [docs/scheme.html](docs/scheme.html).

**User manual** (in Russian: assembly, first start, operation): [docs/manual/manual.pdf](docs/manual/manual.pdf),
LaTeX source `docs/manual/manual.tex`, build with `docs/manual/build.sh`.

A Waveshare ESP32-S3-ETH controller for a vacuum tube power amplifier based on the R-140. It retunes the pi-network
(variable capacitor, variometer, band switch) to the selected frequency, controls the amplifier
power-up sequence and PTT enable. Operation and tuning are done from a web page served by the
controller itself.

> Work in progress. The current board is Waveshare ESP32-S3-ETH; the user has confirmed a TCI
> connection. A complete check with servos, relays and the amplifier is still required — see [Project status](#project-status).

## Features

- **Frequency table** in 25 kHz steps across the 160–10 m amateur bands and the 190 m (1600–1775 kHz) and 100 m (2900–3200 kHz) bands; one band is shown at a time.
- **Frequency-based retuning**: selecting a frequency moves the variable capacitor, the variometer and the band switch to the positions saved for it. Frequency selection and tuning work only with the amplifier on and warmed up.
- **SunSDR2 DX / TCI**: the controller receives frequency, modulation and radio state from ExpertSDR on a computer. Auto selects a memory covering ±12.5 kHz; in Auto + Tuning mode a memory click sets its center frequency on the radio.
- **Tuning mode**: the capacitor and the variometer are turned with sliders and ±1/±10/±100 step buttons, the band switch with buttons 1–5 and the LF boost with a checkbox; the best setting is saved for the frequency.
- **Power-up sequence**: "On" → 220 V relay → 10 s pause → soft start (short-circuit the start-up resistor) and anode power supply on → 4-minute tube warm-up (controls and PTT locked) → 3000 V anode voltage on the tube → PTT enable.
- **Hardware PTT permission**: the transceiver drives the amplifier PTT through the NO contacts of relay 6 (`PTT_IS_AVAILABLE`). The ESP32 only enables or blocks permission: warm-up, protection, memory state and servo interlocks are checked independently of the current PTT request.
- **LF boost**: relay 4 adds low-band capacitors on 160 m and 190 m. It is switched by the "LF boost" checkbox in tuning mode and stored in the frequency memory together with the servo positions.
- **Cool-down**: "Switch off" always removes the anode voltage and the anode power supply but keeps 220 V on for 5 minutes to cool the tube; a "Switch off immediately" button appears next to it.
- **Protection**: a trip removes the 3000 V and blocks PTT (latched until reset from the web page); after a reset the anode voltage is switched on again when the amplifier is ready.
- **Status on the page**: power-up stage with countdown, mains, anode supply, 3000 V anode, LF boost, PTT and the reason it is blocked, protection, link to each servo.
- **Band switch position-1 sensor**: at startup, after link recovery and before amplifier power-up, the controller records both stable edges of the reed's active zone and returns to its midpoint. If the edges or return are not confirmed, the position stays unknown and PTT remains blocked.
- **Service**: separate "Move servo shaft to 0°" and "Find position 1 by reed sensor" actions, next/previous checks, reed state, homing/alignment progress, errors and queued commands.
- **Settings storage** in the ESP32 flash; the table can be downloaded to a file and uploaded back (to move it to another board).
- Layout for desktop and phone.

## Hardware

| Part | What is used |
|---|---|
| Controller | Waveshare ESP32-S3-ETH (ESP32-S3, 16 MB flash, 8 MB PSRAM); Ethernet W5500, DHCP |
| Transceiver | SunSDR2 DX; TCI connection through ExpertSDR on a computer |
| Variable capacitor | Feetech STS3215 servo, ID 1, 190° (180° + 10° margin) |
| Variometer | Feetech STS3215 servo, ID 2, 190° (180° + 10° margin) |
| Band switch | Feetech STS3215 servo, ID 3, 5 positions 180° apart (half a servo turn per step), no end stops |
| Switching | one optocoupled 8-relay module |
| Network | Ethernet on W5500, address via DHCP; Wi-Fi disabled |

The board's RJ45 connects to its built-in W5500. The controller, the computer running ExpertSDR
and SunSDR2 DX connect to the local network. ExpertSDR hosts the TCI server: enter the computer's
IP address and TCI port in the controller settings.

## Wiring

Pins for the Waveshare ESP32-S3-ETH. All relays are switched on by a **low** level at the module input.
GPIO33–37 on this board are used by the PSRAM (OPI) and are unavailable.

| Connection | GPIO | Contact | Contact | GPIO | Connection |
|---|---|---|---|---|---|
| — | IO20 | 1 | 40 | VBUS | 5 V from USB |
| — | IO19 | 2 | 39 | VSYS | board power input |
| servo bus: ground | GND | 3 | 38 | GND | — |
| servo bus: receive, to RXD | IO48 | 4 | 37 | 3V3_EN | do not use |
| servo bus: transmit, to TXD | IO47 | 5 | 36 | 3V3 | 3.3 V supply |
| — | IO46 | 6 | 35 | IO21 | board RGB LED |
| — | IO45 | 7 | 34 | IO17 | — |
| — | GND | 8 | 33 | GND | — |
| relay 5 — 3000 V anode | IO42 | 9 | 32 | IO16 | — |
| relay 4 — LF boost | IO41 | 10 | 31 | IO18 | — |
| relay 3 — anode PSU power | IO40 | 11 | 30 | CHIP_PU | board reset, do not use |
| relay 2 — soft start | IO39 | 12 | 29 | IO15 | relay 6 — PTT permission (NO in the PTT line) |
| — | GND | 13 | 28 | GND | — |
| relay 1 — 220 V mains | IO38 | 14 | 27 | IO3 | — |
| PSRAM (do not use) | IO37 | 15 | 26 | IO2 | — |
| PSRAM (do not use) | IO36 | 16 | 25 | IO1 | — |
| PSRAM (do not use) | IO35 | 17 | 24 | IO0 | — |
| — | GND | 18 | 23 | GND | — |
| PSRAM (do not use) | IO34 | 19 | 22 | IO44 | input: band switch position-1 photo sensor |
| PSRAM (do not use) | IO33 | 20 | 21 | IO43 | input: amplifier protection |

IOxx are ESP32 GPIO numbers as used by the firmware; "contact" is the number printed on the board next to the header.
Hold the board as in the Waveshare pinout drawing (USB-C at the top): contacts 1–20 run down the right side,
21–40 run up the left side. Each table row shows two contacts that sit opposite each other.
The W5500 signals are already wired inside the board and reserved for Ethernet.

Relays 1–5 use IO38, IO39, IO40, IO41, IO42; relay 6 (PTT permission) uses IO15. Relays 7 and 8 are free.
The free pins IO0–IO3, IO16–IO18, IO45, IO46 can be used for relays 7 and 8 and other needs.
IO19 and IO20 are the board USB data lines; do not use them.
Pins are set by constants at the top of the sketch.

### Servo bus

All three STS3215 share one half-duplex bus (1 Mbit/s): each servo has two parallel connectors,
and the servos are daisy-chained.

The servos are connected to the ESP32 through a Waveshare Bus Servo Adapter (A):

```
ESP32 IO47 (TX) ─── TXD ┐
ESP32 IO48 (RX) ─── RXD ├ adapter (jumpers in position A) ── servo port ── servo ── servo ── servo
ESP32 GND ───────── GND ┘                │
                                         └── DC 12 V (servo power supply)
```

- **TX to TXD, RX to RXD**: the adapter labels are from the controller side, this is not a mistake.
- **Jumpers** on the 6-pin header in position A: the RXD/TXD row is connected to the middle row (U1RXD/U1TXD). In position B the bus is driven by a computer through the adapter's USB-C (handy for testing servos and changing IDs).
- **Servo power**: a supply at the servo voltage (12 V for 12 V STS3215, check the label) with enough current (up to 2–3 A per servo when stalled). The adapter is rated 9–12.6 V; at 14.5 V the servo reports a voltage error. Do not power the servos from the ESP32.
- **Common ground** between the adapter and the ESP32 is required (GND pin of the UART header).
- The adapter UART header uses 3.3 V levels, no level shifting needed. The adapter does not provide 5 V for the ESP32.

### Relay module

The module is an 8-channel optocoupled board with SRD-05VDC-SL-C relays. Its inputs are
**active low**: `LOW` turns a relay on, `HIGH` turns it off. This is `RELAY_ACTIVE_LEVEL = LOW`
in the firmware.

Power is split:

- **VCC** (header next to IN1) — from the ESP32 **3.3 V**: this feeds the optocoupler LEDs. Never apply 5 V to VCC: with a low input level, 5 V would reach the GPIO through the optocoupler.
- **JD-VCC** — from a separate **5 V** supply (1 A or more: eight energized relays draw about 0.5–0.6 A). The supply negative goes to GND next to JD-VCC.
- **Remove jumper Jmp1** (VCC–JD-VCC) on the module, otherwise the two supplies are tied together.
- **Do not connect the module GND to the ESP32.** The input is current-driven, not voltage-driven: inside the module there is a chain VCC → R2 → optocoupler LED DA → indicator LED VD2 → IN input (see the module schematic). When the firmware drives the pin low, current flows from the ESP32 3.3 V through this chain into the GPIO and returns to the ESP32 ground; no separate GND wire is needed. The module GND is the output-side ground (phototransistor emitter, driver Q1, coils) and takes no part in the input circuit. Connecting it to the ESP32 ties the ESP32 ground to the 5 V supply ground and defeats the optocoupler isolation.
- Do not power the coils from the ESP32 supply: there is not enough current and the board supply will sag.

At startup the firmware first sets the inactive level (`HIGH`) and only then switches the pin to output, so the relays do not click when the board powers up.

If a relay switches unreliably from 3.3 V (the optocoupler LED plus the input diode drop too much voltage), put a buffer such as ULN2803A between the GPIOs and the module inputs and power VCC from 5 V. Never feed 5 V to VCC directly while the GPIOs are 3.3 V.

### Relays and inputs

The normal signal path is **transceiver PTT → relay 6 COM/NO contacts → amplifier PTT**. The controller only grants or blocks permission: relay 6 is energized while `pttBlockReason()` is empty and opens when the amplifier is off, during soft start, warm-up, protection, capacitor/variometer retuning, band-switch movement or unknown position, homing/alignment, loss of servo links or auto-mode waits. There is no page test request, and there is also no sensor confirming the amplifier relay's physical state. GPIO44 is the band-switch position-1 reed sensor input (active LOW, `INPUT_PULLUP`, `SWITCH_HOME_ENABLED`).

Relay sequence: 1 — amplifier 220 V; 2 — soft start; 3 — anode power supply 220 V; 4 — LF boost; 5 — 3000 V to the tube; 6 — PTT permission. On protection only relay 5 opens and the anode supply stays on; on power-off relays 5 and 3 open while 220 V (relays 1 and 2) stays on until cool-down ends.

- Never apply more than 3.3 V to IO43: bring the protection signal in through a dry contact or an optocoupler to GND.

## Build and flash

You need [arduino-cli](https://arduino.github.io/arduino-cli/) (or the Arduino IDE) and the ESP32
core 3.x (`esp32:esp32`). TCI requires WebSockets by Links2004, version 2.7.2:

```bash
arduino-cli lib install "WebSockets@2.7.2"
```

1. For Wi-Fi only (`USE_ETHERNET 0`), create `esp32-backend/secrets.h` (it is in `.gitignore`). Ethernet builds do not need this file:

   ```cpp
   #pragma once
   const char *WIFI_SSID = "network name";  // the ESP32 supports 2.4 GHz only
   const char *WIFI_PASS = "password";
   ```

2. Build the firmware and upload it together with the web page files (`esp32-backend/data`) with one command:

   ```bash
   tools/flash.sh               # build, upload firmware and page files
   tools/flash.sh build         # build only
   tools/flash.sh firmware      # build and upload the firmware only
   tools/flash.sh www           # upload the page files only
   tools/flash.sh monitor       # serial monitor
   tools/flash.sh -p /dev/ttyACM1 all   # another port
   ```

   Close the serial monitor before uploading. Later the files can be updated without a cable: "Service" block on the page → "Upload files". If the files are missing (for example, after a full flash erase), the board serves a fallback page with an upload form.

3. Open the serial monitor (`tools/flash.sh monitor`): the board prints the address it got from the router, `IP: 192.168.x.x`. Open it in a browser. It is convenient to reserve this address for the board in the router settings.

The current sketch already selects `#define USE_ETHERNET 1`; its `ETH_*` pins match the built-in W5500 on Waveshare ESP32-S3-ETH.

Servo speed and acceleration are the `SERVO_SPEED` and `SERVO_ACC` constants; warm-up
and cool-down durations are `WARMUP_MS` and `COOLDOWN_MS`.

> For debugging, warm-up and cool-down are currently shortened to 10 s (`WARMUP_MS`, `COOLDOWN_MS`, marked "ОТЛАДКА").
> Set them back to 240000 (4 minutes) and 300000 (5 minutes) before running the amplifier.

## First start

1. **Servo IDs.** All servos ship with ID 1. Connect them to the bus one at a time and change the ID in the "Service" block of the page: variometer to 2, band switch to 3. The capacitor stays at 1. "Find servos" shows which servos respond.
2. **Initial band-switch setup.** Set the mechanism manually to position 1, check the reed wiring and press "Find position 1 by reed sensor". The controller records both stable signal edges, computes the active-zone midpoint and returns the shaft there. If the reed is active at startup, it finds both exits from that zone, scanning about 90° on each side of the start point. Position 1 is confirmed only after the reed is active at the midpoint.
3. **Check positions.** Use "next/previous" to check each 180° detent. If the servo link is lost, the position becomes unknown and position 1 is searched again after the link returns. PTT stays blocked if homing fails.
4. **Frequency tuning.** Turn on "Tuning mode", select a frequency, adjust the capacitor, the variometer and the band switch position, enable "LF boost" if needed, press "Save". Tuned frequencies are marked with a green bar.
5. **Backup.** In tuning mode, "Download" saves the table to `tubeamp-points.csv` (`frequency;capacitor;variometer;switch;LF boost`), "Upload" restores it. Files in the older format without the last two columns are read as "switch unset" and "LF boost off".

## SunSDR2 DX over TCI

Enable the TCI server in ExpertSDR on your computer. In the amplifier page, enable Tuning mode and enter the **computer's IPv4 address** and the configured TCI port (initial form value: 50001) in the SunSDR2 DX / TCI section. Enable the connection and save. Settings persist in ESP32 flash; they can be edited while the amplifier is off. Allow access to the TCI port through the computer's firewall if needed.

The main page shows TCI connection status, radio on/off/unknown, frequency in MHz to 1 Hz and modulation for **RX1 / VFO A**. The radio frequency and the amplifier's selected memory frequency are displayed separately. The ESP32 connects even when no browser is open, retries every 5 seconds after failures and uses a WebSocket heartbeat. A successful connection does not imply that the radio is on: its state is unknown until START/STOP is received. Frequency and modulation are hidden when disconnected or stopped.

Connection settings are separate from the servo settings CSV. Update all three page files together with the firmware (API 13).

## Position control modes

**Вручную** (Manual) and **Авто по TCI** (Auto via TCI) are independent of the **Режим настройки** (Tuning mode) checkbox. The control mode persists in flash; the initial default is Manual.

Manual mode selects amplifier memories with page buttons. Tuning mode additionally enables servo controls and saving. Auto follows RX1 / VFO A: each memory covers ±12.5 kHz around its frequency, with the higher memory winning a shared boundary. An unconfigured memory is never replaced with an adjacent configured one.

Auto blocks the hardware PTT permission when the radio is unavailable, off or unknown, frequency is missing, the matching memory is not fully saved (capacitor, variometer and switch), a frequency request is pending, or retuning has not finished. Existing warmup, protection and servo fault interlocks remain active, including in Tuning mode. Use Manual for initial tuning of an unsaved memory under a carrier.

If the memory changes during transmission, amplifier PTT drops and movement waits for the radio PTT to be released. Auto applies the current memory after warmup; it does not follow frequency with the amplifier off. Changes within the same memory do not resend motor targets.

In Auto + Tuning mode, clicking a memory sends its center frequency to the radio. Motors apply the memory after a fresh TCI frequency confirmation. Turning the radio dial never snaps its frequency to a memory center. Failed requests keep PTT blocked; retry the selection. Leaving Tuning mode, changing control mode or connection settings cancels pending requests; queued commands do not carry into a new connection.

## Web journal

Open **Журнал** (Journal), then check **Записывать логи** (Record logs). This setting persists in flash and is restored before network and TCI startup. The journal records startup, network, amplifier and servo events, TCI connection/frequency/modulation changes and API errors. Timestamps show uptime since ESP32 startup.

The journal refreshes every second while its tab is open. **Скачать логи** downloads `tubeamp-log.txt`. Disabling recording keeps existing messages available. RAM holds the latest 64 lines, up to 255 bytes per line, replacing old lines when full. Messages start fresh after reboot; only the checkbox is saved in flash. Update the firmware and all three page files together (API 13).

## HTTP API

Responses are JSON. Capacitor and variometer positions are in steps 0..2162 (190° = 180° travel + 10° margin).

| Method | Purpose |
|---|---|
| `GET /api/state` | full current state: frequency, positions, mode, power-up stage, relays (`power`, `soft`, `anodePsu`, `anode`, `lf`), protection, PTT permission (`pttAllowed`, `pttReason`), servo links; for the band switch: reed level, position validity, homing/alignment, retry-to-target status, queue depth and error |
| `POST /api/tci` | save form-urlencoded `host`, `port`, `enabled=0\|1` in tuning mode; returns current state |
| `GET /api/logs`, `GET /api/logs/download` | current UTF-8 journal; the second address downloads a text file |
| `POST /api/logs?enabled=0\|1` | persist recording setting; returns state with `logsEnabled` |
| `GET /api/table` | bands and points `[frequency, capacitor, variometer, saved, switch, LF boost]` |
| `POST /api/select?freq=<kHz>` | select a frequency |
| `POST /api/mode?tuning=0\|1` | tuning mode |
| `POST /api/control?mode=manual\|auto` | persist the position control mode |
| `POST /api/move?cap=&vario=&sw=&lf=` | manual control (tuning mode only); `lf=0\|1` switches the LF boost |
| `POST /api/save`, `POST /api/reset` | save or reset the setting for the current frequency |
| `GET /api/points.csv`, `POST /api/points.csv` | table download and upload |
| `POST /api/power?on=0\|1[&force=1]` | switch on; switch off with cool-down; `force=1` switches off immediately |
| `POST /api/protection/reset` | reset a latched protection trip; anode voltage is switched on again when the amplifier is ready |
| `POST /api/www` | upload web page files (multipart) |
| `POST /api/servo/scan`, `POST /api/servo/id?from=&to=` | servo scan and ID change |
| `POST /api/switch/zero` | move only the band switch servo shaft to 0°; logical position becomes unknown |
| `POST /api/switch/home` | find both active-zone edges, return to their midpoint and confirm position 1 |
| `POST /api/switch/jog?dir=next\|prev` | step the band switch one position forward/back (180°) |

The `tci` object in `/api/state` contains `host`, `port`, `enabled`, `link` (`disabled`, `connecting`, `connected`, `disconnected`, `error`), `running` (boolean or null), `frequency` (Hz or null) and `modulation` (string or null). Frequency and modulation are null when disconnected or stopped. Until START/STOP arrives, `running` is null while live frequency and modulation may be available.

## Project status

**The current version (API 13) is implemented; bench checks for both reed-zone edges, midpoint return and switch movement are still required.** Older test results refer to previous revisions.

The current hardware is Waveshare ESP32-S3-ETH with W5500 Ethernet and SunSDR2 DX through
the ExpertSDR TCI server on a computer. The user has confirmed a TCI connection. The firmware
builds for ESP32-S3 in C++17; memory-selection, TCI-protocol, journal and page-logic tests pass.
Servo operation through the adapter, ID scan/change, movement and power-loss recovery were checked earlier.

The servos can be tested from a PC without the ESP32: adapter jumpers in position B, USB-C to the PC,
`tools/sts-servo.py scan` (find), `regs ID` (registers), `goto ID GOAL` (move), `powercut ID` (power loss
during rotation). Requires pyserial.

A complete test of automatic retuning on the current board with servos, relays, the protection input
and the amplifier is still needed. The servos are unavailable in the user's latest check.
TCI frequency reception, Manual/Auto modes and setting the radio frequency from a memory are implemented.

## Previous version

The `py_server/`, `py_client/` and `common/` directories are the previous generation of the
project: a Raspberry Pi with stepper motors and Mechaduino boards, retuning to the frequency of a
Flex-6400 transceiver. It is no longer developed.

![Previous version diagram](img/sch1.png)
