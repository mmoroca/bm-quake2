# bm-quake2 — Bare-Metal Quake II for Raspberry Pi 4, Pi 400 & Pi 5

*Read this in [Español](README.es.md).*

**bm-quake2** is a bare-metal port of **Yamagi Quake II (v8.70)** for 64-bit Raspberry Pi 4 / Pi 400 (`BCM2711`, `V3D 4.2`) and Raspberry Pi 5 (`BCM2712`, `V3D 7.1`). It boots directly from the SD card straight into hardware-accelerated OpenGL ES 3.1 gameplay — **no Linux kernel, no operating system, no window manager, and no desktop environment**.

It is built on top of [**circle-v3d**](https://github.com/mmoroca/circle-v3d) ([Circle](https://github.com/rsta2/circle) 51.1.1 + statically linked Mesa 27 Gallium V3D OpenGL ES 3.1 / EGL 1.5 zero-copy) and unmodified upstream [**Yamagi Quake II**](https://github.com/yquake2/yquake2) (`QUAKE2_8_70`).

> **Quick Try (Shareware Demo SD Image):** Pre-built GitHub Release `.img.zip` images include the official **Quake II v3.14 Shareware Demo** (`baseq2/pak0.pak`, `baseq2/players/`, and id Software's verbatim `QUAKE2_DEMO_LICENSE.txt` / `baseq2/license.txt`, redistributed free of charge under Section 3 of the Demo License Agreement) so you can flash and play immediately. Full retail game assets are **not** included — to play the full game, replace `baseq2/pak0.pak` and copy `pak1.pak`, `pak2.pak`, `players/`, and optional `music/trackXX.ogg` from your legal copy of Quake II.

---

## Status & Verified Hardware Results

| Subsystem | Raspberry Pi 4 / Pi 400 (`V3D 4.2`) | Raspberry Pi 5 (`V3D 7.1`) |
|---|---|---|
| Bare-metal OpenGL ES 3.1 (`ref_gles3`) + EGL 1.5 zero-copy | Verified on Pi 400 | Build-verified (not yet hardware-tested) |
| Runtime resolution switching (`r_mode`, `vid_restart`) | Verified (`1280x720`, `1920x1080`, etc.) | Fixed to firmware boot mode (Pi 5 firmware ignores runtime resize) |
| Anisotropic filtering, VSync toggle (`F11`), Perf HUD (`F12`) | Verified on Pi 400 | Build-verified |
| USB keyboard, USB mouse (wheel + buttons), USB gamepad (hot-plug) | Verified on Pi 400 | Build-verified |
| Hardware DMA audio (`HDMI0` / `HDMI1` / 3.5 mm PWM) + OGG music | Verified on Pi 400 (`48 kHz`) | Build-verified (`HDMI0` / `HDMI1`) |
| SD card persistence (`config.cfg`, savegames, demos, `bm-quake2.log`) | Verified on Pi 400 | Build-verified |
| Multiplayer UDP LAN over Ethernet & Wi-Fi (`BCM43455/43456`) | Verified on Pi 400 (3-player LAN match: Pi 400 + macOS + Linux) | Build-verified |
| Clean SD sync + power-off (`Quit` / `F10`) & safe reboot (`Ctrl+Alt+Del`) | Verified on Pi 400 | Build-verified (`poweroff()` / `reboot()`) |

### Real Hardware Measurements (Raspberry Pi 400 — BCM2711 1800 MHz, V3D 500 MHz)

| Resolution | VSync (`F11`) | Measured FPS | Frame Time / Breakdown | Notes |
|---|---|---:|---|---|
| **1280 × 720** | **ON** | **60.0 FPS** (`min 60.0`) | `16.67 ms` (`CPU ~1.5–3.0 ms`, `GPU ~7.7–8.0 ms`, `Load ~54–65 %`) | Recommended default for Pi 4 / Pi 400 |
| **1280 × 720** | **OFF (UNCAPPED)** | **~80 FPS** | Brief drops only on new BSP/model loads | Smooth gameplay |
| **1920 × 1080** | **ON** | **30.0 FPS** | Half-refresh VSync lock | Full native 1080p |
| **1920 × 1080** | **OFF (UNCAPPED)** | **~40 FPS** | GPU fill-rate bound at 1080p | Playable |
| **Wi-Fi Multiplayer** (`1280 × 720`) | **ON** | **60.0 FPS** | `Ping 16–24 ms`, `RAM 2616 MiB` steady | 3-player match (Pi 400 host + macOS + CachyOS Linux), 17+ min continuous uptime, zero panics |

---

## Architecture

Everything links into a **single AArch64 bare-metal kernel image** (`kernel8-rpi4.img` for Pi 4/400/CM4, `kernel_2712.img` for Pi 5/500/CM5):

```text
+-------------------------------------------------------------------------+
|                 Yamagi Quake II v8.70 (unmodified upstream)             |
|  client + server + common   |  baseq2 game module  |  ref_gles3 (GLES3) |
|                             | (isolated reloc .o)  | (isolated reloc .o)|
+-----------------------------+----------------------+--------------------+
|              bm-quake2 Bare-Metal Glue Layer (src/, ~6.2 kLOC)          |
|  q2_vid_circle   q2_gl3_circle   q2_input_circle   q2_sound_circle      |
|  q2_net_circle   q2_fatfs_posix  q2_sys_circle     kernel / main        |
+-------------------------------------------------------------------------+
|               circle-v3d (EGL 1.5 + Mesa 27 Gallium V3D GLES 3.1)       |
+-------------------------------------------------------------------------+
|     Circle 51.1.1 (USB, HDMI/PWM DMA, EMMC+FatFs, Ethernet, BCM4343)    |
+-------------------------------------------------------------------------+
|            Raspberry Pi 4 / 400 (V3D 4.2) & Pi 5 (V3D 7.1) HW           |
+-------------------------------------------------------------------------+
```

### Key Design Decisions

1. **Static Symbol Isolation (`ld -r --keep-global-symbol`)**:
   Upstream Yamagi Quake II builds `game.so` and `ref_gles3.so` as separate dynamic libraries that share internal symbol names (`shared.c`, `Com_Printf`, `Sys_Milliseconds`, etc.). Because bare metal has no `dlopen()`, the [Makefile](Makefile) performs partial linking (`ld -r`) + `objcopy --keep-global-symbol=GetGameAPI` for `build/q2_game_reloc.o` and `--keep-global-symbol=GetRefAPI` for `build/q2_ref_gles3_reloc.o`, keeping both modules cleanly isolated inside one static kernel image without patching a single line of upstream `yquake2`.
2. **Zero-Copy V3D Rendering**:
   `ref_gles3` renders through Mesa 27's Gallium V3D driver directly into the active HVS framebuffer scanout pages via `circle-v3d`'s EGL 1.5 zero-copy WSI (`eglCircleBeginOverlay` / `eglCircleEndOverlay` / `eglSwapBuffers`).
3. **Memory Map & Heap Architecture (`80 MiB` Kernel + `HEAP_LOW` DMA Safety + `HEAP_ANY` Hunks)**:
   - Static BSS of Yamagi Quake II (~48 MiB) plus statically linked Mesa (~13 MiB) places `_end` at ~62 MiB, so `configure` sets `KERNEL_MAX_SIZE=0x5000000` (80 MiB) in `Config2.mk` and `make check-end` verifies on every build that `_end` stays safely below the actual stack and `MEM_KERNEL_END`.
   - Circle's `malloc()` **stays in `HEAP_LOW` (`< 1 GiB`)** because Circle's BCM4343 Wi-Fi driver (`addon/wlan/emmc.c` and `sdmalloc` in `ether4330.c`) passes `malloc()` buffers to 30-bit `DMA_CHANNEL_NORMAL`.
   - `configure` extends Circle's `HEAP_BLOCK_BUCKET_SIZES` to **15 buckets up to 64 MiB** (`0x40`..`0x4000000`) so freed multi-megabyte buffers are recycled instead of discarded by Circle's default 512 KiB cap.
   - `Hunk_Begin()` / `Hunk_Free()` in [src/q2_sys_circle.cpp](src/q2_sys_circle.cpp) allocate Quake II's multi-megabyte CPU BSP/model hunks explicitly from `HEAP_ANY` (2.6+ GiB `HEAP_HIGH`), keeping `HEAP_LOW` spacious for DMA drivers.
4. **Cooperative Wi-Fi Yield Pumping**:
   Circle's Plan 9 Wi-Fi compatibility layer (`addon/wlan/p9proc.cpp`) calls `CScheduler::Get()->Yield()` inside every `qlock()`/`qunlock()`, requiring ~18+ yield round-trips per SDIO/SDPCM RX/TX transaction. `CKernel::PollNetBudget()` and [src/q2_net_circle.cpp](src/q2_net_circle.cpp) perform bounded cooperative draining (up to 24 yields / 500–600 µs on Wi-Fi, 2 yields / 200 µs on Ethernet) on receive and immediate TX flush after `SendTo()`, preventing SDPCM TX window stalls under 60 Hz multiplayer traffic.
5. **Single-Threaded Safe FatFs & Audio**:
   - [src/q2_fatfs_posix.cpp](src/q2_fatfs_posix.cpp) provides a POSIX file/directory layer (`fopen`, `open`, `stat`, `mkdir`, `opendir`, `rename`, `remove`) over Circle's FatFs (`SD:`), with case-insensitive fallback for DOS/Windows asset filenames and `Q2FatFs_SyncAll()` on `vid_restart`, reboot, and power-off.
   - [src/q2_sound_circle.cpp](src/q2_sound_circle.cpp) implements a minimal SDL2 audio shim (`src/sdl_audio_shim/SDL2/SDL.h`) driving Circle's hardware DMA `CHDMISoundBaseDevice` / `CPWMSoundBaseDevice` (`48 kHz`, 120 ms queue) with a spinlock-guarded mixer so DMA `NeedData` IRQs never race with Quake II's sound mixer.

---

## Repository Layout

```text
bm-quake2/
├── configure                       # Configures circle-v3d + Circle Config2.mk (80 MiB kernel, 64 MiB buckets)
├── Makefile                        # Builds Circle/V3D libs, isolated Q2 modules, kernel8-rpi4.img / kernel_2712.img
├── LICENSE                         # GPL-3.0
├── README.md / README.es.md        # Complete documentation (English & Spanish)
├── sd/
│   ├── net.conf.example            # Optional SD:/net.conf template (Ethernet / Wi-Fi / static IP)
│   └── wpa_supplicant.conf.example # Optional SD:/wpa_supplicant.conf template (Wi-Fi credentials)
├── scripts/
│   ├── make-sd-image.sh            # Rootless bootable MBR+FAT32 SD card image generator (Pi 4 + Pi 5)
│   └── update-sd.sh                # Direct kernel / firmware / Wi-Fi blob updater for a mounted SD card
├── src/                            # ~6,226 lines of bare-metal C/C++ Circle glue (0 warnings)
│   ├── main.cpp                    # Entry point (CKernel lifecycle: Halt / Reboot)
│   ├── kernel.h / kernel.cpp       # Boot sequence, loading splash, EMMC/FatFs, USB, Wi-Fi/Eth, V3D, shutdown
│   ├── q2_circle_bridge.h          # C/C++ bridge between CKernel and Quake II backends
│   ├── q2_sys_circle.cpp           # Sys_*, Hunk_* (HEAP_ANY), FatFs globbing, static module loader
│   ├── q2_fatfs_posix.cpp          # POSIX stdio/fd/dir/stat wrapper over FatFs SD:
│   ├── q2_vid_circle.cpp           # EGL 1.5 zero-copy windowing, runtime FB resize, Perf HUD overlay
│   ├── q2_gl3_circle.c             # GLimp / ref_gles3 context & VSync bridge
│   ├── q2_input_circle.cpp         # USB keyboard (hot-plug, LEDs, lockless SPSC queue), mouse, gamepad
│   ├── q2_sound_circle.cpp         # SDL2 audio shim over Circle HDMI / PWM DMA + OGG playback
│   ├── q2_net_circle.cpp           # Quake II UDP/loopback stack over Circle CSocket + DNS + netinfo
│   └── sdl_audio_shim/SDL2/SDL.h   # Minimal SDL2 audio header for upstream yquake2 sound/sdl.c
└── third_party/
    ├── circle-v3d/                 # Submodule: Circle 51.1.1 + Mesa 27 Gallium V3D + EGL 1.5
    └── yquake2/                    # Submodule: Unmodified Yamagi Quake II v8.70 (QUAKE2_8_70)
```

---

## SD Card Layout

Format the SD card as **MBR + FAT32** (or flash an image created by `scripts/make-sd-image.sh`). Both Raspberry Pi 4/400 and Raspberry Pi 5 share the exact same SD card — `config.txt` selects the right kernel automatically:

```text
SD:/
├── start4.elf, fixup4.dat, armstub8-rpi4.bin, *.dtb, overlays/bcm2712d0.dtbo
├── config.txt                      # Multi-board AArch64 boot config (Pi 4/400/CM4 + Pi 5/500/CM5)
├── cmdline.txt                     # Kernel options (e.g. loglevel=4, optional sounddev=sndpwm / keymap=ES)
├── kernel8-rpi4.img                # Raspberry Pi 4 / Pi 400 / CM4 kernel
├── kernel_2712.img                 # Raspberry Pi 5 / Pi 500 / CM5 kernel
├── baseq2/
│   ├── pak0.pak                    # REQUIRED: Quake II retail or shareware demo pak0.pak
│   ├── pak1.pak, pak2.pak          # Optional: official retail point-release paks
│   ├── players/                    # REQUIRED for multiplayer player models (male/, female/, cyborg/, crakhor/)
│   ├── music/                      # Optional: OGG soundtrack (track02.ogg .. track21.ogg)
│   ├── config.cfg                  # Auto-created & persisted on video/control/setting changes
│   └── save/                       # Auto-created savegames
├── firmware/                       # Optional (Wi-Fi only): Broadcom brcmfmac43455-* / brcmfmac43456-* blobs
├── wpa_supplicant.conf             # Optional (Wi-Fi only): SSID & PSK (see sd/wpa_supplicant.conf.example)
├── net.conf                        # Optional: force mode / static IP / hostname (see sd/net.conf.example)
└── bm-quake2.log                   # Auto-created boot & fatal diagnostic log
```

> **Important for multiplayer (`baseq2/players/`):** Retail Quake II stores player models (`players/male/tris.md2`, `players/female/`, etc.) as **loose files outside `pak0.pak`**. If `SD:/baseq2/players/` is missing, remote players render as grey octahedra (`GL3_DrawNullModel`). Copy the entire `baseq2/players/` directory from your PC Quake II installation onto `SD:/baseq2/players/`.

---

## Networking & Multiplayer Guide

### 1. Ethernet (Zero Configuration)
Plug an Ethernet cable into the Raspberry Pi. If `SD:/wpa_supplicant.conf` is absent (or `SD:/net.conf` sets `mode = ethernet`), `bm-quake2` brings up Ethernet via DHCP automatically and displays `ETH <IP>` in the HUD (`F12`).

### 2. Wi-Fi (BCM43455 / BCM43456)
1. Copy the Raspberry Pi Broadcom Wi-Fi firmware blobs (`brcmfmac43455-sdio.*` for Pi 4/400, `brcmfmac43456-sdio.*` for Pi 400/5 depending on revision — e.g. from Raspberry Pi OS `/lib/firmware/brcm/` or `firmware-nonfree`) into **`SD:/firmware/`** (or pass `--wifi-firmware /path/to/brcm` to `scripts/update-sd.sh` / `scripts/make-sd-image.sh`).
2. Copy [sd/wpa_supplicant.conf.example](sd/wpa_supplicant.conf.example) to **`SD:/wpa_supplicant.conf`** and fill in your `country`, `ssid`, and `psk`.
3. Boot the Pi. Wi-Fi associates non-blockingly in the background and shows `WiFi <IP>` in the HUD once DHCP completes.

### 3. Optional Static IP & Interface Override (`SD:/net.conf`)
Copy [sd/net.conf.example](sd/net.conf.example) to `SD:/net.conf`. Supported keys (case-insensitive, `#` or `;` comments):

| Key | Values | Default |
|---|---|---|
| `mode` | `auto` \| `wifi` (`wlan`) \| `ethernet` (`eth`) \| `off` (`none`) | `auto` (Wi-Fi if `wpa_supplicant.conf` exists, else Ethernet) |
| `hostname` | Up to 31 characters | `bm-quake2` |
| `ip` | Static IPv4 address (enables static mode instead of DHCP) | *(DHCP)* |
| `netmask` (or `mask`) | IPv4 netmask | `255.255.255.0` |
| `gateway` (or `gw`) | Optional IPv4 default gateway | *(none)* |
| `dns` | Optional IPv4 DNS server | *(none)* |

### 4. Hosting & Joining LAN Games
- **Inspect network state in-game:** open the Quake II console (key left of `1`) and run `netinfo` to print active interface (`Wi-Fi` / `Ethernet`), IP, netmask, gateway, DNS, and UDP ports (`server=27910`).
- **Host a game on the Pi:** *Multiplayer → Start Network Server* (pick map, rules, max players) → *Begin*.
- **Join from macOS / Windows / Linux Yamagi Quake II:**
  - *Multiplayer → Join Network Server* discovers the Pi server automatically via UDP broadcast on port `27910` (verified on macOS).
  - You can also add the Pi's IP to *Join Network Server → Address Book* (which queries servers via unicast) or connect directly from the console with `connect <PI_IP>` (e.g. `connect 192.168.5.66`).
  - **Linux firewall note (`ufw` / `firewalld`):** When Yamagi Quake II probes LAN servers via broadcast (`255.255.255.255:27910`), Linux `conntrack` does not match the server's unicast reply (`<PI_IP>:27910`) as `ESTABLISHED`, so an active firewall drops it silently. Either add the Pi's IP to the in-game **Address Book**, or allow LAN Quake II replies in `ufw`:
    ```bash
    sudo ufw allow proto udp from 192.168.5.0/24 port 27910
    ```
    *(Replace `192.168.5.0/24` with your LAN subnet.)*

---

## Controls, Audio & Performance HUD

### Keyboard Shortcuts & Special Keys

| Key | Action |
|---|---|
| Key left of `1` (`~` / `` ` `` / `º`) | Toggle Quake II console |
| **`F11`** | Toggle VSync (`r_vsync` `0`/`1`, persisted to `config.cfg`) |
| **`F12`** | Toggle `circle-v3d` performance & telemetry HUD |
| **`F10`** / Menu **Quit** | Flush & unmount SD card cleanly, then power off the Raspberry Pi |
| **`Ctrl + Alt + Del`** | Save `config.cfg`, flush & unmount SD card cleanly, then reboot |

- Up to **2 USB keyboards** and **2 USB mice** (buttons + scroll wheel) are supported with hot-plug and synchronized Caps/Num/Scroll Lock LEDs.
- Default keyboard layout is standard US QWERTY (matching Quake II conventions). Adding `keymap=ES` to `SD:/cmdline.txt` enables Spanish console/chat character mapping if desired.

### USB Gamepad (Out-of-the-Box FPS Bindings)

Supports known controllers (Xbox, PlayStation, Switch, 8BitDo) and generic HID gamepads on `upad1` with hot-plug. If no gamepad bindings exist yet in `config.cfg`, `bm-quake2` installs ready-to-play FPS defaults (editable in-game and persisted to `config.cfg`):

| Input | Default Action |
|---|---|
| Left Stick | Move / Strafe (also navigates menus) |
| Right Stick | Look / Aim (`joy_sensitivity`, `joy_yawspeed`, `joy_pitchspeed`) |
| `RT` (Right Trigger) | Fire (`+attack`) |
| `A` / South or `LT` (Left Trigger) | Jump / Swim Up (`+moveup`) |
| `B` / East or `RS` (Right Stick Click) | Crouch / Swim Down (`+movedown`) |
| `RB` / `D-Pad Up` | Next weapon (`weapnext`) |
| `LB` / `D-Pad Down` | Previous weapon (`weapprev`) |
| `X` / West | Use inventory item (`invuse`) |
| `Y` / North | Toggle inventory (`inven`) |
| `D-Pad Left` / `Right` | Previous / Next inventory item (`invprev` / `invnext`) |
| `Back` / Select | Scoreboard / Help (`cmd help`) |

### Audio (`cmdline.txt` Options)

Audio runs at `48 kHz` stereo via Circle hardware DMA (120 ms queue) and supports both sound effects and `baseq2/music/trackXX.ogg` background music:

| Output | `SD:/cmdline.txt` Setting | Supported Boards |
|---|---|---|
| **HDMI 0** *(default)* | *(none required)* | Pi 4, Pi 400, Pi 5 |
| **HDMI 1** | `soundopt=1` | Pi 4, Pi 400, Pi 5 |
| **3.5 mm Analog Jack (PWM)** | `sounddev=sndpwm` | Pi 4B (`RASPPI <= 4`) |

### Reading the Performance HUD (`F12`)

```text
bm-quake2 (GLES3) | 1280x720 | VSync | WiFi 192.168.5.66
FPS 60.0 (min 60.0) | Frame 16.67 ms (CPU 2.95 ms, GPU 7.98 ms) | Load 65%
ARM 1800 MHz | V3D 500 MHz | SoC 38.4C | RAM 2616 MiB | Faults 0 | P: 0.6 G3: 1.4 2D: 0.5 HD: 0.7 | B: 0.2 R: 7.8 | F11=VSync F12=HUD
```

- **Line 1:** Renderer, active resolution, VSync state (`VSync` / `UNCAPPED`), and live network interface + IP (`WiFi ...` / `ETH ...`).
- **Line 2:** Rolling average FPS and worst-frame `min` FPS; total frame period split into CPU submit time and GPU wait time; combined `Load %` + bar graph.
- **Line 3:** Measured ARM and V3D clocks, SoC temperature, free `HEAP_ANY` RAM (`MiB`), V3D MMU fault counter (must stay `0`), plus per-stage timing in ms:
  - `P`: Pre-render frame logic (input, physics, client/server, audio, net).
  - `G3`: 3D world & entity GLES3 draw submission (`R_RenderFrame`).
  - `2D`: 2D HUD, console & menu draw calls.
  - `HD`: Performance HUD overlay draw time.
  - `B` / `R`: V3D hardware **B**inner (`BCL`) and **R**enderer (`RCL`) execution times.

---

## Building from Source (Linux `x86_64` Host)

### 1. Prerequisites

- **AArch64 bare-metal GCC toolchain** (`aarch64-none-elf-gcc` / `g++`, tested with Arm GNU Toolchain 15.2).
- **Mesa build dependencies** (first build only, handled automatically by `circle-v3d`'s `build-mesa.sh`): `python3`, `meson`, `ninja`, `python3-mako`, `python3-yaml`, `bison`, `flex`, `cmake`.
- **SD image tools** (optional, for `scripts/make-sd-image.sh`): `dosfstools` (`mkfs.vfat`), `mtools` (`mcopy`, `mmd`, `mdir`), `util-linux` (`sfdisk`).
- **QEMU** (optional, for boot smoke test): `qemu-system-aarch64`.

### 2. Clone with Submodules

```bash
git clone --recursive https://github.com/mmoroca/bm-quake2.git
cd bm-quake2
```

### 3. Configure and Build (Raspberry Pi 4 / Pi 400)

```bash
./configure -r 4 -p /path/to/aarch64-none-elf-
make -j"$(nproc)" libs
make -j"$(nproc)"
mkdir -p out && cp kernel8-rpi4.img out/kernel8-rpi4.img
```

> `./configure` automatically configures `third_party/circle-v3d/Config.mk` and `libs/circle/Config2.mk` with `KERNEL_MAX_SIZE=0x5000000` (80 MiB), `HEAP_BLOCK_BUCKET_SIZES` up to 64 MiB, and `HEAP_DEFAULT_MALLOC=HEAP_LOW`. The first `make libs` fetches and cross-compiles static Mesa 27 (takes a few minutes once; subsequent builds reuse it).

### 4. Also Build for Raspberry Pi 5 (Same Checkout)

When switching between `RASPPI=4` and `RASPPI=5`, clean Circle and `build/` before rebuilding so no objects from the other SoC remain:

```bash
rm -rf build kernel8-rpi4.* kernel_2712.*
./configure -r 5 -p /path/to/aarch64-none-elf-
make -C third_party/circle-v3d clean
for d in lib lib/sound lib/usb lib/input lib/fs lib/net lib/sched addon/SDCard addon/fatfs addon/wlan; do
  make -C third_party/circle-v3d/libs/circle/$d clean
done
make -C third_party/circle-v3d/libs/circle/addon/wlan/hostap/wpa_supplicant -f Makefile.circle clean
make -j"$(nproc)" libs
make -j"$(nproc)"
mkdir -p out && cp kernel_2712.img out/kernel_2712.img
```

`make` automatically runs `check-end`, verifying that `_end` does not overlap `MEM_KERNEL_END`.

### 5. Deploy to an SD Card

**Option A — Create a bootable MBR+FAT32 SD card image (no `sudo` required):**
```bash
# Ready-to-boot 2 GiB image with Pi 4 + Pi 5 kernels, Wi-Fi firmware, and
# the official Quake II v3.14 Shareware Demo (SHA-256 verified + license.txt):
./scripts/make-sd-image.sh \
  --output out/bm-quake2-sd.img \
  --size-mb 2048 \
  --with-demo \
  --zip

# Or build an image with empty /baseq2/ (or embed your local --baseq2 /path/to/baseq2):
./scripts/make-sd-image.sh --output out/bm-quake2-sd.img --size-mb 2048
```
Flash the resulting `.img` (or `.img.zip` with Raspberry Pi Imager / Balena Etcher) to your SD card. If you used `--with-demo`, it boots straight into the 3-level Quake II Shareware Demo (including multiplayer player models); to upgrade to the retail game later, replace `/baseq2/pak0.pak` and copy your retail `pak1.pak`, `pak2.pak`, `players/`, and optional `music/*.ogg`.

**Option B — Initialize or update an already-mounted FAT32 SD card:**
```bash
# First time (installs RPi firmware, DTBs, config.txt, cmdline.txt & both kernels):
./scripts/update-sd.sh --sd /run/media/$USER/disk --init

# Subsequent kernel-only updates (preserves your config.txt, baseq2/, wpa_supplicant.conf):
./scripts/update-sd.sh --sd /run/media/$USER/disk
```

---

## Troubleshooting & Lessons Learned

| Symptom | Root Cause | Solution |
|---|---|---|
| Remote multiplayer players appear as grey octahedra | Retail Quake II stores `baseq2/players/` outside `pak0.pak`; `GL3_DrawNullModel()` draws when `players/male/tris.md2` is absent | Copy `baseq2/players/` from a retail Quake II install to `SD:/baseq2/players/` |
| Pi 400 server is visible on macOS but missing in Linux *Join Network Server* | Linux `ufw`/`firewalld` drops unicast replies (`<PI_IP>:27910`) to UDP broadcast probes (`255.255.255.255:27910`) | Add `<PI_IP>` to *Address Book* in Quake II, use `connect <PI_IP>`, or allow LAN UDP from port `27910` in `ufw` |
| Wi-Fi falls back to `ETH ...` | Missing `SD:/firmware/` blobs, missing `SD:/wpa_supplicant.conf`, or Circle built with `HEAP_DEFAULT_MALLOC=HEAP_ANY` (breaks 30-bit DMA in `addon/wlan/emmc.c`) | Ensure `SD:/firmware/brcmfmac4345*` + `SD:/wpa_supplicant.conf` exist; `Makefile` enforces `HEAP_DEFAULT_MALLOC=HEAP_LOW` |
| `heaplow: Out of memory` after looping demos | Circle's default max heap bucket is 512 KiB; larger freed blocks are permanently discarded | Handled automatically by `./configure` (15 buckets up to 64 MiB) + `Hunk_Begin()` in `HEAP_ANY` |
| Continuous blinking green ACT LED | Circle drives the ACT LED on EMMC reads/writes (OGG music streaming + `logfile "1"` writing `qconsole.log`) | Normal behavior; set `logfile "0"` in console if you want minimal SD writes |

---

## Licenses & Credits

- **bm-quake2** glue code (`src/`, `scripts/`): **GNU General Public License v3.0** ([LICENSE](LICENSE)).
- [**circle-v3d**](https://github.com/mmoroca/circle-v3d) and [**Circle**](https://github.com/rsta2/circle) (René Stange): **GPL-3.0**.
- [**Yamagi Quake II**](https://github.com/yquake2/yquake2) (Yamagi Burmeister, Daniel Gibson, id Software): **GPL-2.0**.
- [**Mesa 3D**](https://mesa3d.org/) (`v3d` Gallium driver): **MIT**.
- The combined bare-metal kernel binary is distributed under **GPL-3.0**. Quake II game data remains the property of id Software / ZeniMax Media and is **not** included in this repository.
