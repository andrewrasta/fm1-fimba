<!-- Ported to the M-Vave SMK-37 by andrii.tsyhanok (ra5ta). -->
# FiMba-1 on the M-Vave SMK-37

FiMba-1 also builds for the **M-Vave SMK-37** family (**SMK-37 Pro**, **SMK-37 Elite**, **MKE-P37**, and **Starrykey 37 Play** — the 37-key keyboards with 16 RGB pads, 4 faders, and pitch/mod wheels, which share the FM-1's AC791N chip and 240×240 screen). Everything in [README.md](README.md) applies; this page documents how the controls map to the SMK-37's panel and how to build or install the SMK-37 packages.

Ported to the M-Vave SMK-37 by andrii.tsyhanok (ra5ta).

## Controls

### Knobs (K1–K8)

The eight encoders match the FM-1's two rows of four:

| SMK-37 | FM-1 | What it does |
| --- | --- | --- |
| **K1** | MASTER | Output volume (virtual pot, starts at the FM-1's middle position) |
| **K2** | SELECT | Material (**Steel**, **Brass**, **Bronze**, **Aluminium**, **Bamboo**, **Glass**) |
| **K3** | ALGORITHM | Scale |
| **K4** | PRESETS | Key in the **Tine** / **Mirror** layouts; Transpose in the **Keyboard** layout |
| **K5 – K8** | KNOB 1 – 4 | The four parameters at the bottom of the screen (shown as **K5–K8** in hardware calibration) |

### Buttons

Each of the 14 FM-1 buttons is mapped to the SMK-37 button with the closest printed meaning:

| You want (FM-1) | Press on the SMK-37 | Pages / Action |
| --- | --- | --- |
| **HOME** | **PATCH** (or **KNOB BANK**) | **Tine** → **Character** |
| **ENV** | **CHORD** | **Body** |
| **FX** | **FX** | **Space** → **Color** |
| **LFO** | **NOTE REPEAT** | **Grain** → **Spread** |
| **SEL** | **SCALE** | **Keys** → **Play** |
| **SEQ** | **SEQ** | **Pattern** |
| **GLO** | **GLOBE** | **Setup** |
| **EDIT** | **PARA** | Step through every page in turn |
| **ARP** | **ARP** | Tap: mbira pattern on/off; hold (0.5 s): **Pattern** page |
| **PLAY** | **SEQ PLAY** | Freeze / unfreeze the grain cloud |
| **REC** | **SEQ REC** | Palm mute (damps every tine at once) |
| **SAVE** | **BT** | Save now; hold (1.5 s) to ask to reset sound settings to defaults |
| **OCT−** / **OCT+** | **OCTAVE−** / **OCTAVE+** | Octave down / up (−2 to +2); hold both 5 s for update mode |

The remaining four SMK-37 buttons:

- **KNOB BANK**: acts as a second **HOME** (**PATCH**) button.
- **`<`** and **`>`**: step backward / forward through all 11 pages.
- **FADER BANK**: cycles the four faders across 4 parameter banks with soft takeover (lit on Banks B–D).

If you prefer a different button or knob layout, hold **OCTAVE−** and **OCTAVE+** while turning the keyboard on to run **HARDWARE CALIBRATION**: the screen asks you to press each of the 14 buttons and turn each of the 7 encoders (**K1** stays MASTER).

### Keys and pads

- **Middle 27 keys (F3 to G5):** identical to the FM-1's 27 keys, with full velocity sensitivity (`1..127`) using the factory keybed velocity calibration stored at `0xC1000` (`trimdat`).
- **Outer 10 keys (C3 to E3 and G♯5 to C6):** extend the range downward and upward with velocity:
  - In **Tine** and **Mirror** layouts, **C3–E3** play the 5 scale degrees below the tonic (`−5..−1`, panned left) and **G♯5–C6** play the 5 scale degrees above the 16 white tines (`16..20`, panned right).
  - In **Keyboard** layout, they extend the chromatic keyboard down to C3 and up to C6.
  - When a **Pattern** is running, holding outer keys feeds notes into the pattern's chord pool just like the main keys.
- **16 velocity-sensitive RGB pads:** play the 16 white-key tines with velocity sensitivity (`1..127`).
  - In **Tine** and **Mirror** layouts, **pads 1–8 (top row)** are white keys 1–8 and **pads 9–16 (bottom row)** are white keys 9–16 (reading order).
  - In **Keyboard** layout, the low row is at the bottom (**pads 9–16** = white keys 1–8, **pads 1–8** = white keys 9–16).
  - **RGB pad LEDs** are tinted with the current tine **Material** colour, glow warm amber while a tine rings, and highlight the center tonic tine in cyan.

### Faders

The four faders control parameters with **soft takeover** (a fader only takes over a parameter once it passes through or starts near the parameter's current value, preventing jumps on boot, bank switches, or page switches). Press **FADER BANK** to cycle through the four banks:

| Bank | Fader 1 | Fader 2 | Fader 3 | Fader 4 |
| --- | --- | --- | --- | --- |
| **Bank A** (`A TINE & BODY`) | **Hardness** | **Decay** | **Tone** | **Wah** |
| **Bank B** (`B PAGE K5-8`) | Page **KNOB 1** | Page **KNOB 2** | Page **KNOB 3** | Page **KNOB 4** |
| **Bank C** (`C REVERB/GRAIN`) | **Reverb** | **Size** | **Grains** | **Spray** |
| **Bank D** (`D DELAY/SPACE`) | **Delay** | **Feedback** | **Width** | **Worn** |

### Pitch and mod wheels

Both wheels self-calibrate their resting centre / minimum and range after power-on:

- **Pitch wheel:** bends all ringing tines by **±2 semitones** (`km_bend`) and sends MIDI Pitch Bend when **MIDI out** is enabled.
- **Mod wheel:** covers the sound hole for kalimba **wah** (`km_hole(HOLE_MIDI, cc1)`) and sends MIDI **CC 1** when **MIDI out** is enabled.

## Building and installing

Build all three SMK-37 model variants (`pro`, `elite`, `mke`):

```sh
./build.sh smk37 all
```

Or build a single variant:

```sh
BOARD=smk37 ./build.sh                # -> build/fimba-smk37.fwsc       (SMK-37 Pro / Starrykey 37 Play)
BOARD=smk37 MODEL=elite ./build.sh    # -> build/fimba-smk37-elite.fwsc (SMK-37 Elite)
BOARD=smk37 MODEL=mke ./build.sh      # -> build/fimba-smk37-mke.fwsc   (MKE-P37)
```

Install over USB-MIDI with:

```sh
python3 tools/fm1_install.py build/fimba-smk37.fwsc
```

Or open the web emulator/installer page in Chrome or Edge and choose the `.fwsc` file for your unit.

### What the SMK-37 build never touches in flash

The SMK-37 keeps factory data in the upper part of its 1 MiB flash: Bluetooth pairing (`0xC0000`), the factory key and pad velocity calibration (`0xC1000`, `trimdat`), stock resources (`0xF4000–0xFDFFF`), and the MAC / chip key (`0xFF000`). Both the flash map (`firmware/hal/fm1_flash_map.h`, checked at compile time and by `tests/smk_flash_test.c`) and the RAM flash driver refuse any erase or write in those ranges and in the bootloader head (`0x0000–0x3FFF`).

FiMba-1 tags its store at `0xAF000` with family `"FIMBA"` (`FELUCCA_DATA_FAMILY="FIMBA"`, `FELUCCA_DATA_UNTAGGED_OK=0`). On first boot after switching from stock firmware or another port, the store sectors (`0x9D000–0xAEFFF`) are cleared automatically so FiMba-1 never parses foreign data.
