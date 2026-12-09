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
model of the 3487 logic board (docs/bringup-3486.md). An observed fact is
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

Controller steps:

| Step | What the controller does |
| --- | --- |
| `start power [A]` | power the station on (with the saved setup, station address `A`, default 0) and poll every 500 ms until it answers. The answer is the last response. |
| `start online [A]` | `start power`, then send Set Mode `13 00` and settle |
| `send B...` | send one message. Each word is a data byte; the first frame carries the station address, the last one address 7. A word `DD/A` sets the address explicitly. |
| `poll [noack] [rlpe]` | send a poll: `30` (acknowledge), `10` with `noack`, `+40` with `rlpe` |
| `settle [N] [noack]` | poll until busy is clear, at most N polls (default 100), 1 ms apart |
| `read B...` | `send B...`, settle, then send Activate Read `00`; the station's answer is the last response |
| `wait MS` | let MS milliseconds pass, polling every 25 ms without acknowledging |
| `quiet MS` | let MS milliseconds pass with the line silent |
| `await [S]` | poll every 500 ms until the station answers (at most S seconds, default 120) |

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

A pattern is `XX` (that byte), `XX/MM` (the byte under mask MM equals XX
under MM) or `..` (any byte). Screen expectations hold if they are met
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
- it drops every other message;
- Write Control Data does not reset this exception;
- Set Mode (S-CMD-19) ends this state, and the status is then `00`;
- the buffer is all `00` and AC, RC and CR are 0;
- a later Set Mode changes neither the buffer nor the counters.

*observed* LINK-PWR-01 to LINK-PWR-04, CMD-RD-02; *documented* for the
power-on exception: PAI 2.4.3, p.75, as cited in docs/twinax-bridge.md.

### 1.4 The status byte

**S-LINK-4** Status bit 20 has the opposite value in each poll response from
the one before (link model). *observed* LINK-STAT-01. The other bits:
- busy (S-LINK-5);
- line parity error: not observed, see the open questions;
- the exception (S-CMD-21);
- the response level (S-LINK-6).

**S-LINK-5** The station answers busy while it is preparing a long read. A
controller must settle before an Activate. *observed* LINK-BUSY-01 (link
model for the number of busy polls).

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

### 1.6 Line errors

Line parity errors could not be produced from the controller side in this
work (the reference's line interface carries no parity). What the 3487 does
with one is an open question.

## 2. Device commands

### 2.1 Loads and the command queue

**S-CMD-1** A load is executed command by command, in order. A command's
operands must be in the same message: a message ends any command left
incomplete, and the next message starts a new load (its first byte is read
as a command). *observed* CMD-LOAD-01, CMD-LOAD-02.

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
exception `02` is latched. *observed* CMD-RD-01, CMD-RD-02.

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

*observed* CMD-MOVE-01, CMD-MOVE-02. *hypothesis*: their PAI names.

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
| `8C` (model) | `24` on a monochrome unit | *observed* CMD-ID-03; colour §6 |
| `88` (model data) | 16 bytes: the model ID, `FF FF`, then 13 bytes `00` | *observed* CMD-ID-05 |
| `0B 80` (Read Info) | the vital product data (§6) | |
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

## 3. Display

(Not yet written.)

## 4. Keyboard

(Not yet written.)

## 5. Local functions

(Not yet written.)

## 6. Identification

(Not yet written.)
