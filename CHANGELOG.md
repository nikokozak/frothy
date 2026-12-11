# Changelog

All notable changes to Frothy are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/); versions are the `vX.Y.Z` git
tags described in the "Releasing" section of CONTRIBUTING.md.

## [0.1.24] - 2026-12-10

**Upgrade from v0.1.23.** This version changes the instruction format to 3 and
changes the profile hash of every profile. A board with a v0.1.23 saved image
answers `other release (27)` until you send your source again and run `save`.

### Added

- **Checked bitwise operators on integers.** `&`, `|`, `^`, `~`, `<<`, and `>>`
  operate on 31-bit signed two's-complement integers (`-1073741824` to
  `1073741823`). The operator order from highest to lowest is `~`, `* / %`,
  `+ -`, `<< >>`, `&`, `^`, `|`, and `< <= > >= = <>`. The expression
  `flags & 1 = 1` therefore groups as `(flags & 1) = 1`. Shift counts outside
  `0` to `30` fail with `bad value (3)`. A left shift outside the integer range
  fails with `out of range (1)`.

### Changed

- **Word names cannot contain `&`, `|`, `^`, or `~`.** The parser reads these
  characters as bitwise operators.
- **The profile hash changes on every profile.** `make test-profile-hashes`
  checks the host values: `host_normal` 0b3768b4, `host_small` c18cdc71,
  `esp32_plain` 9c0431ad, `esp32c3_plain` 496b6dee, `rp2040_plain` 9fc3d6e3,
  and `rp2040_nina` 44a3073e.

### Fixed

- **Console typeahead holds one full input line and its `CR LF`.** On ESP32 and
  RP2040 boards, sending a valid line longer than 128 bytes during `wait:` or a
  loop could drop the newline and leave the board waiting for input.
- **Safe-point events count on top of the active program call depth.** A deep
  program interrupted by an event fails cleanly with `overflow (5)` when the
  combined calls pass the limit.
- **`see` puts parentheses around a left-side zero-argument call.** Expressions
  such as `(z:) + (y:)` print as `(z:) + y:` and parse back to the same code,
  while nested argument calls stay within the expression depth limit.
- **Long REPL expressions without spaces reach the compiler.** On compiler
  builds, an expression line with no spaces longer than the profile's name
  limit no longer fails early with `out of range (1)`.

## [0.1.23] - 2026-10-21

**Upgrade from v0.1.22.** This release changes the saved image and the
profile hash of every profile, and it has no migration. A board with a
v0.1.22 image answers `other release (27)` and does not load the image. The
image stays on the board until `save` or a wipe.

1. Before you update, keep your source: the editor project or your `.fr`
   files. `see` is not a full backup.
2. Flash v0.1.23. The browser flasher erases all flash on ESP32 boards, so
   the board then starts empty.
3. Install your libraries again.
4. Send your program again.
5. Set again the state that your program needs: cell contents, records, and
   `wifi.save` credentials after a browser flash.
6. Type `save`. Do not type `save` first: a `save` before you send your
   program writes an empty program over the old image.

If you updated without your source, do not type `save` or a wipe command.
When the flash did not erase the old image, the image stays on the board, and
v0.1.22 firmware can read it again.

### Added

- **`print` writes an integer, and `print.value` writes one named line.**
  `print: 42` writes `42`. `print.value: "light", 512` writes `light:512` and LF
  in one write, so an event cannot print inside the line. Neither word makes a
  Text or Bytes value, so a loop can print for as long as it runs. A label has
  1 to 48 bytes: a letter or `_` first, then letters, digits, `_`, `.` or `-`.
- **A saved word keeps its parameter names.** Before, after `save` and a
  restart or `restore`, `see` showed the parameters of a saved word as `arg0`,
  `arg1` and so on. Now the saved image holds the names, and `see` shows the
  names that you wrote. A parameter can have the name of a local, such as
  `local0`. Then `see` adds `_` to the local's name, so its source still
  defines the same word. The saved image moves to a new format (payload 6, envelope
  3): a v0.1.22 image answers `other release (27)`.
- **A buffer keeps a value that changes many times.** `reply is buffer: 256`
  makes a buffer that holds up to 256 bytes. Six words use it:
  `buffer.set`, `buffer.append`, `buffer.length`, `buffer.capacity`,
  `buffer.at` and `buffer.equals?`. A value can be Text, Bytes, an integer or
  a buffer. A value that does not fit answers `capacity exceeded (4)` with the
  note `buffer is full (limit 256 bytes)`, and the contents do not change. A
  buffer takes no new storage after its definition, so a loop or an event
  body can change it for as long as it runs. A definition with the same
  capacity keeps the buffer and empties it, so a file can run again and
  again. A save keeps the current contents of a buffer that only the user
  tier holds. A library buffer, and a buffer that both tiers hold, goes back
  at each save to its contents in the library image. A library Cells value
  does the same. A buffer takes its capacity from the Text pool, and
  `mem objects` shows the total in the new row `objects.buffers.used`.

### Changed

- **The note of `other release (27)` names the next step.** After an update
  that changes the saved image, `restore` answers `other release (27)`. The
  note now says `the image comes from another release -- send your source
  again, then save`. Before, the note said that `save` writes a new image. A
  `save` before you send the source again saves an empty program.
- **A loop can make Bytes values for as long as it runs.** Before, a board
  failed after about 1,024 Bytes values since the last restart or save, also
  when no value was in use. It answered `capacity exceeded (4)` with the note
  `Bytes table is full (limit 8)`. Now each loop pass, each event body and each
  failed `attempt` body frees the Bytes values that it made. A loop that calls
  `i2c.read` has no pass limit, and an `on` body can loop over
  `bytes.from-byte`.
- **`set` of a local refuses a Bytes value.** The next loop pass can free the
  value while the local still names it. Make the value with `here` in the loop
  body. The error is `not saved (13)`, with a detail that names this fix.
- **Each loop level uses one of the 16 locals of its word.** A word with 16
  locals and a loop answers `capacity exceeded (4)` with the note
  `space for locals in one form is full (limit 16)`. An event body has its own
  16 locals: before, the word and its event body shared one limit.
- **The ESP32 native tables have more room.** On `esp32_plain` (ESP32
  DevKit V1, NodeMCU ESP-32S, XIAO ESP32S3, XIAO ESP32C6), the native table
  grows from 163 to 192 rows. After the base words, 43 rows stay free. The
  stepper and synth libraries use 23 rows together, so both fit on the boards
  that support both (ESP32 DevKit V1 and XIAO ESP32S3). On the XIAO ESP32C3
  (`esp32c3_plain`), the table grows from 163 to 176 rows, and 39 rows stay
  free. `make test-native-budget` checks the room for the first-party
  libraries on each shipped board.
- **More unsaved code fits before a `save`.** The area for unsaved code and
  parameter names grows from 1,544 to 4,608 bytes on these profiles:
  - `esp32_plain`: ESP32 DevKit V1, NodeMCU ESP-32S, XIAO ESP32S3 and XIAO
    ESP32C6;
  - `rp2040_plain`: XIAO RP2040;
  - `rp2040_nina`: Nano RP2040 Connect.

  At least 70 small definitions fit, where about 15 did before. The XIAO
  ESP32C3 (`esp32c3_plain`) keeps 1,544 bytes because of its small free heap.
  `mem code` shows the free space.
- **Unsaved code and its parameter names share one area.** Before, the names
  had their own area of 520 bytes. When it was full, the device dropped the
  names of the next word with no message, and `see` showed `arg0`. Now a
  definition whose code and names do not fit answers `capacity exceeded (4)`
  with the note `pending code is full`, and nothing changes. `mem code`
  counts the names. The area keeps the size of the two old areas together.
- **The instruction format moves to 2.** Code saved by v0.1.22 does not load:
  the device answers `other release (27)`.
- **The profile hash moves on every profile.** A board build also hashes the
  constants of its board and the natives of its libraries. So each board and
  each library set has its own value, and `status` shows it.
  `make test-profile-hashes` checks the values of the host builds:
  `host_normal` 676c476c, `host_small` 6c81f7c3, `esp32_plain` bb8d1b12,
  `esp32c3_plain` 24c3e661, `rp2040_plain` a2ed0ffc and `rp2040_nina`
  792ff572.
- **A reply starts on its own line.** A word such as `print` or `pad.type`
  can leave the console line open. Then the device writes LF before its next
  reply, prompt, event line or error. `print: "hi"` at the prompt now
  answers `hi`, LF, `ok` instead of `hiok`, and `frothy send` no longer waits
  until its timeout after such a form. After an interrupted
  `console.read-line`, a reply can start with one empty line.
- **The words that send bytes take a buffer.** The value of `print` takes an
  integer, Text, Bytes or a buffer, and its signature shows
  `int|text|bytes|buffer`. These parameters take Text, Bytes or a buffer, and
  their signatures show `text|bytes|buffer`:
  - the bytes of `i2c.write` and `tcp.write`;
  - the body of `http.post`;
  - the two payloads of `ble.advertise.start`;
  - the data of `ble.gatt.set`, `ble.gatt.notify`, `ble.gatt.indicate` and
    `ble.gatt.write`.
- **`buffer` is a reserved word.** A parameter, a local or a `repeat ... as`
  name cannot be `buffer`. A top-level definition such as
  `buffer is cells: 4` still answers `ok`, and a bare `buffer` at the prompt
  still reads the value. Uses such as `buffer[0]`, `g: buffer`,
  `y is buffer` and a use in a word body answer `invalid (8)`. Names such as
  `rx-buffer` and `buffer.size` stay valid. Rename each name `buffer` in your
  source before you update.
- **The detail of a refused save names a Bytes value.** It now says
  `bound to a live handle or a Bytes value`, because a save keeps a buffer.
  The help of the Bytes words also says "Bytes value", and their parameter
  `buf` is now `bytes`.
- **The note of a full object table is shorter.** It is now
  `object table is full (limit N)`. The old note names cells, text and
  records, but the table also holds buffers.

### Fixed

- **The RP2040 boards answer `not found (7)` and `other release (27)`.**
  Before, the XIAO RP2040 and the Nano RP2040 Connect answered
  `corrupt data (11)` in two cases. A board with no saved image gave it at
  `restore`. A saved image from another release gave it with no note. Now
  these boards answer as the ESP32 boards do. The defect came in v0.1.16.
- **A `save` after `install-library` keeps every word.** Before, in some
  orders, a `save` answered `ok` but lost the newest word. The next `save`
  then answered `corrupt data (11)`, and only `dangerous.wipe` helped. For
  example: save a word, run `install-library` and define a library word, then
  `install-user`, define a new word and `save`.
- **A failed save answers its error.** When a save cannot mount the image that
  it wrote, it answers that error, and the device runs the newest image that it
  can mount. Before, the device went back to the older program and the save
  answered `ok`. A save never writes over the image that the device runs.
- **A redefinition of a library word survives `save`.** After a user word
  replaced a library word (notice 103), `save` answered `corrupt data (11)`;
  v0.1.22 answered `ok` but lost the new word. Now the saved image keeps both
  values: the user value is the value of the word, and `wipe-user` brings
  back the library value. A `save` that would hold more values than the
  device can mount fails with `capacity exceeded (4)`, and the image that the
  device runs does not change.
- **A library command whose save fails no longer keeps its binding or its wipe
  unless the saved program holds it.** `install-library`, `wipe-user` and each
  definition in library mode save at once. Before, when that save failed, the
  command answered the error, but its change stayed on the device until a
  restart. Now `install-library` checks that its save can store every value
  before it changes the runtime. Each library definition other than a value
  binding (such as `h is pwm.open: 5, 1000`) does the same. A handle or a
  Bytes value refuses the command with `not saved (13)`. A value binding
  checks after its expression runs. On a refusal, only its target binding goes
  back. The other effects of the expression stay, and a handle that it opened
  stays open, with no name. When the save fails for another reason, the device
  goes back to the saved program, as after `restore`. Other unsaved changes
  go, and open handles close. The device has no mounted image in safe boot,
  on a new or wiped board, and with an image from another release. Then it
  clears the project instead.
  When the last write of the save fails, the device runs the newest saved
  program that it can load. That program can hold the change.
- **`install-library` keeps a user word that has the name of a library word.**
  Before, `install-library` removed a user redefinition of a library word that
  was not saved yet, with no message. Now the user word stays, and only the
  library value under it goes. A library definition of the same name still
  replaces the user word.
- **A word keeps its slot when a library comes again.** Before,
  `install-library` gave each library word a new slot. Saved code that
  called the word then failed with `wrong type (2)`. A new word could also
  take a slot that old code still called, so the old code called the wrong
  word. Now a word keeps its slot across `wipe-user` and `install-library`.
  While saved code calls a removed word, the device keeps the name of that
  word as reserved. `words` does not list a reserved name, `see` shows it,
  and a call gives `wrong type (2)` as before. A later definition with that
  name takes the slot back. A `save` frees each reserved name that no saved
  code calls. Repeated `install-library` and `wipe-user` no longer fill the
  slot table, because the device uses a free slot again. When the name
  table or the slot table is full while reserved names exist, the note says
  that they count too.
- **A `save` in safe boot keeps only what the device holds.** In safe boot the
  device does not load the saved program, so `save` writes only the words that
  you define. Before, a new word could take the slot of a saved library word,
  and the save lost it with no message. Use `restore` before `save` to keep
  the saved program.

### Known issues

- **A long chain of calls can overflow the stack.** An event body counts its
  call depth from zero, on top of the program that it interrupts. Also,
  `bytes.concat`, `text.concat`, `i2c.read` and `tcp.read` keep a 4 KiB array
  on the stack, and `http.get` and `http.post` keep arrays that total just over
  8 KiB. On the tested ESP32 boards, a program and an event body that are each
  about 14 calls deep can restart the board. The RP2040 boards have no stack
  guard, and their stack can grow into the heap with no report. v0.1.22 has the
  same defect. Until a later release fixes it, keep the chains of calls in
  event bodies short. Call these six words only from short chains of calls.

## [0.1.22] - 2026-10-06

### Added

- **`status` reports the input line limit.** The status line ends with
  `line_bytes`: the longest request line that the device reads, without its
  LF (511 on the profiles with a 512-byte buffer).
- **The prompt explains four common mistakes.** A bare word such as `led.on`
  answers `notice: word not called (102)` with a detail that says to write
  `led.on:`. A binding that replaces a base or library word, such as
  `wait is 5`, answers `notice: base word replaced (103)` with a detail that
  says to use another name. `==` and a decimal fraction such as `3.14` get a
  message that names the mistake.
- **`capacity exceeded (4)` names the full store.** A note line names the
  store and its limit, for example
  `note: pending code is full (limit 687 bytes) -- a save that succeeds frees it`.
  The note gives a remedy only when the remedy is always true. Record storage
  and the target stores (pulse spans, trace edges, platform buffers) still
  answer without a note.
- **`mem` shows the pending code.** `code.pending.used` and
  `code.pending.total` give, in bytes, the user code that waits for the next
  save and the room for it, without the base library. `mem` shows them, and
  the new topic `mem code` shows only them.
- **`frothy` names the form that failed.** When a device error stops a file
  send, the session error says `form <n> of <total> (as sent)` with the first
  line of that form, and repeats the device's error lines. Boot forms move
  last, so the send order can differ from the file order.
- **`frothy build` refuses libraries that do not fit.** Before the firmware
  build, it compares the natives of the project's libraries with the free
  rows of the board's native table and with the 64 names that the firmware
  keeps for library natives. A full table stopped the board at boot.
- **A failed start names its error.** ESP32 prints
  `startup err: <name> (<code>)` once before it halts, and `repl err` now
  also gives the name and the code. RP2040 repeats the same line once per
  second.
- **NodeMCU ESP-32S is an official board.** It uses the ESP32 profile of the
  ESP32 DevKit V1 with its own pin constants, and the web flasher offers it.

### Changed

- **ESP32 I2C reports `i/o failed (12)` for an absent device.** A NACK, an
  SCL timeout and lost arbitration answered `invalid (8)` before; RP2040
  already answered `i/o failed (12)`. A program that tested for `invalid (8)`
  after an I2C transfer must test for `i/o failed (12)`. Each transfer now
  waits at most 100 ms for one bus event. A bus that a fault holds busy can
  still stop a call. The ESP-IDF driver no longer writes its own error lines
  (`E (...) i2c.master: ...`) on the console for a failed transfer.
- **`pin` is an ordinary name.** The alias `pin` named the same slot as
  `gpio.write`, so `pin is 5` replaced `gpio.write` too. Source that calls
  `pin:` must call `gpio.write:`; `pin:` now answers `not found (7)`. Words
  that a device saved before keep working. If you saved an image after
  `pin is <value>`, run `wipe-user` and restart the board to restore
  `gpio.write`; `wipe-user` also removes the rest of the saved program.
- **A decimal fraction answers `invalid (8)`.** A token such as `3.14`
  answered `not found (7)` before. Names such as `2nd`, `500ms` and `v1.2`
  stay names.
- **The session error of a failed file send changed.** It starts with
  `form <n> of <total> (as sent):` instead of `device returned`. A script
  that matched `device returned` after a `--file` send must match the new
  text; stdin and replay sends keep `device returned`.
- **`frothy` refuses a form longer than the device line.** The CLI reads
  `line_bytes` from `status`. It refuses a longer form before it writes a
  byte, and it checks every form of a file or a library before the first
  send. In records mode (the editor connection), a refused form becomes a
  `compile_error` record and the session goes on. Firmware that does not
  report `line_bytes` keeps the old behavior.

### Fixed

- **A long input line no longer stops the prompt.** The device reads and
  drops the whole line, answers `capacity exceeded (4)` with
  `note: the line limit is <n> bytes`, and reads the next line. Before, the
  REPL stopped (`repl err` on ESP32, `frothy halt err 1` on RP2040).
- **A long line arrives complete on a USB Serial/JTAG console.** On the
  Seeed XIAO ESP32-C3, the console lost a part of a line longer than 256
  bytes and gave no error, also with `frothy send`. The XIAO ESP32-C6 and
  ESP32-S3 use the same console code. The console now has a 1,024-byte
  receive buffer, so one full line sent at a ready prompt arrives complete.
- **A line that holds only a comment answers `ok`.**
- **`save -- note` saves.** A prompt word followed by a comment runs. Before,
  `save -- keep it` printed the native and did not save.
- **`frothy send` keeps a boot form before a later `save`.** A boot form
  still moves after the forms around it, but never past a `save`, so the
  save stores it.
- **A handle lasts millions of opens.** Each open used one of 15 generations
  of a table entry, so a loop that opened and closed a PWM channel failed
  near the 241st open. An entry now has 8,388,607 generations. Saved images
  do not change.
- **`frothy install` returns the board to the user tier.** It now sends
  `install-user` after the library, and also when a library line fails.
  Before, the board stayed in library mode until a restart, so later
  definitions became library words and each one saved the whole image.

### Known issues

- **Changing a library while a program is on the board is not safe.**
  `install-library` gives the words of the library new slots. User words
  compiled before then answer `wrong type (2)` or run a different library
  word with no error, and a later `save` can answer `corrupt data (11)` and
  leave the saved state unreadable. Until a fix, change a library in this
  order: `wipe-user`, then `frothy install`, then send the program and
  `save`. If a library already changed under a program, do not `save`: run
  `dangerous.wipe`, then `frothy install`, then send the program.
- **A definition in library mode after `wipe-user` can damage the saved
  state.** After a manual `install-library`, send `install-user` before
  `wipe-user` or new definitions. In library mode, a definition after
  `wipe-user` can answer `corrupt data (11)`, and then `restore`, `save` and
  new definitions fail too. Only `dangerous.wipe` recovers, and it erases the
  saved library and program. `frothy install` sends `install-user` for you,
  also when a library line fails.
- **Pasted source can lose bytes on a USB Serial/JTAG console.** The console
  has no flow control, and a terminal or `frothy connect` sends pasted lines
  without a wait for the prompt. The board can then lose bytes or whole
  lines with no error. While a program runs, an ESP32 board keeps at most 128
  bytes of typeahead (input that waits for a read) and drops the rest. Send a
  file with `frothy send`, which waits for the prompt after each line.

## [0.1.21] - 2026-09-10

### Added

- The Seeed Studio XIAO ESP32C3 now has an official board target and firmware bundle.
  It supports USB serial, GPIO, ADC, PWM, I2C, UART, I2S, Wi-Fi, and BLE.
  Pulse capture and dual-core libraries are unavailable.
  Concurrent Wi-Fi access point and BLE connections remain unstable.

## [0.1.20] - 2026-08-07

### Added

- **Frothy can post data and host a captive Wi-Fi service.** `http.post` sends
  text or bytes as `text/plain`; `wifi.host` creates an open or WPA2 access
  point with captive DNS; `wifi.ip` reports its active address; and
  `tcp.listen` with `tcp.accept` serves clients through ordinary TCP handles.
  These five net-enabled words change the affected profile hashes, so saved
  images from older firmware must be saved again after flashing.
- **A captive-portal example.** `examples/14-captive-portal.fr` hosts the
  "frothy" access point and serves a page whose button toggles the LED,
  hardware-tested end to end from a phone's portal sheet.

### Changed

- **ESP32 portal servers can keep four TCP clients open.** The ESP32 TCP
  handle count grows from two to four for browsers that make parallel
  connections. The Nano RP2040 Connect remains at two for its NINA socket
  budget.

## [0.1.19] - 2026-07-31

### Fixed

- **`see` now renders re-compilable Frothy source for compiled user words.**
  The renderer handles zero-argument calls, record fields, `forever`, event
  registration, and event cancellation. It keeps bytecode for unsupported
  instruction streams.

## [0.1.18] - 2026-07-31

### Fixed

- **The Nano RP2040 Connect now restores Wi-Fi after an access point returns.**
  The NINA radio does not retry a connection after the access point returns.
  Frothy now sends a new association request every five seconds after a
  connected network drops. `wifi.reconnected` runs when that request restores
  the connection.

## [0.1.17] - 2026-07-30

### Added

- **RP2040 builds now support events.** The Nano RP2040 Connect and XIAO
  RP2040 support timer and GPIO events. The Nano also supports Wi-Fi
  disconnect and reconnect events through its NINA radio. The target uses
  fixed storage and sends each handler through the existing safe-point
  dispatcher. A `save` can delay timer delivery or miss a GPIO edge because
  RP2040 flash writes disable interrupts briefly.

### Fixed

- **`events` now lists Wi-Fi lifecycle bindings.** The command previously
  returned `invalid` when a Wi-Fi binding was active. It now prints
  `on wifi.disconnected` and `on wifi.reconnected`.

## [0.1.16] - 2026-07-30

### Added

- **`close-handles` closes every open handle from the prompt.** An interrupt
  stops the running form but leaves its handles open, because a handle in a
  global slot must outlive the form that opened it. The next program that
  wants one of those pins got `busy`, and the only ways out were a close word
  per kind, `wipe-user`, or a reset. `close-handles` is a zero-arity word that
  keeps the definitions, the slot values, and the event bindings, and returns
  the number it closed. When the platform still holds a handle, a notice names
  each kind that stays open, because a bulk close preserves those entries and
  silence about them would be false. It is a word rather than a prompt command
  so that `words`, the editor's completions, and the word browser can all find
  it. A profile without handles answers `unsupported`. A slot that held a
  closed handle keeps the stale value and answers `bad handle` when a program
  uses it.

- **`commands` lists the prompt commands.** `words` reports the natives in the
  base image, so a prompt command is invisible to it. `commands` names the ones
  that remain, including itself, so the prompt can answer "what else can I type
  here".

### Changed

- **A saved image from another release now says so.** A saved image carries the
  profile hash and format version of the firmware that wrote it. A mismatch
  used to report `corrupt data` — the same error a failed checksum uses — so a
  board that had just taken a firmware update told its owner the data was
  damaged. Nothing was damaged: the board wrote that image itself, one release
  earlier. Both provenance checks now report the new **`other release` (27)**
  with a note naming the remedy, while checksum and length failures keep
  `corrupt data`. `save` no longer refuses an image it cannot read, because
  replacing it is what the note tells the user to do.

- **A bad magic number reports `corrupt data`, not `not found`.** Data that is
  present and unreadable is not an empty slot. The ESP target tests for erased
  flash before reading the magic, so a clean board still reports an empty slot.

- **Saved images do not survive the upgrade to this release.** Adding a native
  changes the profile hash, so a device rejects an image written by an earlier
  release — with `other release (27)` now, rather than a false corruption
  report. Save again after flashing. Frothy does not promise that images move
  between releases.

### Fixed

- **An outer local no longer shadows a global inside an event body.** `here` is
  optional, so `x is 1` declares a local inside a definition and a global at
  the prompt. An event body cannot read the enclosing definition's locals, and
  the compiler said so — but only after name resolution failed, and a global of
  the same name answered first. The body then compiled against the global, and
  the message never appeared. One definition had two meanings, chosen by state
  the reader cannot see: with no global `bulb` it was an error, and with one it
  drove that pin instead of the local. The check now runs before slot
  resolution, for event bodies only; the body keeps its own locals and
  parameters, which still resolve first.

## [0.1.15] - 2026-07-30

### Added

- **The Arduino Nano RP2040 Connect has a packaged UF2.** `frothy flash`
  builds or writes the board directly, release bundles validate and carry its
  UF2, and the browser flasher downloads that same artifact for the native
  `RPI-RP2` drag-and-drop flow.
- **The Seeed Studio XIAO RP2040 is an official radio-free board.** It uses the
  same Arduino-Pico target and packaged `RPI-RP2` UF2 flow as the Nano, with
  its own flash size, active-low LED, analog, and I2C pin definitions.
- **The Nano's NINA-W102 provides Wi-Fi and BLE.** Its board profile now
  implements the existing Wi-Fi, HTTP, TCP, BLE observer, and BLE broadcaster
  words with pinned WiFiNINA/ArduinoBLE libraries. BLE requires NINA firmware
  3.0.0 or newer. A radio-free RP2040 build remains available for boards
  without NINA hardware.

### Changed

- **Every echoed diagnostic source line now carries a `source: ` prefix.**
  It used to appear only when the echoed line began with `> ` or `! `, to
  stop source text from imitating a prompt. Making it unconditional removes
  that special case and leaves the body with exactly one unlabelled line —
  the human message — so a host identifies each line by its own prefix
  instead of counting from the caret. The caret is aligned to the prefixed
  line, and stays best-effort: when the response buffer fills, the device
  keeps the `source: ` line and drops the caret. Hosts must accept a body
  with no caret.

### Fixed

- **Two expressions on one line no longer ask for a bracket.** Inside a
  block, `1 2` reported `expected ']' to close the block` with the caret on
  the `2` — the caret was right, but the sentence sent the reader looking
  for a missing bracket. It now reads `one expression ends here -- start the
  next on a new line or after ';'`, which is the rule the block actually
  enforces. A block that really is unclosed, and one closed with the wrong
  bracket, keep the message they had.

- **A definition whose left side is not a name now says why.** `3 is 4`
  answered a bare `error: invalid (8)` with no message, no source line, and
  no caret, because the parser used a silent return to tell the reader
  "this is not a definition, try an expression". It now records `expected a
  word name` on that path; the fallback to the expression parser clears it,
  so an ordinary expression is unaffected.

## [0.1.14] - 2026-07-28

### Changed

- **`save`, `restore`, and `dangerous.wipe` are prompt words now.** Called
  from inside a word, an event body, or `boot`, they answer
  `error: prompt only (26)` and stop that form instead of running. They
  replace the image the running program is executing from: on ESP32 the
  old mapping is unmapped the moment the new one takes over, so the next
  instruction the caller read was a fault; on the host the instructions
  survived but the frame's own bytes, objects, and names did not. The
  guide already gave this rule ("Do not hide this cycle inside one word")
  — the runtime now keeps it.

  This replaces a published contract: a nested `save:` used to raise
  `not saved (13)` when a slot held a volatile value, and to *succeed*
  otherwise. It now always refuses, with a reason that is true either way,
  and stays catchable by `attempt`/`rescue`. The prompt is unchanged —
  bare `save`/`save:` and the REPL commands behave exactly as before.

## [0.1.13] - 2026-07-26

### Changed

- **`save` no longer refuses because hardware is open.** Typing `save`
  with `led is pwm.open: ...` in your program used to answer
  `notice: not saved (13)` and persist nothing, so the way to save your
  code was to close the resource, rebind the slot, save, and reopen. Now
  the prompt's `save` writes those slots as `nil`, keeps the handles
  running — the LED stays lit, the program keeps its bindings — and says
  what it did:

  ```text
  > save
  notice: saved; handle values stored as nil (100)
  detail: 'led' was stored as nil - recreate it in boot so a reboot brings it back
  ok
  ```

  A reboot restores those slots as `nil`, which is what they could ever
  have been; `boot` is where reopening belongs. Code 100 is the first
  notice code that reports a success — codes below 100 remain `fr_err`
  values. Unchanged: `save:` inside any larger form still raises the
  catchable `13` and aborts that form, and the prompt still refuses
  outright for a live Bluetooth connection, a library-mode slot, or more
  handle-bound slots than the device can hold at once.

### Fixed

- **Giving a live handle a second name works.** `led2 is led` used to
  answer `error: not saved (13)` and bind nothing, which was doubly
  confusing: nothing was being saved. The definition path folds a name
  into a literal so the overlay image can carry it, and an image cannot
  carry a handle. A handle is no longer treated as a literal, so the
  binding reads the slot when the line runs — the two names then refer to
  the same open resource, and closing through one invalidates the other.

## [0.1.12] - 2026-07-24

### Added

- **Errors can now say why.** Rejections that used to stop at
  `detail: adc.read argument 1 was rejected` carry a one-line reason:
  `-- pin has no analog input (ADC1)`. The first set covers the walls
  students actually hit — non-analog pins on `adc.read`/`adc.above?`,
  `busy` on `pwm.open` frequency changes, `gpio.write`/`gpio.mode` on a
  PWM-held pin, reopening an open uart port, and `watchdog.feed` before
  `watchdog.arm`. Notes are static text on the existing detail line; the
  wire protocol and error codes are unchanged.

### Fixed

- **Failed opens no longer spend handle identities.** Opening a busy
  resource (a uart port already open, a pin held at another frequency)
  used to consume a handle-table generation per attempt; enough retries
  — a `forever` loop polling an open, for instance — permanently retired
  the table until reboot. A reservation released before its open
  succeeds now rolls its generation back, which is safe because the
  handle value never reached user code.
- **A failed platform close no longer strands the resource.** Bulk handle
  cleanup (`wipe-user`, `restore`, project clear) used to clear the
  runtime entry even when the platform kept the slot — the pin then
  reported `busy` until reset with nothing left to close. The entry is
  now preserved so the next cleanup retries the close, an exact-repeat
  `pwm.open` still reaches the live channel, and `ble.off` (whose radio
  teardown frees connections wholesale) forgets its entries afterwards
  instead of leaving stale ones.

## [0.1.11] - 2026-07-23

### Fixed

- **`wipe-user` and `restore` close platform handles.** Both replace the
  user tier, dropping every binding that could close an open handle while
  the platform channel stayed open — so an editor wipe-then-rerun cycle
  found the pin `busy` and only a reset could recover it. Handles are user
  runtime state, like events, and both paths now close them.

### Added

- **The firmware reports its release.** `status` gains a `release=` field on
  every target, and the new `frothy.release` word (text-enabled profiles,
  which includes every shipped board) returns the release name as text. The
  value is one compile-time constant the build stamps from the git tag via
  `tools/release-name.sh` — the same owner feeds the firmware, the ESP-IDF
  build, and the flasher bundle manifest, and a release-named stamp file
  makes cached builds rebuild when it changes. Boards flashed before this
  release cannot say what they run; everything after can.

### Changed

- **`pwm.open` on a held pin: an exact repeat succeeds, everything else is
  `busy`.** Re-running the same open — same pin, same frequency — returns
  the existing handle with no state change, so re-evaluating a setup line
  at the prompt just works. A different frequency on a held pin reports
  `busy` (previously an undifferentiated `bad value`); changing
  configuration remains an explicit `pwm.close` + `pwm.open`.
- **`gpio.write` and `gpio.mode` refuse a PWM-held pin with `busy`.**
  Driving a pin as plain GPIO silently detached it from the PWM peripheral
  while the channel kept running; the conflict is now a diagnosable error.
  `gpio.read` still works on any pin.
- **`frothy source-plan` accepts `--entry <path>`** (default `main.fr`) so
  the editor can run any project file as the include-resolution root. Entry
  paths obey the same confinement rules as include targets.

### Removed

- **Duration suffixes on integer literals** (`2s`, `500ms`, `400us`, `400ns`),
  introduced alongside digit grouping and shipped in 0.1.10. The suffix was a
  compile-time multiply with no duration type behind it, so it looked checked
  but was not: `wait: 50ns` meant 50 milliseconds, and `2s` in a
  nanosecond-unit call meant 2 microseconds. A unit now lives where it always
  did — in the word's contract and, when a word has a non-default unit, in its
  name (`pulse.duration-ns`, `trace.delta-ns`). A digit-led token with a
  trailing suffix falls back to being a name, like any other non-integer
  token. Underscore digit grouping (`1_000_000`) is unchanged.

## [0.1.10] - 2026-07-23

### Fixed

- **Ctrl-C reaches a running program even behind buffered input.** The
  safe-point interrupt poll re-examined one saved typeahead byte forever, so
  any character that arrived before a Ctrl-C — a host request written to a
  busy board, a typed-ahead key — made the interrupt unreachable until reset,
  including against a saved boot routine stuck in `forever`. The poll now
  drains the console driver directly; measured interrupt latency behind
  buffered input is ~50 ms on hardware.
- **Input typed ahead of `console.read-line` survives the poll.** Drained
  non-interrupt bytes are kept in a small typeahead ring and handed to the
  next console read in order; a Ctrl-C discards input queued behind it. VM
  throughput is unchanged (spin benchmark at parity on `esp32_devkit_v1`).

## [0.1.9] - 2026-07-22

### Added

- **Wi-Fi can be composed out of a build.** `net` joins `ble` as an offered
  capability: a composition that turns it off drops the radio stack (~600 KB
  of flash on a classic ESP32). Libraries can declare hardware needs with
  `requires = ["i2s"]`.
- **Builds report their measured size.** Every ESP-IDF build writes
  `build/<board>/size.json`: the app image against the flashed partition
  table's app partition, plus IRAM/DRAM (and shared-pool DIRAM) usage.
  Reporting never fails a build that otherwise succeeded.

### Changed

- **The app partition is 2 MiB on every board.** All boards share one
  partition table sized to real hardware (4 MB flash floor; larger chips
  keep their profiles). An all-features image now keeps roughly a third of
  the partition free instead of 7%.
- **Error 8 is named `invalid`, not `bad source`.** The code is shared by
  the parser and by library precondition failures, and the old phrase lied
  outside the parse path. Parse failures keep their specific diagnostics
  (message and caret), so nothing is lost where the old name was right.

## [0.1.8] - 2026-07-21

### Added

- **Console programs can read one human-entered line.** `console.read-line:`
  waits for a complete data line without turning it into Frothy source, while
  Ctrl-C still interrupts the active evaluation.
- **Duration and digit-grouped literals.** `every 2s`, `after 500ms`,
  `pulse.add: wave, 1, 400ns`: `s` multiplies into milliseconds; `ms`, `us`,
  and `ns` pass through so a literal can name the unit its API documents.
  Underscores group digits in any base: `1_000_000`,
  `0b1000_0000_0000_0000_0000_0000`. All of it is lexer-level sugar over the
  same int.

### Changed

- **Native names follow one charter** (see CONTRIBUTING.md): predicates end
  in `?`, counts are nouns, no abbreviations, one spelling per word.
  Renamed: `ms` → `wait` (the sleep gets a verb; `millis`/`micros` clock
  reads are unchanged), `pad.len` → `pad.length`, `tcp.bytes-ready?` →
  `tcp.available`, `adc.above` → `adc.above?`, and the test-only
  `frothy.fire-event` → `frothy.event-fire`. The old spellings are gone —
  no aliases.
- **A call's arguments end where the next call begins — for every operator.**
  Previously only `+` stopped before a following call, so
  `fib: n - 1 - fib: n - 2` silently parsed as `fib: (n - 1 - fib: n - 2)`
  and recursed forever. Now `-`, `*`, `/`, `%`, comparisons, `and`, and `or`
  all follow the same sentence. Parentheses opt an inner call back into an
  argument: `gpio.write: pin, (1 - gpio.read: pin)`. `see` re-renders old
  code with the needed parens.
- **Chained comparison is a parse error.** `1 < 2 < 3` no longer evaluates
  `true < 3`; the error suggests joining two comparisons with `and`.
- **`not` negates a whole comparison.** `not x = 1` now means `not (x = 1)`,
  matching Python, Ruby, Lua, and SQL. Inside arithmetic, `not` needs
  parentheses.
- **`is` inside a block declares a local: `x is 5`.** Position decides scope:
  at the top level `is` binds a slot as before; in a body it declares a local
  in the innermost block. `here x is 5` still parses and means exactly the
  same thing. `set` never declares — setting an undeclared name now says
  "declare it first with is" alongside the near-miss suggestion.
- **Cell rows are asked for with a colon call: `readings is cells: 3`.** The
  old `cells(3)` spelling was the only parenthesized call shape in the
  language; parentheses now always mean grouping. The old form fails with a
  pointer to the new spelling.

## [0.1.7] - 2026-07-21

### Added

- **Seeed Studio XIAO ESP32C6 is an official board.** Firmware builds for the
  C6's RISC-V target, uses its native USB Serial/JTAG console and documented
  board pins, and ships in the web-flasher release bundle.

### Fixed

- **ESP-IDF portability follows each chip's hardware.** Application UARTs now
  count only high-power controllers, GPIO wake uses the wake mechanism offered
  by the selected target, and CPU clocks stay in chip-specific configuration.

## [0.1.6] - 2026-07-21

### Added

- **Firmware projects can remove offered capabilities.** A `[capabilities]`
  table in `frothy.toml` now accepts `ble = false` and carries that choice
  through the generated profile header and ESP-IDF configuration.

### Fixed

- **Library requirements are checked against the composed firmware.** A build
  rejects a library whose required capability was disabled, while requirements
  on known always-on capabilities remain valid.
- **Homebrew release instructions use the archive's version directly.** The
  formula template no longer expects a redundant version substitution.

## [0.1.5] - 2026-07-20

### Added

- **Runtime errors now show the rejected value.** Type, range, native-argument,
  handle, and busy-resource failures retain their compact numeric code while
  also reporting the value that caused the failure and, where useful, the
  expected kind or native argument position.

### Changed

- **Unsaved volatile state is a notice, not a failed programming session.** A
  `save` blocked by a live handle or buffer identifies the affected slot,
  terminates with `ok`, and leaves the device ready for the next form. The CLI,
  browser serial client, and VS Code extension preserve that distinction.
- **Browser editor and serial-client packages now live in Frothy App.** Core
  retains the language, firmware, CLI, VS Code extension, and human serial
  contract without owning browser project state or browser package builds.

### Fixed

- **CLI source framing can no longer mistake code for device status.** Reserved
  text such as `ok`, multiline forms, and status-looking source are sent in a
  source envelope; real device errors make `frothy send` exit nonzero and stop
  later file forms, including in records mode.
- **Interrupts settle once without losing the next form.** Host- and
  device-originated interrupts now complete the active response and preserve
  plain and records-mode file sequencing.
- **Firmware manifests include a checksum for every flash segment.** Consumers
  can validate each downloaded bootloader, partition-table, and application
  image before flashing.

## [0.1.4] - 2026-07-17

### Added

- **A bounded, inspectable Bluetooth Low Energy system.** Frothy can scan,
  advertise, hold one central or peripheral connection, install a small GATT
  server, and use one foreground GATT client procedure with short values,
  notifications, and indications.

### Changed

- **BLE state and limits stay visible through ordinary Frothy words.** Scan,
  connection, queue, procedure, error, and memory state remain inspectable,
  while `ble.off`, `clear`, and full recovery invalidate handles and release
  the radio.
- **The VS Code release artifact advanced to 0.5.1.** Its device vocabulary is
  fetched only when requested instead of appearing after every run.

### Fixed

- **Full recovery still erases saved state when BLE cleanup reports an error.**
  Restart then releases any remaining platform-owned state.

## [0.1.3] - 2026-07-14

### Added

- **A physical safe-boot path and a movable live console.** For 600 ms after a
  normal reset, Ctrl-C or a tap of the active-low BOOT button skips the saved
  user project and its `boot` word without erasing either one. `console.uart:`,
  `console.default:`, and `console.info:` can move, restore, and inspect the
  live REPL while that safe window always begins on the board default console.

- **Seeed Studio XIAO ESP32S3 is an official board.** Board manifests now own
  the chip, pins, LED polarity, and default console for both XIAO and ESP32
  DevKit V1. CI and release bundles build and identify both boards.

- **Bounded edge capture and timed pulse output.** The new `trace.*` words can
  record digital transitions and the new `pulse.*` words can build and play a
  timed waveform. The shipped examples use them to inspect I2C traffic and
  drive a WS2812 frame.

- **Newlines can separate expressions inside blocks.** Multiline `[...]`
  forms no longer need a semicolon at the end of each line; semicolons remain
  available when several expressions share one line. The CLI, browser editor,
  and VS Code now preserve those newlines when they send a form, and multiline
  errors point to the physical line that failed.

- **The editors now follow complete language forms and live device state.**
  The browser editor 0.2.1 and VS Code extension 0.4.0 run multiline forms,
  browse the connected device's words, surface device diagnostics, and keep
  connection and run state visible.

### Changed

- **The packaged CLI can flash official release firmware.** Board discovery,
  reset, wipe, and flash use the same manifests as the firmware build, while
  source-build commands consistently find the Frothy checkout root.

- **Web-flasher releases are board-complete segmented bundles.** Each release
  carries the ESP-IDF bootloader, partition table, and application segments at
  their generated flash addresses instead of one board-specific merged image.

### Fixed

- **Interrupting a running program returns the editor to idle immediately.**
  The friendly `ok — interrupted` line did not end with the wire protocol's
  required bare `ok`, so browser and CLI requests remained pending until a
  second Ctrl-C. Interrupts now report `interrupted`, terminate with `ok`, and
  return the normal prompt in one response.

- **ESP32 board behavior now follows board data.** ADC GPIO mapping, active-low
  LEDs, USB Serial/JTAG versus UART console selection, and schedulable
  millisecond waits no longer assume the DevKit V1 wiring everywhere.

## [0.1.2] - 2026-07-10

### Changed

- **Interrupting a running program is no longer reported as an error.**
  Stopping a loop with Ctrl-C or the boot button showed
  `error: interrupted (10)`; it now prints a calm `ok — interrupted`. The
  change is device-side, so the web editor and VS Code stop flagging a
  deliberate stop as a failure too.

- **A `save` that can't persist a value now says which slot and why.**
  Instead of a bare `unsupported (9)`, the error names the slot and the
  reason — for example `cannot save slot 'x' - bound to a word this firmware
  does not provide`.

### Fixed

- **No more `esp_mmu_map` error log on save (ESP32).** With a saved image
  already mounted, every `save` printed a benign but alarming
  `E (…) esp_mmu_map: paddr block is mapped already`. Save re-mapped the slot
  it had already mapped; it now reuses the existing mapping.

## [0.1.1] - 2026-07-10

### Fixed

- **`save` no longer corrupts when a word matches a built-in.** Saving a word
  whose bytecode is byte-identical to a built-in — for example `x is led.on`, or
  a blink word that calls `led.on` — aborted with `corrupt data (11)`. The code
  encoder's deduplication scanned base-image codes that the bind resolver skips,
  so such a word was deduped away and then could not be resolved. The two scans
  now agree, and the word gets its own record.

## [0.1.0] - 2026-07-09

The first tagged release. Frothy is a live language for small 32-bit
microcontrollers: flash a board, open a prompt, define words, inspect what the
device knows, and save your work back onto it.

### Language

- **Error handling** — `attempt [ ... ] rescue [ ... ]`, with `error.code` and
  `error.name` inside the rescue block. `INTERRUPTED` is never catchable.
- **Friendly diagnostics** — compile and runtime errors report a phrase and
  code; compile errors also show the offending source with a caret and a
  did-you-mean suggestion.
- **Loops and locals** — `repeat N as <name>` exposes the loop index; `here`
  declares a mutable local.
- **Records** on the device profile, plus `gpio.output` / `gpio.input` /
  `adc.percent` convenience words.

### Libraries

- **Dependencies** — a project's `frothy.toml` can depend on a Frothy library by
  git URL (with rev or branch) or by path; `frothy fetch` / `frothy build`
  resolve, fetch, and compile them. Pure-Frothy and native (C) libraries are
  both supported.

### Editors

- **Browser editor** (frothy.dev) — an examples picker, run control (interrupt,
  stop-on-first-error), autosave, grouped error diagnostics, and a
  vertical/horizontal split for the device output.
- **VS Code extension** — connect, send, inspect, and save/restore over a live
  session; `Frothy: Open Example`; correct `--` comment support.

### Project

- **Continuous integration** — host suites, an ESP32 firmware build, an
  end-to-end library fixture, and the examples battery run on every change.
- **Examples** — one-screen sketches that teach the language and double as the
  host smoke battery.
- **Release automation** — a version tag builds and attaches the web-flasher
  firmware and the VS Code extension to a GitHub release.
