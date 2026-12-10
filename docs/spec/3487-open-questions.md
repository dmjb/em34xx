# 3487 station specification: open questions

What [3487-station.md](3487-station.md) could not settle, at firmware
level 54G0010. **Hardware** marks a question that only a real 3487 (or a
real controller on a real cable) can settle. The others could be settled
with more vectors or with the IBM documents.

## Link

- **Hardware.** The status bit 20 that alternates from one poll response to
  the next comes from em34xx's model of the link chip: the firmware's
  power-on test expects it to alternate, so the model makes it alternate. On
  a real 3487, does it alternate on every response, only on polls, or does
  it mean something else? The PAI's definition of that bit is needed.
- **Hardware.** How many polls a real 3487 answers busy after a load or a
  read. The emulated station is seldom busy for more than a poll or two,
  because the link model clears busy as soon as the firmware has taken the
  message; Read Data showed 3 to 6 busy polls.
- **Hardware.** Line timing: frame and turnaround times, and the longest
  gap between polls the station tolerates before it considers the
  controller gone.
- Right after power-on and Set Mode, the screen follows writes only some
  time later (writes made during the first second or so appear later
  together). Is that a refresh delay or an initialisation window? (Screen
  expectations allow 500 ms.)

## Device commands

- The PAI names of `06`/`16` (moving data), `0A` (read to end of row) and
  exception code `02`.
- What these accepted commands do: `03 04 09 0D 0F 14 19 1A 1D`, `29`,
  `45 49 51 5C`, device 3 (`63 66 68 69 6A 6B 6C 71 72 76 7A 7C 7D 7E`),
  and `89 92 98 9C A2 A8 A9 AC B8 BC C8 C9 CC D8 DC E8 E9 EC F8 FC`
  (§2.10 of the spec).
- `0D` loads the address counter with values unrelated to the buffer. Is
  that a search command whose result is not a buffer address, or a fault?
- An early scan recorded `0F`, `45`, `51`, `63` and `71`, followed by two
  or more operand bytes, as leaving the station busy with no end seen in
  100 polls. For `45` this did not repeat: CMD-45-01 sees `08` with the
  operands it uses. The others are not re-checked. Under what conditions
  does the busy state happen, and does a real 3487 recover?
- A Write Data and Load Cursor count that runs past both the end of the
  load and the end of the queue: with the 16-byte queue it is an invalid
  command (CMD-Q-03); with the 64-byte queue a count running one byte past
  the queue was accepted. The rule for the 64-byte queue is not settled.
- Bit 7 of a poll (`90`, `B0`, `D0`, `F0` are answered as polls).
- Set Mode `03` and `80` are accepted: what do they select?
- Reset (`02`) restarts the whole station in about 9 s of emulated time. Is
  the time the same on a real 3487 (it includes the power-on tests)? Resets
  to the other devices (`22`, `42`, `E2`) are invalid; `62` is End of
  Queue and `A2` is accepted. What does `A2` reset?

## Link (keystrokes and errors)

- **Hardware.** A keystroke that is not acknowledged is withdrawn (byte 2
  `00` at a new level) at the first poll 60-120 ms after it was shown. The
  withdrawal is the firmware's; the level change that comes with it is
  em34xx's link model, which changes the level for every byte the firmware
  posts. Does a real 3487 change the level for a posted `00`?
- **Hardware.** Line parity errors: what the station answers (the status bit
  40), what it does with the message that had the error, and whether a
  reset-LPE poll (`50`/`70`) is needed. The vectors cannot produce one.
- The response level right after Set Mode depends on what the station has
  posted since; the vectors only compare levels.

## Display

- The buffer has one row more than the screen (2000 cells for 24x80, 3696
  for 27x132). What is the extra row: the message line, or storage the
  station never shows?
- **Hardware.** The cursor's shape (block or underline) and blink, and the
  blink rate of blinking fields: the display model does not show them.
- Alarm (WCD bit `01`) and clicker (bit `02`): the reference board model
  makes no sound yet (sound for this family is being added separately), so
  the alarm's length and pitch and when the clicker clicks are not
  observed.
- The character set under other language setups (code pages other than
  037), and the glyphs on a colour unit.
- Colour: extended attributes, how a colour unit maps attributes to colours,
  and device 3 (`6x`/`7x`) commands, which probably write a second plane.
- Whether an attribute's look wraps from the last cell of the buffer to the
  first.

## Link (losing the controller)

- **Hardware.** The time without polls after which the station drops the
  controller lies between 2.4 and 2.7 s of emulated time. Real hardware
  should confirm it, and whether any message (not only a poll) restarts the
  timer.

## Keyboard

- With an Enhanced keyboard attached, the emulated station never came on
  line: the screen stayed dark. Is that the firmware (for example a power-on
  check that this keyboard model fails) or the keyboard model? Until that
  is settled, the Enhanced keyboard's ID and codes are not observed.
- Keyboard ID `04` for the Data Entry U.S. layout is not among the values
  the PAI documents (as cited in docs/keyboard.md).
- When exactly the `D7` that ends an upper-row function key's shift is
  sent (before the next key only, or also after a time).
- The typematic setting `2C` and whether a setup option changes it.
- A setting reported for an earlier model in docs/keyboard.md makes the
  station send set 3 codes for the 122-key keyboard. Is there a setup
  option for this on the 3487?
- The four-digit numbers that Alt+Reset and Alt+`67` put on the status
  line (§5).

## Identification

- The vital product data names machine type 3477 (models FE0, FC0) on
  both 3487 variants. Is that what a real 3487 sends, and does a setup
  option change it?
- VPD bytes 23-29: confirm that they are the serial number by setting a
  different one. Bytes 32-34 and 50-53: what they hold, and why 50-53
  differ between the monochrome and the colour unit.
- Model IDs of the paper-white and amber units, and of the 3488.

## Answers to the implementation's questions (Dec 2026), still open

- Move Data `16`: only `06` was probed out of range (CMD-MOVE-03 to -05).
- Position `39` (right Alt) latches Alt for good on the reference
  (KBD-RALT-01) because the station sets it make-only. Is that the real
  unit, or an effect of the keyboard model?
- What `45` does with one operand: nothing visible was seen.
- The keystroke queue (7 codes) was measured with keys 30 ms apart and
  the line silent. Is the limit the same when the controller polls without
  acknowledging?

## Local functions

- The printer session (S-LOC-9): the 5250 printer protocol it accepts, its
  status and IDs, and what the printer emulation setting (5256, 4214,
  3812 SCS) changes.
- Local print: the streams for the other printer models and print
  settings; why the station asks for code page 850 but prints in 437; what
  the two unused download records are for; the flag byte `80`.
- The calculator: its keys, its display on the status line, code 9061 seen
  while using it, and the decimal point setting.
- The pointing device: nothing observed.
- The rule line, cursor style and blink, auto dim's dark screen, alarm and
  clicker volume: not shown by the display or sound models.
- Settings with no effect seen: 132 column screen (disable), extended
  display (PS, ECB1, ECB2), program download ID, ASCII printer type.
- Other operator error codes and their meanings.
- Whether the sessions keep answering polls while Online Setup is shown,
  and what the controller sees when an offline setting is changed.
- Auto dim: with the default delay (10 minutes) the reference dims after
  about 362 s of emulated time, measured from Set Mode or from a key (LOC-DIM-02 to LOC-DIM-06). Is the board
  model's timer slow or fast, or does the firmware count differently? The
  other delays (5, 20) were not measured.
- The print prompt: what Print, and keys other than letters and Enter, do
  at the prompt.
- Whether losing the controller on one session of two leaves the other on
  line (S-LOC-3).

## Colour unit (Dec 2026)

- Whether the colour attribute table (S-DSP-12) is exactly the one IBM
  publishes for 5250 colour stations. It was observed on the reference
  only; no manual has been checked here.
- The shades of the seven colours, how reverse and blink look on the
  tube, and whether the separators of non-display cells are drawn
  (S-DSP-3, S-DSP-15): the display model draws them, the station only
  chooses them.
- The colours of the cursor and of the rule above the status line
  (S-DSP-14), and of the ruler of the Rule key in either colour setting.
- What extended display ECB3 (colour unit only) does.

## Text support (Dec 2026)

Asked for OfficeVision/400's editor in text mode. Nothing of 5250 text
support was observed on the reference:
- no command loads a text or extended buffer that the screen shows
  (§2.10), and extended display changes neither the commands accepted nor
  any identification answer;
- the display model shows only a character, an attribute and a colour per
  cell, so text attributes and text symbols (word underline, required and
  stop codes, carrier return, tab and indent symbols, displaying text
  codes) could not be looked for;
- no key is handled as a text function (S-KBD-4): Alt with a key sends
  `6F` and its code, or one of the exceptions listed there.

Open: whether the 3487 supports text at all; what the device-3 commands
(`6x`, `7x`) and the other accepted commands of §2.10 do; what extended
display PS, ECB1, ECB2 and ECB3 change; and what the controller makes of
`6F 51`.
