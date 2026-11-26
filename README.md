# Serial Experiments Lain — New 3DS Port

> **Status: Alpha** — This is an early alpha New Nintendo 3DS port/recompilation of the PlayStation 1 game *Serial Experiments Lain* (1998). Core gameplay, 3D Grid navigation, FMVs, audio logs, English subtitles, and saving are functional on real New 3DS hardware, but bugs, visual quirks, and performance rough edges may still occur.

**No copyrighted game assets or prebuilt binaries are included** in this repository—you must supply your own PS1 disc images and build the `.3dsx` / `.cia` yourself.

---

## Features

- **Native New 3DS Execution (804 MHz):** Runs the decompiled PS1 C codebase natively on ARM11 with `osSetSpeedupEnable(true)` enabled.
- **Hardware-Accelerated PICA200 Rendering (`citro3d`):** Emulates PS1 VRAM, 4/8/15-bit CLUT/direct textures, ordering table (LIFO OT) sorting, and 3D TMD rendering with GTE fixed-point/VFP math.
- **Software MDEC & NITR-BS Decoding:** Decodes PS1 `.STR` FMVs and idle Grid clips natively on 3DS.
- **44.1 kHz `ndsp` Audio:** Software mixer supporting PS1 SPU voices, `.SEQ` music/SFX, and streamed CD-XA audio (audio logs and FMVs) with read-ahead buffering.
- **English Patch Support (`LANG=en`):** Top-screen subtitle overlay supporting the `Lain English v0.3.7` subtitle table (`en_subs.bin`).
- **Seamless Disc Swapping:** Automatically switches between Disc 1 (Site A) and Disc 2 (Site B) via the System Menu `Change` option without needing physical disc swap prompts.
- **PS1-Matched Frame Pacing:**
  - Menus: **60 FPS**
  - Grid System Menu (`Load` / `About` / `Change` / `Save` / `Exit`): **30 FPS**
  - 3D Grid & Audio Logs: **12 FPS**
- **Bottom-Screen FPS Counter:** Toggleable with `L + R` — color-coded live FPS display (`green >= 50`, `yellow 30–49`, `red < 30`).
- **SD Card Memory Card Saves:** Saves and loads game data directly on the 3DS SD card.

---

## Required Disc Setup & SD Card Layout

Because no retail game data is distributed here, you must extract the disc files from your own **MODE2/2352** `.bin` dumps of *Serial Experiments Lain* (Disc 1 & Disc 2) using [tools/extract_3ds_assets.py](tools/extract_3ds_assets.py).

### 1. Place Your Disc Images
Create a `discs/` folder in the repository root and place your `.bin` images there:

- **Japanese edition (`--lang jp`):**
  - `discs/Serial Experiments Lain (Japan) (Disc 1).bin`
  - `discs/Serial Experiments Lain (Japan) (Disc 2).bin`
- **English patched edition (`--lang en`):**
  - `discs/Lain English v0.3.7 - Disc 1.bin`
  - `discs/Lain English v0.3.7 - Disc 2.bin`

*(Note: `extract_3ds_assets.py` verifies `SLPS_016.03` from Disc 1 against SHA-256 `33e8e8f8ae7eea1a94d392dc851f639090633bcfb037de164ac5c3a39ef02f95`.)*

### 2. Run the Disc Extraction Utility
Requires **Python 3.10+**:

```bash
# For the English v0.3.7 build (extracts build headers, disc1/disc2 files, and en_subs.bin):
python tools/extract_3ds_assets.py --lang en --extract-discs

# Or for the Japanese build:
python tools/extract_3ds_assets.py --lang jp --extract-discs
```

This outputs the extracted runtime files into `platform/3ds/assets/`:
- `platform/3ds/assets/disc1/`
- `platform/3ds/assets/disc2/`
- `platform/3ds/assets/en_subs.bin` *(when `--lang en` or `--extract-en-subs` is used)*

### 3. Copy Files to Your 3DS SD Card
Copy the extracted files onto your 3DS SD card using **either** of the supported locations:

```text
sdmc:/3ds/assets/disc1/...
sdmc:/3ds/assets/disc2/...
sdmc:/3ds/assets/en_subs.bin   (required for English subtitles)
```
*Alternative path:*
```text
sdmc:/lain/disc1/...
sdmc:/lain/disc2/...
sdmc:/lain/en_subs.bin
```

Save files are automatically stored at:
```text
sdmc:/lain/<save_name>.sav
```

---

## Building from Source (`.3dsx` and `.cia`)

### Prerequisites
- [devkitPro](https://devkitpro.org/) with `devkitARM`, `libctru`, `citro3d`, `picasso`, `bin2s`, and `3dsxtool`
- Python 3.10+
- For `.cia` packaging only: `Pillow` (`pip install pillow`), `bannertool`, and `makerom` (either on `PATH`, in `$DEVKITPRO/tools/bin`, or pointed to via `BANNERTOOL` / `MAKEROM` environment variables)

### Build Steps

1. **Generate build-time data from your disc images** (creates `platform/3ds/generated/`):
   ```bash
   python tools/extract_3ds_assets.py --lang en --extract-discs
   ```
   *(If you only need to generate `platform/3ds/generated/` for compilation and already have the disc files on your SD card, omit `--extract-discs`.)*

2. **Compile the `.elf` and `.3dsx`:**
   ```bash
   # English build:
   make -C platform/3ds LANG=en -j4

   # Japanese build:
   make -C platform/3ds LANG=jp -j4
   ```
   Outputs:
   - `build-3ds/lain.elf`
   - `build-3ds/lain.3dsx`

3. **Package the `.cia`** *(optional)*:
   ```bash
   python tools/make_cia.py
   ```
   Output:
   - `build-3ds/lain.cia`

---

## Credits

- **PS1 Decompilation:** [virtualonno/lain](https://github.com/virtualonno/lain) and its contributors for the matching PlayStation 1 decompilation of *Serial Experiments Lain*.
- **English Translation Patch (`Lain English v0.3.7`):** [@abyss](https://x.com/abyss) ([u/viiwestwood](https://www.reddit.com/user/viiwestwood/))
- **New 3DS Port & PAL Layer:** [CheeserLPC](https://github.com/CheeserLPC)

---

## Licenses

- **Original Game:** *Serial Experiments Lain* © 1998 Pioneer LDC. No original game assets or binaries are included.
- **Upstream PS1 Decompilation (`src/`, `include/`, `config/`):** Dual-licensed under the **Viral Public License** ([LICENSE-VPL](LICENSE-VPL)) and **Source Seppuku License** ([LICENSE-SSL](LICENSE-SSL)).
- **New 3DS Port Layer & Build Tooling (`platform/3ds/`, `tools/`):** Licensed under the **MIT License** ([LICENSE](LICENSE)) by CheeserLPC.
