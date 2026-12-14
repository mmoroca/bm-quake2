# bm-quake2 — Quake II Bare-Metal para Raspberry Pi 4, Pi 400 y Pi 5

*Read this in [English](README.md).*

**bm-quake2** es un port *bare metal* de **Yamagi Quake II (v8.70)** para Raspberry Pi 4 / Pi 400 (`BCM2711`, `V3D 4.2`) y Raspberry Pi 5 (`BCM2712`, `V3D 7.1`) de 64 bits. Arranca directamente desde la tarjeta SD en el juego con aceleración por hardware OpenGL ES 3.1 — **sin kernel Linux, sin sistema operativo, sin gestor de ventanas y sin escritorio**.

Está construido sobre [**circle-v3d**](https://github.com/mmoroca/circle-v3d) ([Circle](https://github.com/rsta2/circle) 51.1.1 + Mesa 27 Gallium V3D OpenGL ES 3.1 / EGL 1.5 *zero-copy* enlazado estáticamente) y [**Yamagi Quake II**](https://github.com/yquake2/yquake2) (`QUAKE2_8_70`) sin modificar.

> **Prueba rápida (imagen SD con demo shareware):** Las imágenes `.img.zip` publicadas en *GitHub Releases* incluyen la **demo shareware oficial de Quake II v3.14** (`baseq2/pak0.pak`, `baseq2/players/` y el texto íntegro `QUAKE2_DEMO_LICENSE.txt` / `baseq2/license.txt` de id Software, redistribuidos gratuitamente al amparo de la Sección 3 del acuerdo de licencia de la demo) para grabar y jugar desde el primer minuto. Los datos de la versión comercial **no** están incluidos: para jugar al juego completo sustituye `baseq2/pak0.pak` y copia `pak1.pak`, `pak2.pak`, `players/` y opcionalmente `music/trackXX.ogg` desde tu copia legal de Quake II.

---

## Estado y resultados verificados en hardware real

| Subsistema | Raspberry Pi 4 / Pi 400 (`V3D 4.2`) | Raspberry Pi 5 (`V3D 7.1`) |
|---|---|---|
| OpenGL ES 3.1 bare-metal (`ref_gles3`) + EGL 1.5 *zero-copy* | Verificado en Pi 400 | Compilación verificada (pendiente de prueba en placa) |
| Cambio de resolución en ejecución (`r_mode`, `vid_restart`) | Verificado (`1280x720`, `1920x1080`, etc.) | Fijada al modo de arranque del firmware (el firmware de Pi 5 ignora cambios en caliente) |
| Filtrado anisotrópico, VSync (`F11`), HUD de rendimiento (`F12`) | Verificado en Pi 400 | Compilación verificada |
| Teclado USB, ratón USB (rueda y botones), mando USB (*hot-plug*) | Verificado en Pi 400 | Compilación verificada |
| Audio DMA por hardware (`HDMI0` / `HDMI1` / jack 3,5 mm PWM) + música OGG | Verificado en Pi 400 (`48 kHz`) | Compilación verificada (`HDMI0` / `HDMI1`) |
| Persistencia en SD (`config.cfg`, partidas guardadas, demos, `bm-quake2.log`) | Verificado en Pi 400 | Compilación verificada |
| Multijugador LAN UDP por Ethernet y Wi-Fi (`BCM43455/43456`) | Verificado en Pi 400 (partida LAN de 3 jugadores: Pi 400 + macOS + Linux) | Compilación verificada |
| Vaciado seguro de SD + apagado (`Quit` / `F10`) y reinicio (`Ctrl+Alt+Del`) | Verificado en Pi 400 | Compilación verificada (`poweroff()` / `reboot()`) |

### Mediciones reales en hardware (Raspberry Pi 400 — BCM2711 1800 MHz, V3D 500 MHz)

| Resolución | VSync (`F11`) | FPS medidos | Tiempo de frame / desglose | Notas |
|---|---|---:|---|---|
| **1280 × 720** | **ON** | **60,0 FPS** (`min 60,0`) | `16,67 ms` (`CPU ~1,5–3,0 ms`, `GPU ~7,7–8,0 ms`, `Load ~54–65 %`) | Modo recomendado para Pi 4 / Pi 400 |
| **1280 × 720** | **OFF (UNCAPPED)** | **~80 FPS** | Caídas puntuales solo al cargar mapas/modelos nuevos | Muy fluido |
| **1920 × 1080** | **ON** | **30,0 FPS** | Bloqueo a medio refresco con VSync | 1080p nativo |
| **1920 × 1080** | **OFF (UNCAPPED)** | **~40 FPS** | Limitado por *fill-rate* de GPU a 1080p | Jugable |
| **Multijugador Wi-Fi** (`1280 × 720`) | **ON** | **60,0 FPS** | `Ping 16–24 ms`, `RAM 2616 MiB` estables | Partida de 3 jugadores (Pi 400 servidor + macOS + CachyOS Linux), 17+ min seguidos sin *panics* |

---

## Arquitectura

Todo se enlaza en una **única imagen de kernel AArch64 bare-metal** (`kernel8-rpi4.img` para Pi 4/400/CM4, `kernel_2712.img` para Pi 5/500/CM5):

```text
+-------------------------------------------------------------------------+
|              Yamagi Quake II v8.70 (código upstream sin parches)        |
|  cliente + servidor + común |  módulo juego baseq2 |  ref_gles3 (GLES3) |
|                             | (.o reloc. aislado)  | (.o reloc. aislado)|
+-----------------------------+----------------------+--------------------+
|            Capa de integración bare-metal (src/, ~6,2 kLOC)             |
|  q2_vid_circle   q2_gl3_circle   q2_input_circle   q2_sound_circle      |
|  q2_net_circle   q2_fatfs_posix  q2_sys_circle     kernel / main        |
+-------------------------------------------------------------------------+
|               circle-v3d (EGL 1.5 + Mesa 27 Gallium V3D GLES 3.1)       |
+-------------------------------------------------------------------------+
|     Circle 51.1.1 (USB, DMA HDMI/PWM, EMMC+FatFs, Ethernet, BCM4343)    |
+-------------------------------------------------------------------------+
|           Hardware Raspberry Pi 4 / 400 (V3D 4.2) y Pi 5 (V3D 7.1)      |
+-------------------------------------------------------------------------+
```

### Decisiones técnicas clave

1. **Aislamiento estático de símbolos (`ld -r --keep-global-symbol`)**:
   Yamagi Quake II compila originalmente `game.so` y `ref_gles3.so` como bibliotecas dinámicas separadas que comparten nombres internos (`shared.c`, `Com_Printf`, `Sys_Milliseconds`, etc.). Al no existir `dlopen()` en bare-metal, el [Makefile](Makefile) realiza enlazado parcial (`ld -r`) + `objcopy --keep-global-symbol=GetGameAPI` para `build/q2_game_reloc.o` y `--keep-global-symbol=GetRefAPI` para `build/q2_ref_gles3_reloc.o`, aislando ambos módulos en un solo kernel estático sin tocar una sola línea de `yquake2`.
2. **Renderizado V3D *zero-copy***:
   `ref_gles3` renderiza a través del driver Gallium V3D de Mesa 27 directamente sobre las páginas activas del framebuffer HVS mediante el WSI EGL 1.5 *zero-copy* de `circle-v3d` (`eglCircleBeginOverlay` / `eglCircleEndOverlay` / `eglSwapBuffers`).
3. **Mapa de memoria y *heap* (`80 MiB` de kernel + `HEAP_LOW` seguro para DMA + *hunks* en `HEAP_ANY`)**:
   - El BSS estático de Yamagi Quake II (~48 MiB) más Mesa estático (~13 MiB) sitúa `_end` en ~62 MiB, por lo que `configure` fija `KERNEL_MAX_SIZE=0x5000000` (80 MiB) en `Config2.mk` y `make check-end` comprueba en cada compilación que `_end` no invada nunca la pila ni `MEM_KERNEL_END`.
   - `malloc()` de Circle **permanece en `HEAP_LOW` (`< 1 GiB`)** porque el driver Wi-Fi BCM4343 de Circle (`addon/wlan/emmc.c` y `sdmalloc` en `ether4330.c`) pasa buffers de `malloc()` al canal DMA de 30 bits `DMA_CHANNEL_NORMAL`.
   - `configure` amplía `HEAP_BLOCK_BUCKET_SIZES` de Circle a **15 *buckets* hasta 64 MiB** (`0x40`..`0x4000000`) para que los bloques multi-megabyte liberados (mapas BSP, modelos, OGG, Mesa) se reciclen en vez de perderse por el tope por defecto de 512 KiB de Circle.
   - `Hunk_Begin()` / `Hunk_Free()` en [src/q2_sys_circle.cpp](src/q2_sys_circle.cpp) alojan los *hunks* CPU de mapas/modelos explícitamente en `HEAP_ANY` (los 2,6+ GiB de `HEAP_HIGH`), dejando `HEAP_LOW` despejado para los drivers DMA.
4. **Bombeo cooperativo de *yields* para Wi-Fi**:
   La capa de compatibilidad Plan 9 del driver Wi-Fi de Circle (`addon/wlan/p9proc.cpp`) llama a `CScheduler::Get()->Yield()` en cada `qlock()`/`qunlock()`, necesitando ~18+ ciclos de `Yield()` por transacción SDIO/SDPCM. `CKernel::PollNetBudget()` y [src/q2_net_circle.cpp](src/q2_net_circle.cpp) drenan la pila con presupuesto acotado (hasta 24 *yields* / 500–600 µs en Wi-Fi, 2 *yields* / 200 µs en Ethernet) al recibir y vacían TX inmediatamente tras cada `SendTo()`, evitando el agotamiento de la ventana TX SDPCM bajo tráfico multijugador de 60 Hz.
5. **FatFs y Audio seguros en un solo hilo**:
   - [src/q2_fatfs_posix.cpp](src/q2_fatfs_posix.cpp) ofrece una capa POSIX (`fopen`, `open`, `stat`, `mkdir`, `opendir`, `rename`, `remove`) sobre FatFs (`SD:`), con búsqueda insensible a mayúsculas/minúsculas y vaciado `Q2FatFs_SyncAll()` en `vid_restart`, reinicio y apagado.
   - [src/q2_sound_circle.cpp](src/q2_sound_circle.cpp) implementa una capa SDL2 mínima (`src/sdl_audio_shim/SDL2/SDL.h`) sobre los dispositivos DMA de Circle (`CHDMISoundBaseDevice` / `CPWMSoundBaseDevice`, `48 kHz`, cola de 120 ms) con protección por *spinlock* para evitar condiciones de carrera con la IRQ `NeedData`.

---

## Estructura del repositorio

```text
bm-quake2/
├── configure                       # Configura circle-v3d + Config2.mk (kernel 80 MiB, buckets 64 MiB)
├── Makefile                        # Compila libs Circle/V3D, módulos Q2 aislados y kernel8-rpi4 / kernel_2712
├── LICENSE                         # GPL-3.0
├── README.md / README.es.md        # Documentación completa (inglés y español)
├── sd/
│   ├── net.conf.example            # Plantilla opcional SD:/net.conf (Ethernet / Wi-Fi / IP fija)
│   └── wpa_supplicant.conf.example # Plantilla opcional SD:/wpa_supplicant.conf (credenciales Wi-Fi)
├── scripts/
│   ├── make-sd-image.sh            # Generador de imagen SD MBR+FAT32 arrancable sin root (Pi 4 + Pi 5)
│   └── update-sd.sh                # Actualizador directo de kernels/firmware/Wi-Fi en SD montada
├── src/                            # ~6.226 líneas de código C/C++ bare-metal (0 avisos)
│   ├── main.cpp                    # Punto de entrada (ciclo de vida CKernel: Halt / Reboot)
│   ├── kernel.h / kernel.cpp       # Arranque, pantalla de carga, EMMC/FatFs, USB, Wi-Fi/Eth, V3D, apagado
│   ├── q2_circle_bridge.h          # Puente C/C++ entre CKernel y los backends de Quake II
│   ├── q2_sys_circle.cpp           # Sys_*, Hunk_* (HEAP_ANY), enumeración FatFs, cargador estático
│   ├── q2_fatfs_posix.cpp          # Capa POSIX stdio/fd/dir/stat sobre FatFs SD:
│   ├── q2_vid_circle.cpp           # Ventana EGL 1.5 zero-copy, cambio de resolución, overlay del HUD
│   ├── q2_gl3_circle.c             # Puente de contexto GLimp / ref_gles3 y VSync
│   ├── q2_input_circle.cpp         # Teclado USB (hot-plug, LEDs, cola SPSC sin bloqueos), ratón y mando
│   ├── q2_sound_circle.cpp         # Shim de audio SDL2 sobre DMA HDMI/PWM de Circle + música OGG
│   ├── q2_net_circle.cpp           # Pila UDP/loopback Quake II sobre Circle CSocket + DNS + netinfo
│   └── sdl_audio_shim/SDL2/SDL.h   # Cabecera SDL2 mínima para upstream yquake2 sound/sdl.c
└── third_party/
    ├── circle-v3d/                 # Submódulo: Circle 51.1.1 + Mesa 27 Gallium V3D + EGL 1.5
    └── yquake2/                    # Submódulo: Yamagi Quake II v8.70 sin modificar (QUAKE2_8_70)
```

---

## Estructura de la tarjeta SD

Formatea la tarjeta SD como **MBR + FAT32** (o graba una imagen creada con `scripts/make-sd-image.sh`). Una **única tarjeta** arranca tanto en Raspberry Pi 4/400 como en Raspberry Pi 5 — `config.txt` selecciona el kernel correcto automáticamente:

```text
SD:/
├── start4.elf, fixup4.dat, armstub8-rpi4.bin, *.dtb, overlays/bcm2712d0.dtbo
├── config.txt                      # Configuración de arranque multi-placa AArch64 (Pi 4/400/CM4 + Pi 5/500/CM5)
├── cmdline.txt                     # Opciones de kernel (p. ej. loglevel=4, opcional sounddev=sndpwm / keymap=ES)
├── kernel8-rpi4.img                # Kernel Raspberry Pi 4 / Pi 400 / CM4
├── kernel_2712.img                 # Kernel Raspberry Pi 5 / Pi 500 / CM5
├── baseq2/
│   ├── pak0.pak                    # OBLIGATORIO: pak0.pak de Quake II original o demo shareware
│   ├── pak1.pak, pak2.pak          # Opcional: paquetes oficiales de actualización del juego completo
│   ├── players/                    # OBLIGATORIO en multijugador para modelos (male/, female/, cyborg/, crakhor/)
│   ├── music/                      # Opcional: banda sonora OGG (track02.ogg .. track21.ogg)
│   ├── config.cfg                  # Creado y persistido automáticamente al cambiar vídeo/controles/ajustes
│   └── save/                       # Partidas guardadas
├── firmware/                       # Opcional (solo Wi-Fi): blobs Broadcom brcmfmac43455-* / brcmfmac43456-*
├── wpa_supplicant.conf             # Opcional (solo Wi-Fi): SSID y clave (ver sd/wpa_supplicant.conf.example)
├── net.conf                        # Opcional: forzar interfaz / IP fija / hostname (ver sd/net.conf.example)
└── bm-quake2.log                   # Registro automático de arranque y diagnósticos fatales
```

> **Importante para multijugador (`baseq2/players/`):** En Quake II retail los modelos de jugador (`players/male/tris.md2`, `players/female/`, etc.) van como **archivos sueltos fuera de `pak0.pak`**. Si falta `SD:/baseq2/players/`, los jugadores remotos se dibujan como octaedros grises (`GL3_DrawNullModel`). Copia la carpeta completa `baseq2/players/` desde tu instalación de Quake II en PC a `SD:/baseq2/players/`.

---

## Guía de red y multijugador

### 1. Ethernet (sin configuración)
Conecta el cable Ethernet a la Raspberry Pi. Si no existe `SD:/wpa_supplicant.conf` (o `SD:/net.conf` fija `mode = ethernet`), `bm-quake2` levanta Ethernet por DHCP automáticamente y muestra `ETH <IP>` en el HUD (`F12`).

### 2. Wi-Fi (BCM43455 / BCM43456)
1. Copia los blobs de firmware Wi-Fi Broadcom de Raspberry Pi (`brcmfmac43455-sdio.*` para Pi 4/400, `brcmfmac43456-sdio.*` según revisión — disponibles en `/lib/firmware/brcm/` de Raspberry Pi OS o en `firmware-nonfree`) dentro de **`SD:/firmware/`** (o pásalos con `--wifi-firmware /ruta/a/brcm` a `scripts/update-sd.sh` / `scripts/make-sd-image.sh`).
2. Copia [sd/wpa_supplicant.conf.example](sd/wpa_supplicant.conf.example) a **`SD:/wpa_supplicant.conf`** con tu `country`, `ssid` y `psk`.
3. Arranca la Pi. El Wi-Fi se asocia en segundo plano sin bloquear el arranque y muestra `WiFi <IP>` en el HUD en cuanto obtiene IP por DHCP.

### 3. IP fija y selección de interfaz opcional (`SD:/net.conf`)
Copia [sd/net.conf.example](sd/net.conf.example) a `SD:/net.conf`. Claves soportadas (insensibles a mayúsculas, comentarios con `#` o `;`):

| Clave | Valores | Por defecto |
|---|---|---|
| `mode` | `auto` \| `wifi` (`wlan`) \| `ethernet` (`eth`) \| `off` (`none`) | `auto` (Wi-Fi si existe `wpa_supplicant.conf`; si no, Ethernet) |
| `hostname` | Hasta 31 caracteres | `bm-quake2` |
| `ip` | Dirección IPv4 estática (activa modo IP fija en lugar de DHCP) | *(DHCP)* |
| `netmask` (o `mask`) | Máscara de subred IPv4 | `255.255.255.0` |
| `gateway` (o `gw`) | Puerta de enlace IPv4 opcional | *(ninguna)* |
| `dns` | Servidor DNS IPv4 opcional | *(ninguno)* |

### 4. Alojar y unirse a partidas LAN
- **Consultar la red desde el juego:** abre la consola (tecla a la izquierda del `1`) y escribe `netinfo` para ver interfaz activa (`Wi-Fi` / `Ethernet`), IP, máscara, puerta de enlace, DNS y puertos UDP (`server=27910`).
- **Crear servidor en la Pi:** *Multiplayer → Start Network Server* (elige mapa, reglas y jugadores máximos) → *Begin*.
- **Unirse desde macOS / Windows / Linux con Yamagi Quake II:**
  - *Multiplayer → Join Network Server* descubre el servidor de la Pi automáticamente mediante *broadcast* UDP en el puerto `27910` (verificado desde macOS).
  - También puedes añadir la IP de la Pi en *Join Network Server → Address Book* (consulta por unicast) o escribir en la consola `connect <IP_DE_LA_PI>` (p. ej. `connect 192.168.5.66`).
  - **Nota sobre cortafuegos en Linux (`ufw` / `firewalld`):** Al buscar servidores LAN por *broadcast* (`255.255.255.255:27910`), el *conntrack* de Linux no empareja la respuesta unicast del servidor (`<IP_PI>:27910`) como `ESTABLISHED`, por lo que un firewall activo la descarta en silencio. Añade la IP de la Pi al **Address Book** del juego, o permite respuestas LAN del puerto `27910` en `ufw`:
    ```bash
    sudo ufw allow proto udp from 192.168.5.0/24 port 27910
    ```
    *(Sustituye `192.168.5.0/24` por tu subred local.)*

---

## Controles, audio y HUD de rendimiento

### Teclado y atajos especiales

| Tecla | Acción |
|---|---|
| Tecla a la izquierda del `1` (`º` / `` ` `` / `~`) | Abrir / cerrar la consola de Quake II |
| **`F11`** | Alternar VSync (`r_vsync` `0`/`1`, se guarda en `config.cfg`) |
| **`F12`** | Mostrar / ocultar el HUD de rendimiento y telemetría de `circle-v3d` |
| **`F10`** / Menú **Quit** | Sincronizar y desmontar la tarjeta SD de forma segura y apagar la Raspberry Pi |
| **`Ctrl + Alt + Del`** | Guardar `config.cfg`, sincronizar/desmontar la SD de forma segura y reiniciar |

- Soporta hasta **2 teclados USB** y **2 ratones USB** (botones + rueda) con conexión en caliente (*hot-plug*) y LEDs sincronizados (Bloq Mayús / Num / Despl).
- El mapa de teclado por defecto es US QWERTY estándar (siguiendo la convención de Quake II). Si añades `keymap=ES` a `SD:/cmdline.txt`, se activa el mapeo español de caracteres en consola/chat.

### Mando USB (controles FPS listos de serie)

Soporta mandos conocidos (Xbox, PlayStation, Switch, 8BitDo) y mandos HID genéricos en `upad1` con *hot-plug*. Si todavía no hay asignaciones de mando en `config.cfg`, `bm-quake2` instala controles FPS listos para jugar (editables en el menú y guardados en `config.cfg`):

| Control | Acción por defecto |
|---|---|
| Stick izquierdo | Movimiento / desplazamiento lateral (también navega menús) |
| Stick derecho | Mirar / apuntar (`joy_sensitivity`, `joy_yawspeed`, `joy_pitchspeed`) |
| `RT` (gatillo derecho) | Disparar (`+attack`) |
| `A` / Sur o `LT` (gatillo izquierdo) | Saltar / subir nadando (`+moveup`) |
| `B` / Este o `RS` (clic stick derecho) | Agacharse / bajar nadando (`+movedown`) |
| `RB` / `Cruceta arriba` | Arma siguiente (`weapnext`) |
| `LB` / `Cruceta abajo` | Arma anterior (`weapprev`) |
| `X` / Oeste | Usar objeto del inventario (`invuse`) |
| `Y` / Norte | Abrir inventario (`inven`) |
| `Cruceta izquierda` / `derecha` | Objeto anterior / siguiente (`invprev` / `invnext`) |
| `Back` / Select | Marcador / Ayuda (`cmd help`) |

### Audio (opciones en `cmdline.txt`)

El sonido funciona a `48 kHz` estéreo mediante DMA hardware de Circle (cola de 120 ms) con soporte completo de efectos y música `baseq2/music/trackXX.ogg`:

| Salida | Parámetro en `SD:/cmdline.txt` | Placas soportadas |
|---|---|---|
| **HDMI 0** *(por defecto)* | *(ninguno)* | Pi 4, Pi 400, Pi 5 |
| **HDMI 1** | `soundopt=1` | Pi 4, Pi 400, Pi 5 |
| **Jack analógico 3,5 mm (PWM)** | `sounddev=sndpwm` | Pi 4B (`RASPPI <= 4`) |

### Lectura del HUD de rendimiento (`F12`)

```text
bm-quake2 (GLES3) | 1280x720 | VSync | WiFi 192.168.5.66
FPS 60.0 (min 60.0) | Frame 16.67 ms (CPU 2.95 ms, GPU 7.98 ms) | Load 65%
ARM 1800 MHz | V3D 500 MHz | SoC 38.4C | RAM 2616 MiB | Faults 0 | P: 0.6 G3: 1.4 2D: 0.5 HD: 0.7 | B: 0.2 R: 7.8 | F11=VSync F12=HUD
```

- **Línea 1:** Renderizador, resolución activa, modo VSync (`VSync` / `UNCAPPED`) e interfaz/IP de red (`WiFi ...` / `ETH ...`).
- **Línea 2:** Media móvil de FPS y mínimo del peor frame (`min`); tiempo total de frame dividido en CPU y espera GPU; porcentaje de carga `Load %` y barra gráfica.
- **Línea 3:** Frecuencias medidas de ARM y V3D, temperatura del SoC, RAM libre en `HEAP_ANY` (`MiB`), contador de fallos MMU de V3D (`Faults`, debe ser `0`) y desglose por fase en ms:
  - `P`: Lógica previa al renderizado (entrada, física, cliente/servidor, audio, red).
  - `G3`: Envío de llamadas GLES3 del mundo 3D y entidades (`R_RenderFrame`).
  - `2D`: Dibujado 2D (HUD del juego, consola, menús).
  - `HD`: Tiempo de dibujado de la propia barra HUD.
  - `B` / `R`: Tiempos hardware del **B**inner (`BCL`) y **R**enderer (`RCL`) de la GPU V3D.

---

## Compilación desde fuentes (host Linux `x86_64`)

### 1. Requisitos previos

- **Toolchain GCC bare-metal AArch64** (`aarch64-none-elf-gcc` / `g++`, probado con Arm GNU Toolchain 15.2).
- **Dependencias de compilación de Mesa** (solo la primera vez, gestionadas por `build-mesa.sh` de `circle-v3d`): `python3`, `meson`, `ninja`, `python3-mako`, `python3-yaml`, `bison`, `flex`, `cmake`.
- **Herramientas para imagen SD** (opcional, para `scripts/make-sd-image.sh`): `dosfstools` (`mkfs.vfat`), `mtools` (`mcopy`, `mmd`, `mdir`), `util-linux` (`sfdisk`).
- **QEMU** (opcional, prueba rápida de arranque): `qemu-system-aarch64`.

### 2. Clonar con submódulos

```bash
git clone --recursive https://github.com/mmoroca/bm-quake2.git
cd bm-quake2
```

### 3. Configurar y compilar (Raspberry Pi 4 / Pi 400)

```bash
./configure -r 4 -p /ruta/a/aarch64-none-elf-
make -j"$(nproc)" libs
make -j"$(nproc)"
mkdir -p out && cp kernel8-rpi4.img out/kernel8-rpi4.img
```

> `./configure` configura automáticamente `third_party/circle-v3d/Config.mk` y `libs/circle/Config2.mk` con `KERNEL_MAX_SIZE=0x5000000` (80 MiB), `HEAP_BLOCK_BUCKET_SIZES` hasta 64 MiB y `HEAP_DEFAULT_MALLOC=HEAP_LOW`. El primer `make libs` descarga y compila Mesa 27 estático (solo una vez; las compilaciones posteriores lo reutilizan).

### 4. Compilar también para Raspberry Pi 5 (en el mismo árbol)

Al cambiar entre `RASPPI=4` y `RASPPI=5`, limpia Circle y `build/` antes de recompilar para no mezclar objetos de otro SoC:

```bash
rm -rf build kernel8-rpi4.* kernel_2712.*
./configure -r 5 -p /ruta/a/aarch64-none-elf-
make -C third_party/circle-v3d clean
for d in lib lib/sound lib/usb lib/input lib/fs lib/net lib/sched addon/SDCard addon/fatfs addon/wlan; do
  make -C third_party/circle-v3d/libs/circle/$d clean
done
make -C third_party/circle-v3d/libs/circle/addon/wlan/hostap/wpa_supplicant -f Makefile.circle clean
make -j"$(nproc)" libs
make -j"$(nproc)"
mkdir -p out && cp kernel_2712.img out/kernel_2712.img
```

`make` ejecuta automáticamente `check-end`, verificando que `_end` no se solapa con `MEM_KERNEL_END`.

### 5. Desplegar en tarjeta SD

**Opción A — Generar una imagen SD MBR+FAT32 arrancable (sin `sudo`):**
```bash
# Imagen lista para arrancar (2 GiB) con kernels Pi 4 + Pi 5, firmware Wi-Fi y
# la demo shareware oficial de Quake II v3.14 (verificada por SHA-256 + license.txt):
./scripts/make-sd-image.sh \
  --output out/bm-quake2-sd.img \
  --size-mb 2048 \
  --with-demo \
  --zip

# O bien generar una imagen con /baseq2/ vacío (o incluir --baseq2 /ruta/a/baseq2):
./scripts/make-sd-image.sh --output out/bm-quake2-sd.img --size-mb 2048
```
Graba la imagen `.img` (o directamente el `.img.zip` con Raspberry Pi Imager / Balena Etcher) en tu tarjeta SD. Si usaste `--with-demo`, arranca directamente en la demo de 3 niveles (incluyendo modelos de jugador para multijugador); para pasar a la versión completa después, solo tienes que sustituir `/baseq2/pak0.pak` y copiar tus `pak1.pak`, `pak2.pak`, `players/` y opcionalmente `music/*.ogg`.

**Opción B — Inicializar o actualizar una tarjeta SD FAT32 ya montada:**
```bash
# Primera vez (instala firmware RPi, DTBs, config.txt, cmdline.txt y ambos kernels):
./scripts/update-sd.sh --sd /run/media/$USER/disk --init

# Actualizaciones posteriores solo de kernels (conserva config.txt, baseq2/, wpa_supplicant.conf):
./scripts/update-sd.sh --sd /run/media/$USER/disk
```

---

## Solución de problemas y lecciones aprendidas

| Síntoma | Causa raíz | Solución |
|---|---|---|
| Los jugadores remotos aparecen como octaedros grises | Quake II retail guarda `baseq2/players/` fuera de `pak0.pak`; `GL3_DrawNullModel()` se dibuja si falta `players/male/tris.md2` | Copia `baseq2/players/` de una instalación de Quake II a `SD:/baseq2/players/` |
| El servidor de la Pi se ve en macOS pero no aparece en *Join Network Server* en Linux | El firewall de Linux (`ufw`/`firewalld`) bloquea respuestas unicast (`<IP_PI>:27910`) a sondas *broadcast* (`255.255.255.255:27910`) | Añade `<IP_PI>` al *Address Book* de Quake II, usa `connect <IP_PI>` o permite UDP entrante desde puerto `27910` en `ufw` |
| Wi-Fi cae a `ETH ...` | Faltan blobs en `SD:/firmware/`, falta `SD:/wpa_supplicant.conf` o Circle compilado con `HEAP_DEFAULT_MALLOC=HEAP_ANY` (rompe DMA de 30 bits en `addon/wlan/emmc.c`) | Comprueba `SD:/firmware/brcmfmac4345*` y `SD:/wpa_supplicant.conf`; el `Makefile` exige `HEAP_DEFAULT_MALLOC=HEAP_LOW` |
| `heaplow: Out of memory` tras varias vueltas de demo | El *bucket* máximo por defecto de Circle es 512 KiB; todo bloque mayor liberado se descartaba permanentemente | Corregido automáticamente por `./configure` (15 *buckets* hasta 64 MiB) + `Hunk_Begin()` en `HEAP_ANY` |
| Parpadeo continuo del LED verde ACT | Circle acciona el LED ACT en cada lectura/escritura EMMC (música OGG en streaming + `logfile "1"` escribiendo `qconsole.log`) | Comportamiento normal; pon `logfile "0"` en consola si quieres reducir escrituras a SD |

---

## Licencias y créditos

- Código de integración **bm-quake2** (`src/`, `scripts/`): **GNU General Public License v3.0** ([LICENSE](LICENSE)).
- [**circle-v3d**](https://github.com/mmoroca/circle-v3d) y [**Circle**](https://github.com/rsta2/circle) (René Stange): **GPL-3.0**.
- [**Yamagi Quake II**](https://github.com/yquake2/yquake2) (Yamagi Burmeister, Daniel Gibson, id Software): **GPL-2.0**.
- [**Mesa 3D**](https://mesa3d.org/) (driver Gallium `v3d`): **MIT**.
- El binario resultante del kernel bare-metal se distribuye bajo **GPL-3.0**. Los archivos de datos de Quake II son propiedad de id Software / ZeniMax Media y **no** se incluyen en este repositorio.
