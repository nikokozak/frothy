# Frothy

[![CI](https://github.com/nikokozak/frothy/actions/workflows/ci.yml/badge.svg)](https://github.com/nikokozak/frothy/actions/workflows/ci.yml)

Frothy is a small live language and bytecode runtime for ESP32 and RP2040
microcontrollers. The compiler and interpreter run on the board. You send
source code over `115200 8N1` USB serial while the chip keeps running.

You can redefine functions in place while timers stay active, save definitions
to flash with `save`, and inspect a saved board later with `words`, `see`, and
`events`.

- **Documentation and Guide:** [frothy.dev](https://frothy.dev/) · [Six-part Guide](https://frothy.dev/guide/)
- **Browser tools (no local install):** [Flasher](https://app.frothy.dev/flash) · [Editor](https://app.frothy.dev/editor)

## A short live session

This session starts a 100 ms sensor loop, raises the threshold while the timer
runs, replaces `sensor` in place to smooth readings, commits to flash, and
inspects the saved code:

```frothy
threshold is 50
sensor is fn [ adc.percent: $a0 ]

sample is fn [
  here level is sensor:
  print.value: "sensor", level
  if level > threshold [ led.on: ] else [ led.off: ]
]

watch is fn [ every 100 [ sample: ] ]
watch:
```

While `every 100` runs, the prompt stays open:

```text
! sensor:46
! sensor:54
> set threshold to 60
ok
> avg is 50
ok
> sensor is fn [ set avg to (avg * 3 + (adc.percent: $a0)) / 4 ; avg ]
ok
! sensor:50
> boot is fn [ watch: ]
ok
> save
ok
> see sensor
overlay code
to sensor [ set avg to ((avg * 3) + adc.percent: $a0) / 4 ; avg ]
ok
```

Because calls resolve top-level names dynamically, `watch` and `sample` use the
new `sensor` function on the next tick without a reset or re-registration.

## Try without a board (host REPL)

You can test the language and live redefinition on your machine with only a C
compiler (no microcontroller or board SDK required):

```sh
git clone https://github.com/nikokozak/frothy
cd frothy
make host-normal
./build/host/frothy-host-normal
```

Run a quick live redefinition at the `>` prompt:

```text
> bonus is 1
ok
> score is fn [ bonus + 2 ]
ok
> report is fn [ score: ]
ok
> report:
3
ok
> score is fn [ bonus + 4 ]
ok
> report:
5
ok
```

## Quick start with a board

### Option 1: Browser flasher and editor (recommended, no install)

Requires desktop Chrome, Edge, or Opera (Web Serial). RP2040 boards download a
UF2 file, so manual UF2 installation also works from Firefox or Safari.

1. Connect a supported board over a USB data cable and open
   [app.frothy.dev/flash](https://app.frothy.dev/flash).
2. Flash the prebuilt firmware and select **Check Frothy**.
3. Open [app.frothy.dev/editor](https://app.frothy.dev/editor) and select
   **Connect**.

### Option 2: Terminal CLI (macOS and Linux)

Homebrew installs `frothy`, `esptool`, `picotool`, and prebuilt release
firmware together:

```sh
brew install nikokozak/frothy/frothy
frothy doctor
frothy flash esp32_devkit_v1
frothy connect
```

Replace `esp32_devkit_v1` with the CLI board ID from the table below. On Linux,
add your user to the `dialout` group (Debian/Ubuntu) or `uucp` group
(Arch/Fedora) if serial ports report permission denied.

For multi-line `.fr` files, use `frothy send`:

```sh
mkdir my-sketch && cd my-sketch && frothy init
frothy send main.fr --port /dev/cu.usbserial-0001
```

`frothy send` packs each multi-line form onto one wire line, checks every line
against the 511-byte limit before sending, and waits for `ok` after each form.

## Supported boards

| Board | CLI board ID | Chip | USB interface | `$led_builtin` | Radio | Image size |
| --- | --- | --- | --- | --- | --- | --- |
| ESP32 DevKit V1 | `esp32_devkit_v1` | ESP32 | USB-to-UART | LED pin | Wi-Fi, BLE | ~1.3 MB |
| NodeMCU ESP-32S | `nodemcu_esp32s` | ESP32 | USB-to-UART | `nil` | Wi-Fi, BLE | ~1.3 MB |
| Seeed Studio XIAO ESP32C3 | `seeed_xiao_esp32c3` | ESP32-C3 | USB Serial/JTAG | `nil` | Wi-Fi, BLE | ~1.4 MB |
| Seeed Studio XIAO ESP32C6 | `seeed_xiao_esp32c6` | ESP32-C6 | USB Serial/JTAG | LED pin | Wi-Fi, BLE | ~1.6 MB |
| Seeed Studio XIAO ESP32S3 | `seeed_xiao_esp32s3` | ESP32-S3 | USB Serial/JTAG | LED pin | Wi-Fi, BLE | ~1.3 MB |
| Seeed Studio XIAO RP2040 | `seeed_xiao_rp2040` | RP2040 | Native USB | LED pin | none | 430 KB UF2 |
| Arduino Nano RP2040 Connect | `arduino_nano_rp2040_connect` | RP2040 | Native USB | LED pin | Wi-Fi, BLE | 591 KB UF2 |

Board notes:

- **3.3 V logic only.** Do not apply 5 V to any GPIO or ADC pin.
- **No onboard LED on `nodemcu_esp32s` and `seeed_xiao_esp32c3`.**
  `$led_builtin` is `nil` on those boards, so `led.*` raises a type error. Use
  `gpio.write:` with an external LED or stream `print.value:` over serial.
- **USB Serial/JTAG boards (`seeed_xiao_esp32c3`, `seeed_xiao_esp32c6`,
  `seeed_xiao_esp32s3`)** have no hardware flow control. Use `frothy send` or
  the browser editor for multi-line code instead of pasting large blocks into
  `frothy connect`.
- **`seeed_xiao_esp32c3`** omits `trace.*` (no MCPWM capture peripheral) and
  has a smaller pending-code budget (1,114 bytes). Call `ble.off:` before
  `wifi.host:` when hosting an access point, and use `mem` to check free heap
  before combined Wi-Fi and BLE use. Deep-sleep GPIO wake supports GPIO0
  through GPIO5.
- **ESP32 safe boot:** After reset, ESP32 boards print
  `boot: Ctrl-C or BOOT skips saved code` and wait 600 ms. Send Ctrl-C or tap
  BOOT during that window to skip a broken `boot` function. Do not hold BOOT
  through reset, because GPIO0 selects the ROM bootloader.
- **RP2040 boards:** BLE on `arduino_nano_rp2040_connect` requires NINA
  firmware 3.0.0 or newer. RP2040 boards omit `uart.*`, `trace.*`, `pulse.*`,
  `sleep.*`, `watchdog.*`, and `console.uart:`. See
  [frothy.dev/boards/](https://frothy.dev/boards/) for full details.

## Memory model and limits

- **31-bit signed integers only.** Numbers span `-1,073,741,824` to
  `1,073,741,823`, with checked bitwise operators (`&`, `|`, `^`, `~`, `<<`,
  `>>`). There is no floating-point type.
- **Fixed compile-time tables, no garbage collector.** An ESP32 holds 256 user
  slots (192 on RP2040), 128 object entries (96 on RP2040), and 4,096 bytes of
  RAM Text space. When a table fills up, the board stops the form with
  `error: capacity exceeded (4)` and names the table.
- **Use `buffer:` inside loops.** Fresh `Text` values keep an object entry
  until the next `save`, `clear`, or reboot. A `buffer:` reserves fixed bytes
  once and updates them in place with `buffer.set:` and `buffer.append:`.
- **Radio heap:** Core language operations use fixed tables, while Wi-Fi and
  BLE stacks use target heap. Run `mem` at the prompt to check live table usage
  and free heap. Full per-board caps live at
  [frothy.dev/limits/](https://frothy.dev/limits/).

## Console I/O and UART routing

- **`print.value: "label", int`** writes `label:<int>\n` directly to serial
  without allocating `Text` or `Bytes`. Event handlers prefix async lines with
  `! `. The browser editor **Plot** tab charts these lines live.
- **`console.read-line:`** reads one line from the active console as temporary
  `Bytes` without evaluating it as Frothy source. Copy it with `text.pack:` or
  into a `buffer:` if you need to keep it past the current form.
- **`console.uart: tx, rx, baud`** moves the live REPL onto another 3.3 V UART
  pair (use a level converter such as a MAX3232 for true RS-232 voltages). Put
  it in `boot` and run `save` to persist the route, or run `console.default:`
  to return to the default console.

## Editors and tools

| Tool | Details |
| --- | --- |
| **Browser editor** | [app.frothy.dev/editor](https://app.frothy.dev/editor) connects over Web Serial with Run Line/File, Plot, live Controls, and local agent audition. |
| **Terminal and any editor** | Edit `.fr` files locally, send them with `frothy send`, and use `frothy connect` or any `115200 8N1` serial monitor (`screen`, `tio`). |
| **VS Code extension** | Install **Frothy** (publisher `NikolaiKozak`), or build version `0.5.4` from source with `make vsix` and install `editors/vscode/frothy-0.5.4.vsix`. |

## Build firmware from source

Building the CLI or custom firmware from this repository requires Go (for the
CLI) and the target SDK:

```sh
git clone https://github.com/nikokozak/frothy
cd frothy
make cli
frothy bootstrap    # installs ESP-IDF under ~/.froth/ (~20 min, no sudo)
frothy doctor
frothy flash esp32_devkit_v1 --port /dev/cu.usbserial-0001
```

RP2040 source builds use Arduino-Pico `4.6.0` instead of ESP-IDF:

```sh
arduino-cli core install rp2040:rp2040@4.6.0 \
  --additional-urls https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
frothy flash seeed_xiao_rp2040
```

`arduino_nano_rp2040_connect` also requires its pinned NINA libraries:

```sh
arduino-cli lib install \
  WiFiNINA@2.1.1 ArduinoBLE@2.1.0 Arduino_SpiNINA@0.0.2
frothy flash arduino_nano_rp2040_connect
```

## Codebase layout and footprint

The core C runtime in `src/` contains about 32,000 lines across 25 `.c` files
and 24 `.h` files with no external C runtime dependencies beyond standard
headers and the target SDK.

To read the kernel end to end, follow these files in order:
`src/tagged.h` -> `src/slot.h` -> `src/parse.c` -> `src/compile.c` ->
`src/vm.c` -> `src/repl.c` -> `src/persist.c`.

- `src/`: core runtime, parser, compiler, VM, image, persistence, slots, and
  tagged values.
- `profiles/`: compile-time feature and table-capacity profiles per target.
- `boards/`: physical board definitions and pin constants.
- `targets/`: host, ESP-IDF, and Arduino-RP2040 platform implementations.
- `cmd/frothy-session/`: the `frothy` CLI (Go).
- `editors/vscode/`: the VS Code extension.
- `tools/build-flasher-bundle.sh`: builds firmware segments and `manifest.json`
  for the web flasher.
- `test/`: core C tests, Unity tests, transcript replays, and library e2e
  fixtures.

Human serial interaction is the primary interface. The CLI, VS Code extension,
and browser editor all talk to the same plain serial prompt.

## Tests and checks

Run `make help` to list common targets. The standard check suite covers C,
transcript replays, Go, and the VS Code extension:

```sh
make test                                # core C suite
make test-unity                          # Unity host binaries
make test-host-normal                    # roomy host profile
make test-esp32-plain-host-transcript    # ESP32 transcript replay
make test-lib-e2e                        # library extension e2e fixture
go test ./cmd/... ./internal/...         # Go CLI packages
(cd editors/vscode && npm test)          # VS Code extension
```

## Status

Frothy is pre-alpha (`v0.1.24`). The saved flash image format can still change
between releases, so keep `.fr` files as your source backup.

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md) for setup instructions, test commands,
and the native naming charter. Report bugs or propose boards and libraries on
[GitHub Issues](https://github.com/nikokozak/frothy/issues/new/choose).

## License

Frothy is released under the [MIT License](LICENSE).
