# IBM 3487 InfoWindow II: functional specification of the display station

This document specifies what an IBM 3487 does as a Twinax-attached 5250
display station, from the cable and from the operator's side, in enough
detail to build a station that a 5250 workstation controller cannot tell
from a 3487. It describes behaviour only. It says nothing about how the
3487's firmware is organised, and it contains no code, tables or text from
that firmware.

**Firmware level.** Every observed fact here was observed on firmware
**54G0010**, the image from a 3487 logic module (SHA-256
`7d04a011c1865c8c0745f9d2bb2948964dcd1ab1d0e8e4fa8cbde3d3b93ef51c`,
`roms/ROMS.md`). The 3486 and 3488 run other levels of the same firmware.
Nothing here has been checked on another level.

Conformance vectors: `tests/station_vectors/`. Runner:
`em34xx_station_vectors` (below). Report on FakeStation:
[fakestation-report.md](fakestation-report.md). Open questions:
[3487-open-questions.md](3487-open-questions.md).

## Contents

- [0. How to read this document](#0-how-to-read-this-document)
- [1. Link](#1-link)
- [2. Device commands](#2-device-commands)
- [3. Display](#3-display)
- [4. Keyboard](#4-keyboard)
- [5. Local functions](#5-local-functions)
- [6. Identification](#6-identification)

## 0. How to read this document

### 0.1 Labels

Every requirement carries exactly one label:

- **documented**: an IBM publication says so; the citation follows. Where
  the citation is taken from another em34xx document rather than read in
  the publication itself, this is said.
- **observed**: produced by driving the station from the controller side
  and recording what came back. The label names the vectors that show it;
  every one of them passes on the reference.
- **hypothesis**: inferred, not yet shown by a vector. A hypothesis is not
  a requirement until a vector confirms it.

### 0.2 The reference, and what "observed" rests on

The reference is em34xx's 3487 model (`--model 3487`) running the 54G0010
firmware. The firmware is the real one; the hardware around it is em34xx's
model of the 3487 logic board. An observed fact is
therefore as good as the hardware model under it. Most facts here are
decided by the firmware alone: what a command does to the buffer and the
counters, which exception it raises, what a read returns. A few are shaped
by em34xx's model of the Twinax link chip as well; those are marked
**(link model)**. They include frame timing, the bit of the status byte
that alternates from poll to poll, how long the station reports busy, and
how a keystroke byte is held until acknowledged. Each of these is also an
open question for real hardware.

### 0.3 Notation

- Bytes are hexadecimal.
- A **frame** is one 16-bit Twinax frame: an 8-bit data field and a 3-bit
  address field (0-6 a station, 7 end of message) [documented: PAI 2.4, as
  cited in docs/twinax-bridge.md]. A frame is written `DD/A`. This document
  gives the data field as a byte whose bit 7 is the first data bit on the
  wire, as em34xx's frame type does (`src/machine/twinax_port.hpp`).
- A **message** is the frames from one transmitter up to and including the
  frame with address 7. A one-frame message carries the station address
  instead [documented: PAI p.30-40, as cited in
  `src/host/twinax/wsc/device_commands.hpp`].
- A **command byte** is `device << 5 | code`: bits 7-5 select a device of
  the station (0 the display, 1 the keyboard, 2 the indicators, 4 the
  model; the others below), bits 4-0 the command.
- A **load** (queue load) is one controller message that is neither a poll
  nor an Activate: a list of commands and their operands.
- **AC**, **RC**, **CR**: the station's address counter, reference counter
  and cursor address. A buffer address is `row * columns + column`.
- **Status** is the first byte of a poll response: bit 7 busy, bit 6 line
  parity error, bit 5 alternates (§1), bits 3-1 the exception code, bit 0
  the response level. Exception codes: `00` none, `02`, `04` invalid
  activate, `08` invalid command, `0A` overrun, `0C` invalid register or
  address, `0E` power-on. Code `02` is raised by reading to the end of the
  buffer (S-CMD-16) and by some commands of unknown function; its PAI
  name is not established here.
- **Settle**: poll, with acknowledge, until a response arrives with busy
  clear. A controller waits like this after every load.

### 0.4 Vector format

A vector is a plain text file, `tests/station_vectors/<area>/<ID>.vec`. One
step per line; `#` starts a comment; words are separated by blanks.

Header lines:

| Line | Meaning |
| --- | --- |
| `vector ID` | the vector's identifier (required, first) |
| `title TEXT` | what it shows |
| `covers REQ...` | the requirements it tests |
| `level 54G0010` | the firmware level it was observed on |
| `skip STATION...` | stations it does not apply to (`3487`, `fake`) |
| `variant V` | the 3487 model it needs (default: the runner's `--variant`) |
| `keyboard-layout L` | the keyboard layout attached (default `us`; names as in docs/keyboard.md) |

Controller steps:

| Step | What the controller does |
| --- | --- |
| `start power [A]` | power the station on (with the saved setup, station address `A`, default 0) and poll every 500 ms until it answers. The answer is the last response. |
| `start online [A]` | `start power`, then send Set Mode `13 00` and settle |
| `setting NAME VALUE` | before the first `start`: the station's saved setup holds this value (S-LOC-2), as if set in setup and saved. The station powers on with it; `restart` keeps it. Names and values below |
| `change NAME VALUE` | after `start`, on line: the operator changes this online setting in Online Setup now, the controller polling meanwhile. For settings the station does not keep over a power cycle (S-LOC-4) |
| `start boot MS` | power the station on and let MS ms pass with the line silent (no answer needed) |
| `restart power\|online [A]`, `restart boot MS` | as `start`, after a power cycle that keeps what the station has saved (its setup) |
| `address A` | talk to station address A from now on |
| `printer ready\|busy\|absent` | the printer on the station's printer port takes bytes, is not ready, or is not there (default ready) |
| `type CODE...` | tap each key position in turn, 150 ms apart |
| `send B...` | send one message. Each word is a data byte; the first frame carries the station address, the last one address 7. A word `DD/A` sets the address explicitly. |
| `poll [noack] [rlpe]` | send a poll: `30` (acknowledge), `10` with `noack`, `+40` with `rlpe` |
| `settle [N] [noack]` | poll until busy is clear, at most N polls (default 100), 1 ms apart |
| `read B...` | `send B...`, settle, then send Activate Read `00`; the station's answer is the last response |
| `wait MS` | let MS milliseconds pass, polling every 25 ms without acknowledging |
| `quiet MS` | let MS milliseconds pass with the line silent |
| `await [S]` | poll every 500 ms until the station answers (at most S seconds, default 120) |
| `key down\|up\|tap CODE` | press, release, or press and release the keyboard key at scan code set 3 position `CODE` |
| `key-wait [MS [XX]]` | poll without acknowledging until a response carries a key (or key code `XX`), at most MS ms (default 1000) |
| `keys MS` | poll with acknowledge every 10 ms for MS ms, collecting each key code that arrives at a new level |
| `show ROW [N]`, `show keyboard` | print rows or the keyboard's setup (with `-v`; no check) |
| `screenshot FILE` | save the picture (exploration only; no check) |

Expectations (each is checked when it is reached; a failure does not stop
the vector):

| Expectation | Holds when |
| --- | --- |
| `expect none` | the last message got no response |
| `expect resp P...` | the data bytes of the last response match the patterns, in number too; a final `*` allows more |
| `expect frames P/A...` | as `resp`, and each frame's address field is `A` (`.` = any) |
| `expect status P` | the first byte of the last response matches |
| `expect length N` | the last response has N frames |
| `expect busy-polls MIN MAX` | the last settle saw MIN to MAX busy answers before a clear one |
| `expect silent-ms MIN MAX` | the last `await` waited MIN to MAX ms |
| `expect cursor ROW COL` | the cursor is shown at that cell |
| `expect size ROWS COLS` | the screen shows that format |
| `expect chars ROW COL P...` | the characters shown from that cell on match |
| `expect look ROW COL WORD...` | the cell is drawn so: `normal`, or any of `reverse high underline blink colsep hidden` and colour names |
| `expect cursor-shown yes\|no` | whether the cursor is shown |
| `expect statusline COL P...` | the status line's characters from that column on match |
| `expect statuslook COL WORD...` | the status line cell is drawn so (words as `expect look`) |
| `expect level new\|same` | the last response's key level differs from (or equals) the one before |
| `expect keys P...\|none` | the codes the last `keys` step collected |
| `expect keyboard set\|typematic XX`, `expect keyboard mode CODE N` | how the station has set up its keyboard (§4) |
| `expect sound alarm\|click\|none`, `expect sound-reset` | sound since the last sound check |
| `expect printed reset\|none\|length N` | the bytes sent to the printer port since the last `reset`: forget them, there are none, there are N |
| `expect printed contains P...`, `expect printed ends P...` | those bytes contain, or end with, a run matching the patterns |
| `expect answer-ms MIN MAX` | in the last `start`, the station first answered MIN to MAX ms after power-on |

Setting names (§5.1, S-LOC-2) and their values: `terminal-mode
one-display|two-displays|display-printer|two-displays-printer`,
`display-address-1 A`, `display-address-2 A`, `printer-address A`,
`character-set country|multinational`, `column-132 enable|disable`,
`column-separator enable|disable` (colour unit only), `serial PPSSSSSSS` (two plant
positions, then seven serial positions, each 0-9 or A-Z), `row-column
on|off`, `print-key local|system`, `lines-per-inch 3|4|6|8`,
`typematic-rate normal|fast`, `typematic-delay short|normal|long`,
`auto-dim yes|no`, `auto-dim-delay 5|10|20`. With `change` only:
`extended-display off|ps|ecb1|ecb2`. The runner applies them to
the reference by keying through its setup screens; it knows only the
values the vectors use.

A pattern is `XX` (that byte), `XX/MM` (the byte under mask MM equals XX
under MM), `..` (any byte) or `!P` (anything that does not match P). Screen expectations hold if they are met
within 500 ms of the step before them, the controller polling meanwhile:
the screen follows the buffer within a refresh time (S-DSP-1).

No vector contains bytes taken from the firmware image. Expected values are
what the station sent on the cable or showed on its screen.

### 0.5 Running the vectors

```
build/release/tests/em34xx_station_vectors --rom-dir roms --nvram BASE.nvram \
    [--station 3487|fake|both] [--report docs/spec/fakestation-report.md] [-v] \
    tests/station_vectors
```

`BASE.nvram` holds a saved setup: a new unit stops in Offline Setup until it
has a station address and a serial number. `tests/station_vectors/baseline-setup.rc`
makes one (station address 0, One-Display mode, otherwise the defaults):

```
em34xx-headless -S --model 3487 --rom-dir roms --nvram BASE.nvram < tests/station_vectors/baseline-setup.rc
```

Each vector starts from a fresh power-on with a copy of that setup. With
the 3487 the runner exits non-zero if any vector fails: the vectors are
settled facts. FakeStation's results go to the report.

## 1. Link

### 1.1 Addressing

**S-LINK-1** The station answers only at the station address its setup
gives it (0-6; §5); a message whose first frame carries another address is
neither answered nor executed. In One-Display mode it has one address.
*observed* LINK-ADDR-01, LINK-ADDR-02; *documented* for the address range:
PAI 2.4, as cited in docs/twinax-bridge.md. The addresses of the other
terminal modes are in §5.

### 1.2 Frames

**S-LINK-2** A station's response is one message. Every frame of it but the
last carries the station's own address; the last carries 7.
- Before the first Set Mode a poll is answered with one frame, the status,
  with address 7.
- After it, with two: the status with the station's address, then byte 2
  with 7.
- An Activate Read is answered with the data, one byte a frame.
- Loads and Activate Write get no response.

*observed* LINK-PWR-01, LINK-RESP-01, CMD-WD-01.

### 1.3 Power-on and Set Mode

**S-LINK-3** From power-on, and after a Reset (S-CMD-24):
- the station answers every poll (with or without acknowledge or
  reset-LPE) with status `0E`, the power-on exception, in one frame;
- it drops every other message, except a load whose first command is Set
  Mode: that load runs in full. A load with Set Mode later in it is dropped
  whole, Set Mode too;
- Write Control Data does not reset this exception;
- Set Mode (S-CMD-19) ends this state, and the status is then `00`;
- the buffer is all `00` and AC, RC and CR are 0;
- a later Set Mode changes neither the buffer nor the counters.

The station first answers about 12 s after power-on (11 to 13 s in the
vector; polls 500 ms apart). After a Reset it is silent for about 9 s
(S-CMD-24).

*observed* LINK-PWR-01 to LINK-PWR-07, CMD-RD-02; *documented* for the
power-on exception: PAI 2.4.3, p.75, as cited in docs/twinax-bridge.md.

### 1.4 The status byte

**S-LINK-4** Status bit 20 has the opposite value in each poll response from
the one before (link model). *observed* LINK-STAT-01. The other bits:
- busy (S-LINK-5);
- line parity error: not observed, see the open questions;
- the exception (S-CMD-21);
- the response level (S-LINK-6).

**S-LINK-5** The station answers busy while it is preparing a long read. A
controller must settle before an Activate. Loads are not busy: the first
poll after a load, a clear, a move or a format switch finds busy clear.
*observed* LINK-BUSY-01, CMD-LOAD-06 (link model for the number of busy
polls).

**S-LINK-8** Line timing is not observed: the vectors work a message at a
time. *hypothesis* (link model): 1 Mbit/s; a message takes about 8 bit
times of preamble plus 16 bit times a frame; the station starts its
response 45 µs after the controller's message ends. *documented*: the line
runs at 1 Mbit/s (PAI, as cited in docs/twinax-bridge.md).

### 1.5 Keystrokes and the response level

**S-LINK-6** Byte 2 of a poll response carries the keyboard's scan codes
(§4):
- A new code is shown with the response level (status bit 0) changed.
- Until a poll acknowledges a response that carried it (poll `30`), the
  code is repeated at the same level. After the acknowledgement, byte 2 is
  `00` at that level.
- A code that is not acknowledged is withdrawn: byte 2 becomes `00` at a
  new level, at the first poll some 60-120 ms after the code was first
  shown (link model). A controller that polls without acknowledging
  therefore loses keystrokes.
- A held key repeats as the same code at a new level.

*observed* LINK-KEY-01 to LINK-KEY-03; *documented* for the level and the
acknowledgement: PAI p.39-43, as cited in docs/twinax-bridge.md.

### 1.6 Losing the controller

**S-LINK-7** The station keeps its session while polls are at most 2.4 s
apart. After 2.7 s without a poll it treats the controller as gone:
- it clears the screen and the buffer;
- it takes the system available symbol off the status line (S-DSP-8);
- it stops answering for some seconds;
- it then answers with power-on status, as after Reset (S-CMD-24), and
  needs a new Set Mode.

*observed* LINK-TMO-01, LINK-TMO-02. *documented* for the controller's
side: a controller polls every station at least 40 times in 2 s with no
gap over 270 ms (PAI p.38, as cited in docs/twinax-bridge.md).

### 1.7 Line errors

Line parity errors could not be produced from the controller side in this
work (the reference's line interface carries no parity). What the 3487 does
with one is an open question.

## 2. Device commands

### 2.1 Loads and the command queue

**S-CMD-1** A load is executed command by command, in order. A command's
operands must be in the same message: a message ends any command left
incomplete, and the next message starts a new load (its first byte is read
as a command). A command that raises an exception ends its load: the
commands before it have run, the ones after it do not. *observed*
CMD-LOAD-01, CMD-LOAD-02, CMD-LOAD-05.

**S-CMD-2** End of Queue (`62`) ends a load; the bytes after it in the same
message are not executed. *observed* CMD-LOAD-03.

**S-CMD-3** A load sent directly after another, without a poll between
them, is executed after it. *observed* CMD-LOAD-04.

**S-CMD-4** The command queue holds 16 bytes. A load of up to 16 bytes is
executed. A longer load runs its first 16 bytes and then raises exception
`0A`; nothing after the 16th byte is executed. A command whose operands
would run past the 16th byte is an invalid command (`08`) after the part
that fits has been executed (for Write Data and Load Cursor: the data bytes
that fit are written). *observed* CMD-Q-01, CMD-Q-03.

**S-CMD-5** Write Control Data with byte 2 bit `02` makes the queue 64
bytes; S-CMD-4 then applies with 64 in place of 16. *observed* CMD-Q-02,
CMD-WDLC-07.

### 2.2 Counters and the cursor

**S-CMD-6** Load Address Counter (`15 HH LL`) sets AC to `HHLL`. Any value
is accepted, including values at or past the end of the buffer; the check
is made by the command that uses AC. *observed* CMD-REG-01, CMD-REG-02,
CMD-REG-03.

**S-CMD-7** Load Reference Counter (`07 HH LL`) sets RC likewise. *observed*
CMD-REG-02, CMD-REG-03.

**S-CMD-8** Load Cursor (`17 HH LL`) sets CR likewise; the cursor is shown
at that cell. *observed* CMD-REG-02, CMD-REG-03.

**S-CMD-9** Read Registers (`1C`) arms a read; the following Activate Read
returns six bytes: AC, CR, RC, each high byte first. After Set Mode all
three are 0. *observed* CMD-REG-01, CMD-REG-02.

### 2.3 Writing the buffer

**S-CMD-10** Write Data and Load Cursor (`11 n d1 ... dn`) writes the n data
bytes from AC on, adds n to AC and sets CR to the new AC.
- n is a count, 01 to the queue size less 2 (0E, or 3E with the 64-byte
  queue). The n bytes after it are data, whatever their values.
- A count of 00, a count above that limit, or a first byte that is not a
  count at all is an invalid command (`08`).
- A load that ends before n data bytes have arrived writes the ones that
  did (AC and CR advance by that number).
- Writing past the last cell writes up to it, raises `0A` and leaves AC at
  the buffer size; nothing is written at the start of the buffer.

*observed* CMD-WDLC-01 to CMD-WDLC-08, CMD-Q-03.

**S-CMD-11** Write Data (`1E`) is a preactivate command: it ends the load
and arms a write. The Activate Write that follows (`01 d1 ... dn`) writes
its data bytes from AC on and adds their number to AC; CR does not change.
No response is sent. *observed* CMD-WD-01.

**S-CMD-12** After a preactivate command the station accepts only the
Activate it armed; any other command raises `04` and disarms it. An
Activate Write or Activate Read with nothing armed raises `04`. An
Activate Read (`00`) inside a load is an invalid command (`08`). *observed*
CMD-ACT-01 to CMD-ACT-04.

**S-CMD-13** An Activate Write that runs past the last cell writes up to
it, discards the rest, raises `0A` and leaves AC at the buffer size.
*observed* CMD-WD-02.

### 2.4 Reading the buffer

All reads are preactivate commands: they end the load and arm a read, and
the Activate Read that follows returns the data, the last frame with
address 7.

**S-CMD-14** Read Immediate (`08`) returns the one byte at AC and adds 1 to
AC. With AC at or past the end of the buffer it raises `0C` and returns
nothing. *observed* CMD-RI-01, CMD-RI-02.

**S-CMD-15** Command `0A` returns the bytes from AC to the end of AC's row,
and leaves AC at the start of the next row. On the last row it leaves AC at
the buffer size without an exception. With AC at or past the end it raises
`0C`. *observed* CMD-RR-01, CMD-RR-02.

**S-CMD-16** Read Data (`18`) returns the bytes from AC to the end of the
buffer and leaves AC at the buffer size. The station is busy for a few
polls before the data is ready (link model). Once the data is sent,
exception `02` is latched. With AC at the last cell it returns that one
byte; with AC at or past the end it returns nothing and raises `0C`.
*observed* CMD-RD-01 to CMD-RD-04.

### 2.5 Clearing and moving

**S-CMD-17** Clear (`12`) sets every cell from AC through RC to `00`. AC,
RC and CR do not change. If RC is below AC, or at or past the end of the
buffer, it raises `0C` and clears nothing. *observed* CMD-CLR-01 to
CMD-CLR-03.

**S-CMD-18** Commands `06` and `16` move data. Both move L = CR - AC + 1
bytes, one byte at a time from the lowest address up (so an overlapping
move repeats the source).
- `06` copies from AC to RC.
- `16` copies from RC to AC.
- Afterwards AC is CR + 1 and RC is its old value + L; CR does not change.
- If CR is below AC, the move runs backwards: L = AC - CR + 1 bytes, from
  AC down to CR, each into RC and downwards. Afterwards AC is CR - 1 and RC
  is its old value - L. No exception.
- If the source runs past the end of the buffer, it raises `0C`.
- If the target runs past the end, it copies the bytes that fit, then
  raises `0A`; AC and RC are left one past the last byte copied.

*observed* CMD-MOVE-01 to CMD-MOVE-05 (all with `06`). *hypothesis*: that
`16` behaves the same way with source and target exchanged, and their PAI
names.

### 2.6 Mode and control

**S-CMD-19** Set Mode (`13 m`) accepts m = `00`, `03` and `80`, and raises
`08` for `01` and `02`. Before the first Set Mode after power-on the
station runs no other command (§1). *observed* CMD-SM-01; *documented* for
the power-on rule: PAI 2.4.3, p.75, as cited in docs/twinax-bridge.md.

**S-CMD-20** Write Control Data (`05 b1 [b2]`):
- b2 is present if and only if b1 has bit `40`. Without it, the bytes after
  b1 are the next command.
- b1 bit `04` resets the latched exception before the rest of the load
  runs.
- b2 bit `08` selects 27 rows of 132 columns, and its absence 24 rows of
  80. The buffer then has 3696 cells (28 rows of 132) or 2000 (25 rows of
  80). The switch keeps AC, RC and CR.
- b2 bit `02` selects the 64-byte queue (S-CMD-5).

*observed* CMD-WCD-01, CMD-WCD-02, CMD-EXC-02. The other bits of b1 and b2
are covered in §3.

### 2.7 Exceptions

**S-CMD-21** An exception is latched and reported in every poll response
until it is reset. While one is latched:
- a further exception does not replace it;
- a load is dropped from its first command on, unless that command is
  Write Control Data with b1 bit `04`, which resets the latch and lets the
  rest of the load run;
- Set Mode, End of Queue, Load Address Counter, Clear and a Write Control
  Data without bit `04` are all dropped;
- no read can be armed.

*observed* CMD-EXC-01 to CMD-EXC-04.

**S-CMD-22** A command byte with no function raises `08`. Among them:
`0E 1B 1F 22 42 E2 2D 82 C2 FF`. The scan that found them (one boot per
command range, before this document's vectors) found code `08` for most
bytes of devices 1, 2 and 4-7 other than those named in §2.8. *observed*
CMD-INV-01.

### 2.8 Identification reads

**S-CMD-23** Read Device ID and the identification reads, each followed by
Activate Read:

| Command | Answer | |
| --- | --- | --- |
| `0C` (display) | `C2` | *observed* CMD-ID-01; *documented* PAI 3.5.2.1, as cited in docs/twinax-bridge.md |
| `2C` (keyboard) | the keyboard ID: `02` with the 122-key typewriter keyboard | *observed* CMD-ID-02; other keyboards §4 |
| `4C` (indicators) | `80` | *observed* CMD-ID-04 |
| `8C` (model) | `24` on a monochrome unit, `50` on a colour unit (§6) | *observed* CMD-ID-03, ID-MODEL-02 |
| `88` (model data) | 16 bytes: the model ID, `FF FF`, then 13 bytes `00` | *observed* CMD-ID-05 |
| `0B 80` (Read Info) | the vital product data (§6) | *observed* ID-VPD-01 |
| `0B` other parameter | `08`, nothing armed | *observed* CMD-ID-06 |

### 2.9 Reset and polls

**S-CMD-24** Reset (`02`) restarts the station. It stops answering for some
seconds (between 5 and 15 in the vector) and then answers polls as after
power-on: one frame, status `0E` (§1). *observed* CMD-RST-01.

**S-CMD-25** Every command byte whose code is `10` is a poll, whatever
bits 7-5 hold: `90`, `B0`, `D0` and `F0` are answered like `10`. *observed*
CMD-POLL-01. *hypothesis*: what bit 7 of a poll means.

### 2.10 Commands accepted whose function is not yet specified

These command bytes raise no exception when sent alone after Set Mode, but
this document does not yet specify what they do. They come from a scan of
single-byte commands and are recorded so that an implementation knows they
exist; each is an open question.

- device 0: `03 04 09 0D 0F 14 19 1A 1D`;
- device 1: `29`; device 2: `45 49 51 5C`;
- device 3 (`6x`, `7x`): `63 66 68 69 6A 6B 6C 71 72 76 7A 7C 7D 7E`;
- devices 4-7: `89 92 98 9C A2 A8 A9 AC B8 BC C8 C9 CC D8 DC E8 E9 EC F8 FC`.

Hypotheses from the scan:
- device 3 addresses a second plane of the buffer with its own reads and
  writes, probably the extended attributes (§3);
- `1A` and `7A` are preactivate writes, like `1E`;
- `45` and `51` are the indicator writes of S-DSP (§3).

None of these commands changed a visible cell, attribute or colour when
sent with four data bytes after it, or as a preactivate followed by an
Activate Write; several raise an exception in one form or the other. The
set of commands accepted, and every identification answer, are the same
with extended display off, PS, ECB1 and ECB2 (S-LOC-2). So no extended or
text buffer that a controller loads was found, and none is specified.
*observed* by scans (no vector). *hypothesis*: that some of them write
storage the screen does not show.

**S-CMD-26** Command `45` is accepted alone or with one operand byte; no
effect on the screen or status line was seen with `45 FF`. With two or more
operand bytes it raises `08`. *observed* CMD-45-01.

## 3. Display

What the screen shows is observed through em34xx's model of the display
hardware: which cell holds which character code, attribute and colour, and
whether the cursor is on (**display model**). How those are drawn (stroke,
underline position, blink rate) is the model's and is not specified here.

### 3.1 Buffer and screen

**S-DSP-1** The screen follows the buffer within a refresh time: a change
made by a load is on the screen within 500 ms of the load. *observed*: every
screen expectation (§0.4).

**S-DSP-2** Each buffer cell holds one byte. A byte `20`-`3F` is an
**attribute**:
- its own cell is shown blank;
- it sets how every following cell is drawn, across row ends, up to the
  next attribute;
- cells before the first attribute of the buffer are drawn normal.

The attribute's own cell is drawn normal: no underline, reverse or other
effect. *observed* DSP-ATTR-01, DSP-ATTR-04, DSP-ATTR-05, DSP-ATTR-06. *hypothesis*: whether the
look wraps from the last cell to the first.

**S-DSP-3** The attribute bits, of the attribute `20 + bits`:

On the monochrome unit (the colour unit: S-DSP-12):

| Bit | Effect |
| --- | --- |
| `01` | reverse image |
| `02` | high intensity (monochrome) |
| `04` | underline |
| `08` | blink |
| `10` | column separators |
| `07` all three | non-display: the cells are not shown. With `10` (attributes `37`, `3F`) the cells are still marked with column separators. |

The bits combine. *observed* DSP-ATTR-01 to DSP-ATTR-03. *hypothesis*: that
the separators of non-display cells are drawn on the tube (the display
model draws nothing in a hidden cell).

**S-DSP-4** Byte `00` (null) is shown blank. So are `01`-`1F` and `FF`,
except two:
- `1C` (duplicate) is shown as an asterisk with an overline;
- `1F` is shown as a solid block.

*observed* DSP-NULL-01, DSP-SYM-01 (that `1C` and `1F` show something);
their glyphs were observed by looking at the rendered screen.

**S-DSP-5** Every code `40`-`FE` shows its character of EBCDIC code page 037.
This was observed with the default setup (US English): every code was
written and the rendered screen inspected, and DSP-CS-01 checks that the
screen holds the code that was written. Code `41` is a no-break space and
shows blank; `CA` (soft hyphen) shows as a hyphen. *observed* DSP-CS-01.
*hypothesis*: other language setups select other code pages (§5).

| Code | Character | | Code | Character |
| --- | --- | --- | --- | --- |
| `40` | U+0020 SPACE | | `A0` | U+00B5 MICRO SIGN |
| `41` | U+00A0 NO-BREAK SPACE | | `A1` | U+007E TILDE |
| `42` | U+00E2 LATIN SMALL LETTER A WITH CIRCUMFLEX | | `A2` | U+0073 LATIN SMALL LETTER S |
| `43` | U+00E4 LATIN SMALL LETTER A WITH DIAERESIS | | `A3` | U+0074 LATIN SMALL LETTER T |
| `44` | U+00E0 LATIN SMALL LETTER A WITH GRAVE | | `A4` | U+0075 LATIN SMALL LETTER U |
| `45` | U+00E1 LATIN SMALL LETTER A WITH ACUTE | | `A5` | U+0076 LATIN SMALL LETTER V |
| `46` | U+00E3 LATIN SMALL LETTER A WITH TILDE | | `A6` | U+0077 LATIN SMALL LETTER W |
| `47` | U+00E5 LATIN SMALL LETTER A WITH RING ABOVE | | `A7` | U+0078 LATIN SMALL LETTER X |
| `48` | U+00E7 LATIN SMALL LETTER C WITH CEDILLA | | `A8` | U+0079 LATIN SMALL LETTER Y |
| `49` | U+00F1 LATIN SMALL LETTER N WITH TILDE | | `A9` | U+007A LATIN SMALL LETTER Z |
| `4A` | U+00A2 CENT SIGN | | `AA` | U+00A1 INVERTED EXCLAMATION MARK |
| `4B` | U+002E FULL STOP | | `AB` | U+00BF INVERTED QUESTION MARK |
| `4C` | U+003C LESS-THAN SIGN | | `AC` | U+00D0 LATIN CAPITAL LETTER ETH |
| `4D` | U+0028 LEFT PARENTHESIS | | `AD` | U+00DD LATIN CAPITAL LETTER Y WITH ACUTE |
| `4E` | U+002B PLUS SIGN | | `AE` | U+00DE LATIN CAPITAL LETTER THORN |
| `4F` | U+007C VERTICAL LINE | | `AF` | U+00AE REGISTERED SIGN |
| `50` | U+0026 AMPERSAND | | `B0` | U+005E CIRCUMFLEX ACCENT |
| `51` | U+00E9 LATIN SMALL LETTER E WITH ACUTE | | `B1` | U+00A3 POUND SIGN |
| `52` | U+00EA LATIN SMALL LETTER E WITH CIRCUMFLEX | | `B2` | U+00A5 YEN SIGN |
| `53` | U+00EB LATIN SMALL LETTER E WITH DIAERESIS | | `B3` | U+00B7 MIDDLE DOT |
| `54` | U+00E8 LATIN SMALL LETTER E WITH GRAVE | | `B4` | U+00A9 COPYRIGHT SIGN |
| `55` | U+00ED LATIN SMALL LETTER I WITH ACUTE | | `B5` | U+00A7 SECTION SIGN |
| `56` | U+00EE LATIN SMALL LETTER I WITH CIRCUMFLEX | | `B6` | U+00B6 PILCROW SIGN |
| `57` | U+00EF LATIN SMALL LETTER I WITH DIAERESIS | | `B7` | U+00BC VULGAR FRACTION ONE QUARTER |
| `58` | U+00EC LATIN SMALL LETTER I WITH GRAVE | | `B8` | U+00BD VULGAR FRACTION ONE HALF |
| `59` | U+00DF LATIN SMALL LETTER SHARP S | | `B9` | U+00BE VULGAR FRACTION THREE QUARTERS |
| `5A` | U+0021 EXCLAMATION MARK | | `BA` | U+005B LEFT SQUARE BRACKET |
| `5B` | U+0024 DOLLAR SIGN | | `BB` | U+005D RIGHT SQUARE BRACKET |
| `5C` | U+002A ASTERISK | | `BC` | U+00AF MACRON |
| `5D` | U+0029 RIGHT PARENTHESIS | | `BD` | U+00A8 DIAERESIS |
| `5E` | U+003B SEMICOLON | | `BE` | U+00B4 ACUTE ACCENT |
| `5F` | U+00AC NOT SIGN | | `BF` | U+00D7 MULTIPLICATION SIGN |
| `60` | U+002D HYPHEN-MINUS | | `C0` | U+007B LEFT CURLY BRACKET |
| `61` | U+002F SOLIDUS | | `C1` | U+0041 LATIN CAPITAL LETTER A |
| `62` | U+00C2 LATIN CAPITAL LETTER A WITH CIRCUMFLEX | | `C2` | U+0042 LATIN CAPITAL LETTER B |
| `63` | U+00C4 LATIN CAPITAL LETTER A WITH DIAERESIS | | `C3` | U+0043 LATIN CAPITAL LETTER C |
| `64` | U+00C0 LATIN CAPITAL LETTER A WITH GRAVE | | `C4` | U+0044 LATIN CAPITAL LETTER D |
| `65` | U+00C1 LATIN CAPITAL LETTER A WITH ACUTE | | `C5` | U+0045 LATIN CAPITAL LETTER E |
| `66` | U+00C3 LATIN CAPITAL LETTER A WITH TILDE | | `C6` | U+0046 LATIN CAPITAL LETTER F |
| `67` | U+00C5 LATIN CAPITAL LETTER A WITH RING ABOVE | | `C7` | U+0047 LATIN CAPITAL LETTER G |
| `68` | U+00C7 LATIN CAPITAL LETTER C WITH CEDILLA | | `C8` | U+0048 LATIN CAPITAL LETTER H |
| `69` | U+00D1 LATIN CAPITAL LETTER N WITH TILDE | | `C9` | U+0049 LATIN CAPITAL LETTER I |
| `6A` | U+00A6 BROKEN BAR | | `CA` | U+00AD SOFT HYPHEN |
| `6B` | U+002C COMMA | | `CB` | U+00F4 LATIN SMALL LETTER O WITH CIRCUMFLEX |
| `6C` | U+0025 PERCENT SIGN | | `CC` | U+00F6 LATIN SMALL LETTER O WITH DIAERESIS |
| `6D` | U+005F LOW LINE | | `CD` | U+00F2 LATIN SMALL LETTER O WITH GRAVE |
| `6E` | U+003E GREATER-THAN SIGN | | `CE` | U+00F3 LATIN SMALL LETTER O WITH ACUTE |
| `6F` | U+003F QUESTION MARK | | `CF` | U+00F5 LATIN SMALL LETTER O WITH TILDE |
| `70` | U+00F8 LATIN SMALL LETTER O WITH STROKE | | `D0` | U+007D RIGHT CURLY BRACKET |
| `71` | U+00C9 LATIN CAPITAL LETTER E WITH ACUTE | | `D1` | U+004A LATIN CAPITAL LETTER J |
| `72` | U+00CA LATIN CAPITAL LETTER E WITH CIRCUMFLEX | | `D2` | U+004B LATIN CAPITAL LETTER K |
| `73` | U+00CB LATIN CAPITAL LETTER E WITH DIAERESIS | | `D3` | U+004C LATIN CAPITAL LETTER L |
| `74` | U+00C8 LATIN CAPITAL LETTER E WITH GRAVE | | `D4` | U+004D LATIN CAPITAL LETTER M |
| `75` | U+00CD LATIN CAPITAL LETTER I WITH ACUTE | | `D5` | U+004E LATIN CAPITAL LETTER N |
| `76` | U+00CE LATIN CAPITAL LETTER I WITH CIRCUMFLEX | | `D6` | U+004F LATIN CAPITAL LETTER O |
| `77` | U+00CF LATIN CAPITAL LETTER I WITH DIAERESIS | | `D7` | U+0050 LATIN CAPITAL LETTER P |
| `78` | U+00CC LATIN CAPITAL LETTER I WITH GRAVE | | `D8` | U+0051 LATIN CAPITAL LETTER Q |
| `79` | U+0060 GRAVE ACCENT | | `D9` | U+0052 LATIN CAPITAL LETTER R |
| `7A` | U+003A COLON | | `DA` | U+00B9 SUPERSCRIPT ONE |
| `7B` | U+0023 NUMBER SIGN | | `DB` | U+00FB LATIN SMALL LETTER U WITH CIRCUMFLEX |
| `7C` | U+0040 COMMERCIAL AT | | `DC` | U+00FC LATIN SMALL LETTER U WITH DIAERESIS |
| `7D` | U+0027 APOSTROPHE | | `DD` | U+00F9 LATIN SMALL LETTER U WITH GRAVE |
| `7E` | U+003D EQUALS SIGN | | `DE` | U+00FA LATIN SMALL LETTER U WITH ACUTE |
| `7F` | U+0022 QUOTATION MARK | | `DF` | U+00FF LATIN SMALL LETTER Y WITH DIAERESIS |
| `80` | U+00D8 LATIN CAPITAL LETTER O WITH STROKE | | `E0` | U+005C REVERSE SOLIDUS |
| `81` | U+0061 LATIN SMALL LETTER A | | `E1` | U+00F7 DIVISION SIGN |
| `82` | U+0062 LATIN SMALL LETTER B | | `E2` | U+0053 LATIN CAPITAL LETTER S |
| `83` | U+0063 LATIN SMALL LETTER C | | `E3` | U+0054 LATIN CAPITAL LETTER T |
| `84` | U+0064 LATIN SMALL LETTER D | | `E4` | U+0055 LATIN CAPITAL LETTER U |
| `85` | U+0065 LATIN SMALL LETTER E | | `E5` | U+0056 LATIN CAPITAL LETTER V |
| `86` | U+0066 LATIN SMALL LETTER F | | `E6` | U+0057 LATIN CAPITAL LETTER W |
| `87` | U+0067 LATIN SMALL LETTER G | | `E7` | U+0058 LATIN CAPITAL LETTER X |
| `88` | U+0068 LATIN SMALL LETTER H | | `E8` | U+0059 LATIN CAPITAL LETTER Y |
| `89` | U+0069 LATIN SMALL LETTER I | | `E9` | U+005A LATIN CAPITAL LETTER Z |
| `8A` | U+00AB LEFT-POINTING DOUBLE ANGLE QUOTATION MARK | | `EA` | U+00B2 SUPERSCRIPT TWO |
| `8B` | U+00BB RIGHT-POINTING DOUBLE ANGLE QUOTATION MARK | | `EB` | U+00D4 LATIN CAPITAL LETTER O WITH CIRCUMFLEX |
| `8C` | U+00F0 LATIN SMALL LETTER ETH | | `EC` | U+00D6 LATIN CAPITAL LETTER O WITH DIAERESIS |
| `8D` | U+00FD LATIN SMALL LETTER Y WITH ACUTE | | `ED` | U+00D2 LATIN CAPITAL LETTER O WITH GRAVE |
| `8E` | U+00FE LATIN SMALL LETTER THORN | | `EE` | U+00D3 LATIN CAPITAL LETTER O WITH ACUTE |
| `8F` | U+00B1 PLUS-MINUS SIGN | | `EF` | U+00D5 LATIN CAPITAL LETTER O WITH TILDE |
| `90` | U+00B0 DEGREE SIGN | | `F0` | U+0030 DIGIT ZERO |
| `91` | U+006A LATIN SMALL LETTER J | | `F1` | U+0031 DIGIT ONE |
| `92` | U+006B LATIN SMALL LETTER K | | `F2` | U+0032 DIGIT TWO |
| `93` | U+006C LATIN SMALL LETTER L | | `F3` | U+0033 DIGIT THREE |
| `94` | U+006D LATIN SMALL LETTER M | | `F4` | U+0034 DIGIT FOUR |
| `95` | U+006E LATIN SMALL LETTER N | | `F5` | U+0035 DIGIT FIVE |
| `96` | U+006F LATIN SMALL LETTER O | | `F6` | U+0036 DIGIT SIX |
| `97` | U+0070 LATIN SMALL LETTER P | | `F7` | U+0037 DIGIT SEVEN |
| `98` | U+0071 LATIN SMALL LETTER Q | | `F8` | U+0038 DIGIT EIGHT |
| `99` | U+0072 LATIN SMALL LETTER R | | `F9` | U+0039 DIGIT NINE |
| `9A` | U+00AA FEMININE ORDINAL INDICATOR | | `FA` | U+00B3 SUPERSCRIPT THREE |
| `9B` | U+00BA MASCULINE ORDINAL INDICATOR | | `FB` | U+00DB LATIN CAPITAL LETTER U WITH CIRCUMFLEX |
| `9C` | U+00E6 LATIN SMALL LETTER AE | | `FC` | U+00DC LATIN CAPITAL LETTER U WITH DIAERESIS |
| `9D` | U+00B8 CEDILLA | | `FD` | U+00D9 LATIN CAPITAL LETTER U WITH GRAVE |
| `9E` | U+00C6 LATIN CAPITAL LETTER AE | | `FE` | U+00DA LATIN CAPITAL LETTER U WITH ACUTE |
| `9F` | U+00A4 CURRENCY SIGN | |  | |

### 3.2 Formats and the cursor

**S-DSP-6** The screen shows 24 rows of 80 columns, or 27 rows of 132 after
WCD byte 2 bit `08` (S-CMD-20). In each format the buffer has one row more
than the screen shows; what that row is for is an open question. Switching
format keeps the buffer: each cell keeps its address, so it shows at the
row and column that address has in the new format. *observed*
DSP-WIDE-01, CMD-WCD-01, CMD-WCD-03.

**S-DSP-7** The cursor is shown at the cursor address (CR). WCD byte 1 bit
`80` hides it. *observed* DSP-CUR-01, DSP-CUR-02. Its shape (block or
underline, a setup option) and blinking (WCD byte 1 bit `20`) are not
observable through the display model: open questions.

### 3.3 The status line

**S-DSP-8** Below the screen's rows, under a rule, the status line shows:

| Column | Shows |
| --- | --- |
| 0 | a solid square while the controller is polling the station (system available) |
| 3 | message waiting (indicator bit `80`) |
| 8 | input inhibited: an X (indicator bit `02`) |
| 41 | insert mode: a caret (indicator bit `08`) |
| right end | the cursor position, `row/column`, both counted from 1. The `/` stands at the third column from the right on a 24x80 screen and at the fourth on 27x132, so that the largest column number fits after it; the row is right-aligned before it. |

The cursor position is not shown while WCD hides the cursor. *observed*
DSP-CUR-01, DSP-CUR-02, DSP-IND-01, DSP-SA-01, LINK-TMO-02.

The system available symbol appears after the first Set Mode, within the
refresh time (S-DSP-1), and stays until the controller is lost (S-LINK-7).
*observed* DSP-SA-01, DSP-SA-02, LINK-TMO-02.

**S-DSP-9** The indicators command (`51 b`) sets the indicators: bit `80`
message waiting, `08` insert, `02` input inhibited (S-DSP-8). *observed*
DSP-IND-01; *documented* for the bits: PAI 2.4.16.1, as cited in
docs/twinax-bridge.md. *hypothesis*: the other bits.

### 3.4 Sound

**S-DSP-10** WCD byte 1 bit `01` sounds the alarm; bit `02` switches the
keyboard clicker off. *hypothesis*: the reference board model does not yet
produce sound, so neither could be observed (open questions). The bit
names are those em34xx's controller uses (`src/host/twinax/wsc/device_commands.hpp`).

### 3.5 Before Set Mode

**S-DSP-11** Before the first Set Mode (after power-on or a Reset) the
screen is blank, the cursor is shown at row 1, column 80 and the status
line shows only its position, "1/80". *observed* DSP-PRE-01.

### 3.6 The colour unit

The colour unit (3487-HC, model ID `50`, S-ID-1) keeps the buffer, the
commands and the attribute positions of the monochrome unit (S-DSP-2): an
attribute still shows as a blank cell and sets the look of the cells after
it. Only what the attribute byte means changes. "Drawn in a colour" below
is the colour the station selects for the cell; the shades are not
observable (S-DSP-15).

**S-DSP-12** On the colour unit the attribute `20`-`3F` selects a colour
and a look; there is no high intensity:

| Attribute | Colour | Look |
| --- | --- | --- |
| `20` | green | normal |
| `21` | green | reverse |
| `22` | white | normal |
| `23` | white | reverse |
| `24` | green | underline |
| `25` | green | reverse, underline |
| `26` | white | underline |
| `27` | | non-display |
| `28` | red | normal |
| `29` | red | reverse |
| `2A` | red | blink |
| `2B` | red | reverse, blink |
| `2C` | red | underline |
| `2D` | red | reverse, underline |
| `2E` | red | underline, blink |
| `2F` | | non-display |
| `30` | turquoise | column separators |
| `31` | turquoise | column separators, reverse |
| `32` | yellow | column separators |
| `33` | yellow | column separators, reverse |
| `34` | turquoise | column separators, underline |
| `35` | turquoise | column separators, reverse, underline |
| `36` | yellow | column separators, underline |
| `37` | | non-display, marked with column separators |
| `38` | pink | normal |
| `39` | pink | reverse |
| `3A` | blue | normal |
| `3B` | blue | reverse |
| `3C` | pink | underline |
| `3D` | pink | reverse, underline |
| `3E` | blue | underline |
| `3F` | | non-display, marked with column separators |

As a rule: bit `01` is reverse and bit `04` underline, as on the
monochrome unit, and the non-display attributes are the same four. But bits
`02`, `08` and `10` together choose the colour (`02` white over green,
`08` red, `10` turquoise and, with `02`, yellow; `18` pink and, with `02`,
blue). Column separators come with `10` alone, and blink only with red,
from `2A`, `2B` and `2E`. So `28` is plain red, not blink, and `30`-`36`
are drawn in colour, not blinking. Cells before the first attribute, blank
cells after `20`, and the attribute cells themselves are green. *observed*
DSP-COL-01 to DSP-COL-04, DSP-COL-06. *hypothesis*: that this is the
5250 colour table IBM publishes for its colour stations (open questions).

**S-DSP-13** The colour unit's Offline Setup has a Column Separator
setting (S-LOC-2), **enable** or disable. With disable, `30`-`36` are drawn
in their colours with no column separators; `37` and `3F` are still marked
as with enable. The monochrome unit does not offer the setting and always
shows column separators. *observed* DSP-COL-05 (disable), DSP-COL-03
(enable).

**S-DSP-14** On the colour unit the whole status line (S-DSP-8), its
symbols, the cursor position and operator error codes (S-LOC-7) are drawn
blue. *observed* DSP-COL-07. *hypothesis*: the colours of the rule above the
status line (blue in the display model, not seen to be chosen by the
station) and of the cursor (the display model inverts the cell, so it takes
the cell's colour).

**S-DSP-15** Not observable through the display model, so *hypothesis*:
- the shades: the display model draws the seven colours as saturated green,
  white, red, turquoise (cyan), yellow, pink (magenta) and a light blue, on
  black;
- reverse: the cell is filled with its colour and the character drawn in
  black;
- blink: the character, underline and separators of a red blinking cell go
  off and on together, at the monochrome unit's rate.

The colour unit's own setup screens use the colours too (titles and
function key lines blue, choices white, the selected choice yellow, error
messages red), which an operator sees but no vector checks. *observed* on
the rendered screen.

**S-DSP-16** No command or setting switches the colour unit to monochrome
looks: the controller learns that the station is a colour unit only from
the model ID (`50`, S-ID-1), and nothing it sends changes the colour
mapping. Extended display (S-LOC-2) does not change it either. *observed*
DSP-COL-01 to DSP-COL-04 at the defaults; for extended display PS, ECB1 and
ECB2, by comparing the cells (no vector).

## 4. Keyboard

The station reads its keyboard itself and sends the controller one code per
event, in the second frame of a poll response (S-LINK-6). This section
covers the 122-key typewriter keyboard, the one attached by default. Keys
are named by their scan code set 3 position (as em34xx's keyboard model
numbers them; docs/keyboard.md), since that is what an implementation is
driven with; the legends on the keys are given where they are documented.

### 4.1 Identification

**S-KBD-1** Read Device ID to the keyboard (`2C`, S-CMD-23) answers with
a byte saying which keyboard is attached:

| Keyboard | Answer |
| --- | --- |
| 122-key, U.S. English | `02` |
| 122-key, Data Entry U.S. English | `04` |
| 122-key, every other layout tried (German, French, U.K., Japanese) | `0A` |

*observed* KBD-ID-US, KBD-ID-US-DATAENTRY, KBD-ID-DE, KBD-ID-FR, KBD-ID-UK,
KBD-ID-JP. *documented*: `02` typewriter, `0A` world trade typewriter, bit
`80` for the Enhanced keyboard (PAI fig. 41, as cited in docs/keyboard.md);
`04` is not among the documented values. With an Enhanced keyboard
attached, the emulated station did not come on line, so that case is an
open question.

### 4.2 Key codes

**S-KBD-2** Each key position sends the code below when pressed. Keys
not in the table send nothing (§4.4). Holding a key repeats its code
(S-LINK-6). *observed* KBD-122-01 to KBD-122-07, KBD-122-SH-*.
*documented*: these are the codes of PAI fig. 105, as cited in
docs/keyboard.md.

| Key | Press | Release | | Key | Press | Release |
| --- | --- | --- | --- | --- | --- | --- |
| `04` | `66` | — | | `44` | `29` | — |
| `05` | `7C` | — | | `45` | `3A` | — |
| `06` | `75` | — | | `46` | `39` | — |
| `07` | `6F 31` | — | | `47` | `6F 39` | — |
| `08` | `6F 57 31` | — | | `48` | `6F 57 39` | — |
| `0B` | `7D` | — | | `49` | `09` | — |
| `0C` | `67` | — | | `4A` | `0A` | — |
| `0D` | `20` | — | | `4B` | `19` | — |
| `0E` | `3E` | — | | `4C` | `1A` | — |
| `0F` | `6F 32` | — | | `4D` | `2A` | — |
| `10` | `6F 57 32` | — | | `4E` | `3B` | — |
| `11` | `7E` | — | | `4F` | `6F 3A` | — |
| `12` | `57` | `D7` | | `50` | `6F 57 3A` | — |
| `13` | `0E` | — | | `51` | `0C` | — |
| `14` | `54` | `D4` | | `52` | `1B` | — |
| `15` | `21` | — | | `53` | `1C` | — |
| `16` | `31` | — | | `54` | `2B` | — |
| `17` | `6F 33` | — | | `55` | `3C` | — |
| `18` | `6F 57 33` | — | | `56` | `6F 3B` | — |
| `1A` | `01` | — | | `57` | `6F 57 3B` | — |
| `1B` | `12` | — | | `58` | `68` | — |
| `1C` | `11` | — | | `59` | `56` | `D6` |
| `1D` | `22` | — | | `5A` | `2D` | — |
| `1E` | `32` | — | | `5B` | `2C` | — |
| `1F` | `6F 34` | — | | `5C` | `2D` | — |
| `20` | `6F 57 34` | — | | `5D` | `61` | — |
| `21` | `03` | — | | `5E` | `6F 3C` | — |
| `22` | `02` | — | | `5F` | `6F 57 3C` | — |
| `23` | `13` | — | | `60` | `70` | — |
| `24` | `23` | — | | `61` | `72` | — |
| `25` | `34` | — | | `63` | `71` | — |
| `26` | `33` | — | | `64` | `0C` | — |
| `27` | `6F 35` | — | | `65` | `6C` | — |
| `28` | `6F 57 35` | — | | `66` | `3D` | — |
| `29` | `0F` | — | | `67` | `4B` | — |
| `2A` | `04` | — | | `69` | `41` | — |
| `2B` | `14` | — | | `6A` | `73` | — |
| `2C` | `25` | — | | `6B` | `44` | — |
| `2D` | `24` | — | | `6C` | `47` | — |
| `2E` | `35` | — | | `6D` | `57 6C` | — |
| `2F` | `6F 36` | — | | `6E` | `4C` | — |
| `30` | `6F 57 36` | — | | `6F` | `62` | — |
| `31` | `06` | — | | `70` | `40` | — |
| `32` | `05` | — | | `71` | `4A` | — |
| `33` | `16` | — | | `72` | `42` | — |
| `34` | `15` | — | | `73` | `45` | — |
| `35` | `26` | — | | `74` | `46` | — |
| `36` | `36` | — | | `75` | `48` | — |
| `37` | `6F 37` | — | | `76` | `1D` | — |
| `38` | `6F 57 37` | — | | `77` | `1E` | — |
| `3A` | `07` | — | | `79` | `4D` | — |
| `3B` | `17` | — | | `7A` | `43` | — |
| `3C` | `27` | — | | `7B` | `55` | — |
| `3D` | `37` | — | | `7C` | `4E` | — |
| `3E` | `38` | — | | `7D` | `49` | — |
| `3F` | `6F 38` | — | | `7E` | `4F` | — |
| `40` | `6F 57 38` | — | | `7F` | `50` | — |
| `41` | `08` | — | | `83` | `78` | — |
| `42` | `18` | — | | `84` | `50` | — |
| `43` | `28` | — | |  | | |

**S-KBD-3** Only Shift and Shift Lock send a code on release: the press
code with bit `80` set. Every other key sends nothing when released. *observed*
KBD-122-01 to KBD-122-07.

**S-KBD-4** Shift states:
- Shift (`12` left, `59` right) sends `57` / `56` on press and `D7` / `D6`
  on release. Keys pressed meanwhile send their ordinary code; the
  controller applies the shift. *observed* KBD-SHIFT-01.
- Shift Lock (`14`) likewise sends `54` on press and `D4` on release; the
  controller keeps the lock. *observed* KBD-SHIFT-02, KBD-122-01.
- Alt (`19`, `39`) sends nothing itself. A key pressed with Alt sends `6F`
  followed by its code. *observed* KBD-ALT-01.
- Rule (`62`) with Alt is the exception: it sends `6D` alone, with no `6F`
  before it, both with Alt held and after the right Alt latch. The latch
  stays for the keys after it. *observed* KBD-ALT-06. *hypothesis*: whether
  it also switches the ruler (the ruler is not observable through the
  display model); the PAI's Home for Alt+Rule, which a controller makes
  of `6D`, suggests not.
- Other keys that do not send `6F` and their own code with Alt (each
  checked in a fresh session):
  - the digit row and its neighbours (`0E 16 1E 26 25 2E 36 3D 3E 46 45
    4E 55 5D 66`) send `6F 51`, as the function keys do;
  - the upper row of function keys (`08 10 18 20 28 30 38 40 48 50 57
    5F`, which alone send `6F 57` and a code) send `6F 51` too, with no
    shift;
  - `0B` sends `6F 3E`; `6D` sends `6F 6C` (without the `57` it sends
    alone); `06` sends `6F 57 3D` and leaves the shift made, so the next
    key sends `D7` first; `6F` and `67` send nothing;
  - Setup (`01`), Print (`03`), Record (`09`), Play (`0A`) and `02`, `68`,
    `78` send nothing with Alt either.

  Every other position that sends a code sends `6F` and that code. No key
  is handled as a text function. *observed* KBD-ALT-07 and the sweep
  behind it. *hypothesis*: what the controller makes of `6F 51`.
- With Alt, function keys F2, F3, F8, F9 and F10 (`0F 17 3F 47 4F`) send
  nothing and leave no mode behind; F1 (`07`) starts a local function
  (§5) that takes the keys after it, except Reset, which still sends `7E`;
  a second Alt with F1 ends it; every other function key, upper row
  included, sends `6F 51`, whichever key it is. *observed* KBD-ALT-03 to
  KBD-ALT-05.
- Position `39` is set make-only (S-KBD-5), so the station sees its press
  but never its release: once it has been pressed, every later key is sent
  with the `6F` prefix, and pressing `39` or `19` again does not end that.
  *observed* KBD-RALT-01. *hypothesis*: that this is what a real unit
  does; it may be an effect of the keyboard model (open questions).
- The function keys send `6F` followed by `31`-`3C`. Those in the upper row
  (F13-F24) send `6F 57 3x`: the station puts itself in upper shift for the
  controller. The matching `D7` is not sent when the key is released, nor
  after a time (not within 1.8 s); it comes just before the next key's
  codes. With Shift held, an upper-row key sends `6F 3x` alone (the
  controller is already in upper shift) and no `D7` follows. Delete (`6D`)
  does the same, giving `57 6C`; Insert (`65`) sends `6C` alone. *observed*
  KBD-122-SH-*, KBD-122-01 to KBD-122-07, KBD-SHIFT-03, KBD-SHIFT-04.

**S-KBD-7** The station holds key codes until the controller acknowledges
them: up to 7. When an 8th arrives, the 7th held code is replaced by `FF`
(overrun) and further keys are lost. Once the held codes have been
acknowledged, keys are accepted again. Keys pressed before the first Set
Mode are dropped. *observed* KBD-QUEUE-01 to KBD-QUEUE-04 (keys 30 ms apart,
the controller silent meanwhile). *documented*: `FF` means keyboard
overrun (PAI 2.4.3, as cited in docs/keyboard.md).

### 4.3 How the station sets the keyboard up

**S-KBD-5** At power-on the station puts the keyboard in scan code set 3
and sets each key's behaviour:
- typematic (repeats while held, no release code): 02 0D 0E 13 15 16 1A 1B 1C 1D 1E 21 22 23 24 25 26 29 2A 2B 2C 2D 2E 31 32 33 34 35 36 3A 3B 3C 3D 3E 41 42 43 44 45 46 49 4A 4B 4C 4D 4E 51 52 53 54 55 5B 5C 5D 60 61 63 64 65 66 68 69 6A 6B 6C 6D 6E 70 71 72 73 74 75 76 77 78 79 7A 7B 7D 7E 7F 80 81 82 84 85 86 87 88 89 8A 8E 8F;
- make/break (a release code, no repeat): 0F 12 14 17 19 47 4F 59 67 6F 8B 8C 8D;
- make only: every other position.

It sets the typematic byte `2C`. *observed* KBD-MODES-01. *hypothesis*: by
the keyboard's usual encoding, `2C` means a 500 ms delay and about 10
repeats per second. Seen from the cable, S-KBD-3 follows from this: only
make/break keys can report a release, and the station forwards that only
for the shift keys.

### 4.4 Keys the station keeps

**S-KBD-6** These positions send nothing to the controller:
`01` `02` `03` `09` `0A` `19` `39` `62` `68` `78` `80` `81` `82` `85` `86` `87` `88` `89` `8A` `8B` `8C` `8D` `8E` `8F`. Some have no key on the
122-key keyboard. Among those that do:

| Key | Use (observed on the screen) |
| --- | --- |
| `01` (Setup, documented) | opens the setup menu (§5) |
| `03` (Print) | starts a local screen print; it is kept because local printing is set up in the baseline. *documented* that it is kept only then (3489 User's Guide, as cited in docs/keyboard.md) |
| `09` (Record) | starts recording keystrokes; the status line says so |
| `0A` (Play) | plays recorded keystrokes back |
| `62` (Rule) | switches the ruler line on and off; with Alt it sends `6D` (S-KBD-4) |
| `19`, `39` (Alt) | modify other keys (S-KBD-4) |

Alt with F1 (`07`) sends nothing either (KBD-ALT-02). Alt with
Reset (`11`) and Alt with `67` are also kept (KBD-ALT-02); each makes the
status line show a four-digit number (§5). *observed* KBD-122-01 to
KBD-122-07 (that nothing is sent). What each key does is covered in §5
and is observed by looking at the rendered screen only.

## 5. Local functions

What the station does on its own: its setup, the sessions it offers, the
keys it keeps (S-KBD-6), its operator error codes and its printer port.
The setup's screens and how they are navigated are not specified: an
implementation may hold the same settings any way it likes. What is
specified is each setting's values, its default, and what it changes that
a controller or an operator can see. The vectors drive the reference's own
setup screens to change a setting; those key sequences are not part of
the requirements.

### 5.1 Setup

**S-LOC-1** The station has two setups:
- **Offline Setup**, entered by holding the Setup key (`01`) while the
  station powers on, and shown by a new unit that has no station address
  yet. It holds the settings that decide how the station presents itself
  on the cable (§5.3) and the serial number. Leaving it restarts the
  station, which then answers with power-on status.
- **Online Setup**, opened by the Setup key at any other time, also while
  the station is on line. It holds the display, printer, keyboard and
  calculator settings, and shows the offline settings read-only.

*observed* LOC-MODE-01 (Offline Setup, then power-on status), LOC-TYPM-01
(Online Setup while on line); a new unit stopping in Offline Setup was
observed in making the baseline setup (§0.5). What the menus show was
observed on the rendered screen. *hypothesis*: whether the sessions keep
answering polls while Online Setup is shown.

**S-LOC-2** The settings, their values (default first in **bold** where
the baseline setup did not change it) and what each was seen to change.
Settings marked "not observed" are listed so that an implementation keeps
them; their effect is a hypothesis.

Offline settings:

| Setting | Values | Effect |
| --- | --- | --- |
| Terminal mode | **one display**, two displays, display and printer, two displays and printer | which addresses answer (S-LOC-3). *observed* LOC-MODE-01 to LOC-MODE-04 |
| First display address | 0-6; a new unit has none and stays in Offline Setup until one is set | the station address (S-LINK-1). *observed* LINK-ADDR-01 |
| Second display address | 0-6, not the first one; only in the two-display modes | *observed* LOC-MODE-01 |
| Printer address | 0-6, not a display address; only in the printer modes | *observed* LOC-MODE-03, LOC-MODE-04 |
| Printer model | **4201/4202**; 4201-3, 4202-3, 4207/4208, 4072, 4216-010, 4212, 5201, 5202/5204, 4019, 4029, 4226, 2380/2381, 2390/2391, HP ThinkJet, HP LaserJet III | what the station sends to its printer port (S-LOC-8). Only the default is observed |
| Display character set | **country specific**, multinational | with the U.S. keyboard, country specific shows code page 037 (S-DSP-5). Multinational shows code page 500: the seven codes `4A 4F 5A 5F B0 BA BB` change character, the cells keep their codes, and no identification answer changes. *observed* LOC-CS-01; the glyphs by comparing the rendered screens |
| 132 column screen | **enable**, disable | nothing seen: with disable, Write Control Data still selects 27x132. *observed* LOC-132-01 |
| Printer emulation | 5256, 4214, 3812 SCS | offered only in the printer modes. Not observed; *hypothesis*: what the printer session (S-LOC-9) emulates |
| Column separator | **enable**, disable | colour unit only: whether attributes `30`-`36` show column separators (S-DSP-13). *observed* DSP-COL-05 |
| Super/subscript, symbol code page (899, 437) | | offered only in other modes or units. Not observed |
| ASCII printer type | **standard**, user defined (with an ID 00-99) | not observed |
| Program download ID | **00**-99 | not observed |
| Serial number | nine positions, each 0-9 or A-Z: two for the plant of manufacture, seven for the serial | the vital product data: the serial in bytes 23-29, the plant in bytes 32-33 (S-ID-2). *observed* LOC-SER-01 |

Online settings:

| Setting | Values | Effect |
| --- | --- | --- |
| Alarm volume | off, 1, 2, **3**, 4, high | not observable (S-DSP-10) |
| Cursor style | **underline**, block | not observable through the display model |
| Cursor blink | yes, **no** | not observable through the display model |
| Row/column indicator | **on**, off | off: the cursor position is not shown on the status line (S-DSP-8). *observed* LOC-ROWCOL-01 |
| Rule line: style, intensified, follows cursor | **horizontal**, vertical, cross; yes, **no**; **yes**, no | the ruler of the Rule key (S-LOC-6). On the colour unit "intensified" is replaced by a colour, white or **green**. Not observable through the display model |
| Auto dim, delay | **yes**, no; 5, **10**, 20 minutes | after the delay without a key the screen goes dark; the key that brings it back is not sent. The time runs from the last key, or from Set Mode if no key has been pressed. With the default, the reference dims about 362 s of emulated time after it (a key 360 s later is sent, one 364 s later is not; the edge moves by a second or two with the timing of the vector), not 600 (open questions). *observed* LOC-DIM-01 to LOC-DIM-06; the dark screen on the rendered screen |
| Extended display | **off**, PS, ECB1, ECB2; the colour unit also offers ECB3 | no identification answer changes, and on the colour unit the colours do not change (S-DSP-16). Not kept over a power cycle (S-LOC-4). *observed* LOC-EXT-01. Otherwise not observed |
| Split screen format, reverse image | | offered only in other modes or units. Not observed |
| Lines per inch | 3, 4, **6**, 8 | the line spacing of local prints (S-LOC-8). *observed* LOC-PRT-01, LOC-PRT-03 |
| Characters per inch | 5, 6, 8.5, **10**, 12, 17, proportional | local prints. Only the default observed |
| Print quality; character width; character height | **draft**, letter, enhanced; standard, double; **standard**, double | local prints. Only the defaults observed |
| Print key | **local**, system | system: the Print key is sent to the controller as `6E` (with Shift `57 6E D7`) and prints nothing; local: it starts a local print (S-LOC-8). *observed* LOC-PKEY-01, LOC-PRT-01 |
| Trim border; form feed after print | intensify, **normal**; **yes**, no | local prints. Only the defaults observed |
| Keyboard clicker, volume | **yes**, no; off, 1, 2, **3**, 4, high | not observable |
| Typematic rate and delay | **normal**, fast; short, **normal**, long | the keyboard's typematic setting (S-KBD-5): rate normal `0C`, fast `04`, plus delay short `00`, normal `20`, long `60`. *observed* LOC-TYPM-01 to LOC-TYPM-04, KBD-MODES-01 |
| Calculator decimal point | **period**, comma | the calculator (S-LOC-6). Not observed |

**S-LOC-4** Every setting but extended display is kept over a power cycle, and so are keystroke
recordings (S-LOC-6). *observed* LOC-TYPM-01 to LOC-TYPM-04, LOC-ROWCOL-01,
LOC-REC-01. Extended display is back at off after a power cycle, on both
units. *observed* on the rendered setup screen after a power cycle; no
vector, since a vector cannot read a setting back. So vectors set it with
`change`, not `setting` (§0.4).

### 5.2 Sessions and addresses

**S-LOC-3** The terminal mode decides which station addresses answer:

| Mode | Answers at |
| --- | --- |
| one display | the first display address |
| two displays | the first and the second display address |
| display and printer | the first display address and the printer address |
| two displays and printer | both display addresses and the printer address |

Each display address is a complete display station as §1-§4 and §6
describe it, with its own buffer, counters, exception, Set Mode and
keystroke queue: both answer power-on status at first, and both give model
ID `24`. Reset (S-CMD-24) restarts only the session it is sent to; the
other keeps its buffer and stays on line. Only one display session is on the screen at a time; the keyboard
belongs to the session on the screen, and keys never go to the other one.
*observed* LOC-MODE-01, LOC-MODE-02, LOC-MODE-04, LOC-MODE-05.
*hypothesis*: that losing the controller on one session (S-LINK-7)
likewise leaves the other one alone.

**S-LOC-5** In the two-display modes, Jump (Alt with `6F`) shows the other
session and gives it the keyboard. Column 1 of the status line shows `2`
while the second session is on the screen. The system available symbol
(S-DSP-8) is shown while the session on the screen is being polled.
*observed* LOC-MODE-02; the system available symbol by probing only.
*hypothesis*: what column 1 shows for the first session (it was blank).

### 5.3 Keys the station keeps

**S-LOC-6** What the kept keys (S-KBD-6) do:
- **Setup** (`01`): Online Setup (S-LOC-1).
- **Print** (`03`): with the print key setting at local, a prompt from
  column 0 of the status line: it names the print (of the screen), and to
  the right it says that Enter prints and Print leaves. Enter then prints
  the screen on the printer port (S-LOC-8). A letter key at the prompt is
  not sent, prints nothing and leaves the prompt up. At system, Print is
  sent instead (S-LOC-2). *observed* LOC-PRT-01, LOC-PRT-05; the prompt's
  content on the rendered screen.
- **Record** (`09`), then a function key (F1-F12): records into that key.
  The status line shows that recording is on, the room left (1500 at
  first) and the key. The keys typed meanwhile still go to the
  controller. Record again ends the recording. A key other than a
  function key after Record is refused with code 9003. *observed*
  LOC-REC-01 (F1), LOC-REC-02. *hypothesis*: F2-F12 alike (the status
  line shows twelve places).
- While recording, Play does not play: the function key after it is sent
  (and recorded) as itself. *observed* LOC-REC-04.
- **Play** (`0A`), then a function key: sends that key's recording to the
  controller, as if typed. Play followed by any other key gives 9003.
  *observed* LOC-REC-01, LOC-REC-03.
- **Alt with F1**: the calculator, on the status line, until Alt with F1
  again (S-KBD-4). How it calculates is not specified (open questions).
- **Rule** (`62`): nothing is sent (S-KBD-6). *hypothesis*: it switches a
  ruler line on and off, shaped by the rule line settings (S-LOC-2); the
  display model does not show it.
- **Jump** (Alt with `6F`): S-LOC-5; with one display session it gives
  code 9030.
- The key that ends auto dim is not sent (S-LOC-2). *observed* LOC-DIM-01.

**S-LOC-7** Operator error codes: a four-digit number at columns 28-31 of
the status line. The next key clears it and is then handled as usual (sent
to the controller, if it is sent at all); Alt alone also clears it. Seen so far:

| Code | When |
| --- | --- |
| 9003 | Record followed by a key that is not a function key |
| 9015 | Alt with Reset (`11`) |
| 9030 | Jump with only one display session |
| 9032 | Alt with `67` (change screen format) |

*observed* LOC-ERR-01, LOC-ERR-02, LOC-REC-02, LOC-REC-03. *hypothesis*:
the meanings; other codes exist.

### 5.4 The printer port

**S-LOC-8** A local print (Print, then Enter) sends the screen to the
parallel printer port. With the default printer model (4201/4202) the
station sends:
1. two character downloads (the Proprinter command `ESC =`): the first
   empty, the second of 587 bytes. Their content is not given here (open
   questions);
2. printer set-up: code page 850 (`ESC [ T` with `03 52`), a font
   selection (`ESC [ I`), the line spacing (`ESC A n`, n/72 inch: `0C`
   for 6 lines per inch, `09` for 8; then `ESC 2`), double width and
   height off, 10 characters per inch (`DC2`), draft quality (`ESC I 04`)
   and the second character set (`ESC 6`);
3. each of the screen's rows as 80 characters, followed by CR LF (below);
4. a form feed (form feed after print: yes).

Nothing comes between the set-up and the first character of the first row.
For a screen of characters that need no escape, that is 2615 bytes in all
for 24x80: 4 + 591 + 51 + 24 x 82 + 1. The set-up is exactly these 51
bytes, in this order (the names on the right are a *hypothesis* from the
Proprinter command set; the bytes are observed):

```
1B 5B 54 05 00 00 00 03 52 00    ESC [ T  code page 850
1B 5B 49 05 00 00 0B 00 90 01    ESC [ I  font selection
1B 5B 5C 02 00 48 00             ESC [ \  vertical units
1B 32                            ESC 2
1B 41 0C                         ESC A    line spacing 12/72 inch (09 at 8 lines per inch)
1B 32                            ESC 2    start that spacing
1B 5B 40 03 00 00 00 01          ESC [ @  double width and height off
1B 57 00                         ESC W    double width off
12                               DC2      10 characters per inch
1B 49 04                         ESC I    print quality
1B 36                            ESC 6    character set 2
```

At 8 lines per inch the same set-up is sent once more, with `ESC A 09`,
before the first row (LOC-PRT-03).

The second download's count field (587) is the number of bytes after it.
They are two header bytes, `14` and `B0` (*hypothesis*: the 4201's
download mode and the first character code), then 45 records of 13 bytes
for the printer codes `B0` to `DC` in order: a flag byte (`00`, `80` for
one character), an attribute byte (mostly `8B`) and 11 columns of dots.
The patterns are the reference's own and are not given here; an
implementation draws its own in the same structure.

The characters of the screen are printed as follows:
- a character that code page 437 has is sent as its 437 code (146 of the
  codes `40`-`FE`; no-break space as a space, middle dot as `F9`);
- section sign as `ESC ^ 15` (437's character `15` through the
  print-all-characters command);
- the other 43 characters, which 437 lacks, as one of the downloaded
  codes `B0`-`DC`. Among them: the vertical line (`4F`), broken bar,
  soft hyphen, the capital letters with grave, acute, circumflex, tilde
  or diaeresis that 437 lacks, eth, thorn, the superscripts one and three,
  and the cedilla, macron, diaeresis and acute accent marks. Which code
  each one gets is not specified: any assignment within the downloaded
  codes prints the same page.

*observed* LOC-PRT-01, LOC-PRT-04; the full conversion by printing every
code `40`-`FE` once. A print waits while the printer is
not ready and goes out when it is ready. With no printer attached the
prompt stays on the status line. *observed* LOC-PRT-01 to LOC-PRT-03 (text
`HELLO` and spaces; the set-up bytes); no printer only by probing.
*hypothesis*: the set-up for other printer models and other settings; the
printer's resident code page being 437 although `ESC [ T` asks for 850.

**S-LOC-9** In the printer modes the printer address answers polls as a
station of its own: power-on status until Set Mode; then a poll answers
two frames with `10` in the second, and Read Device ID (`0C`) answers
`2C`. *observed* LOC-MODE-03. What else the printer session accepts (the
5250 printer protocol and the emulations of S-LOC-2) is not specified
(open questions).

### 5.5 Pointing device and test

**S-LOC-10** The 3487 has a port for a pointing device. Its behaviour is
not observable with the reference; nothing is specified (open questions).

**S-LOC-11** Offline Setup offers a workstation test. Its screen shows the
machine type 3487 (not 3477, compare S-ID-3), the serial number, the
firmware level, the keyboard's ID bits and samples of the character set
and of each attribute; Reset ends it. *observed* on the rendered screen
only.

## 6. Identification

A controller learns what is attached from the answers below. An
implementation that is to pass for a 3487 must give them exactly.

**S-ID-1** Model ID. Read Device ID to the model (`8C`) answers with one
byte, and the model data read (`88`) answers with 16 bytes: that byte,
`FF FF`, and 13 bytes `00`.

| Unit | Model ID |
| --- | --- |
| monochrome (3487 HG, the default variant) | `24` |
| colour (3487 HC) | `50` |

*observed* ID-MODEL-01, ID-MODEL-02, CMD-ID-03, CMD-ID-05. *hypothesis*:
the paper-white and amber monochrome units answer as the HG does.

**S-ID-2** Vital product data. `0B 80` followed by Activate Read answers
with 64 bytes. Reading them as EBCDIC, from byte 0:

| Bytes | Monochrome | Colour | Meaning |
| --- | --- | --- | --- |
| 0-3 | `F3 F4 F7 F7` | same | machine type, "3477" (see S-ID-3) |
| 4-6 | `C6 C5 F0` | `C6 C3 F0` | model, "FE0" or "FC0" |
| 7-22 | `00` | same | not used (*hypothesis*) |
| 23-29 | `F0 F0 F0 F0 F0 F0 F0` | same | the serial number from setup (all zeros in the baseline setup; *hypothesis* that it is the serial) |
| 30-31 | `00 00` | same | |
| 32-34 | `F0 F0 11` | same | not known |
| 35-41 | `F5 F4 C7 F0 F0 F1 F0` | same | the firmware level, "54G0010" |
| 42-49 | `00` | same | |
| 50-53 | `7A 1F 9F C4` | `FA 1F 9F C0` | not known; differ by model |
| 54-63 | `00` | same | |

The two units differ in bytes 5, 50, 53 only.
*observed* ID-VPD-01 (monochrome), ID-VPD-02 (colour), both with the
baseline setup. A different parameter is rejected (S-CMD-23, CMD-ID-06).

**S-ID-3** The station gives its machine type as 3477, not 3487, in the
vital product data. The model ID (S-ID-1) is the only answer that tells
the 3487 apart. *observed* ID-VPD-01, ID-VPD-02. Whether a setup option
changes this (for example a mode that makes the station pass for an
earlier model) is an open question.

**S-ID-4** The display (`0C` → `C2`) and indicators (`4C` → `80`)
answers do not depend on the unit, and the keyboard answer depends on the
keyboard (S-KBD-1). *observed* CMD-ID-01, CMD-ID-04 (monochrome), ID-HC-01
(colour).
