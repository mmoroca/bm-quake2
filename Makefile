#
# Makefile — bm-quake2 (Bare-Metal Yamagi Quake II for Raspberry Pi 4 / Pi 5)
#
# Builds:
#   - Circle + SDCard + FatFs + sound + circle-v3d libraries (via third_party/circle-v3d)
#   - Yamagi Quake II baseq2 game module   -> build/q2_game_reloc.o      (only GetGameAPI exported)
#   - Yamagi Quake II ref_gles3 renderer   -> build/q2_ref_gles3_reloc.o (only GetRefAPI exported)
#   - Yamagi Quake II client + common + sv -> build/client/*.o
#   - Bare-metal Circle glue (src/)        -> build/src/*.o
#   - Final bare-metal kernel              -> kernel8-rpi4.img (Pi 4) / kernel_2712.img (Pi 5)
#

CIRCLEV3DHOME = third_party/circle-v3d
CIRCLEHOME    = $(CIRCLEV3DHOME)/libs/circle
YQ2_ROOT      = third_party/yquake2
YQ2_SRC       = $(YQ2_ROOT)/src

BUILD_DIR     = build

# -------------------------------------------------------------------------
# Our bare-metal Circle glue (compiled with strict warnings: 0 warnings)
# -------------------------------------------------------------------------
APP_CPP_SRCS = \
	src/main.cpp \
	src/kernel.cpp \
	src/q2_fatfs_posix.cpp \
	src/q2_sys_circle.cpp \
	src/q2_vid_circle.cpp \
	src/q2_input_circle.cpp \
	src/q2_sound_circle.cpp \
	src/q2_net_circle.cpp

APP_C_SRCS =

APP_OBJS = \
	$(patsubst src/%.cpp,$(BUILD_DIR)/src/%.o,$(APP_CPP_SRCS)) \
	$(patsubst src/%.c,$(BUILD_DIR)/src/%.o,$(APP_C_SRCS))

# -------------------------------------------------------------------------
# Yamagi Quake II client + common + server (platform-independent C sources)
# -------------------------------------------------------------------------
Q2_CLIENT_SRCS = \
	client/cl_cin.c \
	client/cl_image.c \
	client/cl_console.c \
	client/cl_download.c \
	client/cl_effects.c \
	client/cl_entities.c \
	client/cl_input.c \
	client/cl_inventory.c \
	client/cl_keyboard.c \
	client/cl_lights.c \
	client/cl_main.c \
	client/cl_network.c \
	client/cl_parse.c \
	client/cl_particles.c \
	client/cl_prediction.c \
	client/cl_screen.c \
	client/cl_tempentities.c \
	client/cl_view.c \
	client/input/gyro.c \
	client/menu/menu.c \
	client/menu/qmenu.c \
	client/menu/videomenu.c \
	client/sound/ogg.c \
	client/sound/sdl.c \
	client/sound/sound.c \
	client/sound/wave.c \
	client/vid/vid.c \
	common/argproc.c \
	common/clientserver.c \
	common/collision.c \
	common/crc.c \
	common/cmdparser.c \
	common/cvar.c \
	common/filesystem.c \
	common/glob.c \
	common/md4.c \
	common/movemsg.c \
	common/frame.c \
	common/netchan.c \
	common/pmove.c \
	common/szone.c \
	common/zone.c \
	common/shared/flash.c \
	common/shared/rand.c \
	common/shared/shared.c \
	common/unzip/ioapi.c \
	common/unzip/unzip.c \
	common/unzip/miniz/miniz.c \
	common/unzip/miniz/miniz_tdef.c \
	common/unzip/miniz/miniz_tinfl.c \
	server/sv_cmd.c \
	server/sv_conless.c \
	server/sv_entities.c \
	server/sv_game.c \
	server/sv_init.c \
	server/sv_main.c \
	server/sv_save.c \
	server/sv_send.c \
	server/sv_user.c \
	server/sv_world.c

Q2_CLIENT_OBJS = $(patsubst %.c,$(BUILD_DIR)/client/%.o,$(Q2_CLIENT_SRCS))

# -------------------------------------------------------------------------
# Yamagi Quake II baseq2 game module (isolated relocatable object)
# -------------------------------------------------------------------------
Q2_GAME_SRCS = \
	common/shared/flash.c \
	common/shared/rand.c \
	common/shared/shared.c \
	game/g_ai.c \
	game/g_chase.c \
	game/g_cmds.c \
	game/g_combat.c \
	game/g_func.c \
	game/g_items.c \
	game/g_main.c \
	game/g_misc.c \
	game/g_monster.c \
	game/g_phys.c \
	game/g_spawn.c \
	game/g_svcmds.c \
	game/g_target.c \
	game/g_trigger.c \
	game/g_turret.c \
	game/g_utils.c \
	game/g_weapon.c \
	game/monster/berserker/berserker.c \
	game/monster/boss2/boss2.c \
	game/monster/boss3/boss3.c \
	game/monster/boss3/boss31.c \
	game/monster/boss3/boss32.c \
	game/monster/brain/brain.c \
	game/monster/chick/chick.c \
	game/monster/flipper/flipper.c \
	game/monster/float/float.c \
	game/monster/flyer/flyer.c \
	game/monster/gladiator/gladiator.c \
	game/monster/gunner/gunner.c \
	game/monster/hover/hover.c \
	game/monster/infantry/infantry.c \
	game/monster/insane/insane.c \
	game/monster/medic/medic.c \
	game/monster/misc/move.c \
	game/monster/mutant/mutant.c \
	game/monster/parasite/parasite.c \
	game/monster/soldier/soldier.c \
	game/monster/supertank/supertank.c \
	game/monster/tank/tank.c \
	game/player/client.c \
	game/player/hud.c \
	game/player/trail.c \
	game/player/view.c \
	game/player/weapon.c \
	game/savegame/savegame.c

Q2_GAME_OBJS  = $(patsubst %.c,$(BUILD_DIR)/game/%.o,$(Q2_GAME_SRCS))
Q2_GAME_RELOC = $(BUILD_DIR)/q2_game_reloc.o

# -------------------------------------------------------------------------
# Yamagi Quake II OpenGL ES 3.0 renderer (isolated relocatable object)
# -------------------------------------------------------------------------
Q2_REFGLES3_SRCS = \
	client/refresh/gl3/gl3_draw.c \
	client/refresh/gl3/gl3_image.c \
	client/refresh/gl3/gl3_light.c \
	client/refresh/gl3/gl3_lightmap.c \
	client/refresh/gl3/gl3_main.c \
	client/refresh/gl3/gl3_mesh.c \
	client/refresh/gl3/gl3_misc.c \
	client/refresh/gl3/gl3_model.c \
	client/refresh/gl3/gl3_surf.c \
	client/refresh/gl3/gl3_warp.c \
	client/refresh/gl3/gl3_shaders.c \
	client/refresh/gl3/glad-gles3/src/glad.c \
	client/refresh/files/common.c \
	client/refresh/files/surf.c \
	client/refresh/files/models.c \
	client/refresh/files/pcx.c \
	client/refresh/files/stb.c \
	client/refresh/files/wal.c \
	client/refresh/files/pvs.c \
	common/shared/shared.c \
	common/md4.c

Q2_REFGLES3_OBJS  = $(patsubst %.c,$(BUILD_DIR)/ref_gles3/%.o,$(Q2_REFGLES3_SRCS)) \
                    $(BUILD_DIR)/ref_gles3/q2_gl3_circle.o
Q2_REFGLES3_RELOC = $(BUILD_DIR)/q2_ref_gles3_reloc.o

# Final link object list (our APP_OBJS come FIRST so q2_fatfs_posix overrides
# v3d_posix_shim file I/O cleanly while preserving all DRM/Mesa shims).
OBJS = $(APP_OBJS) $(Q2_CLIENT_OBJS) $(Q2_GAME_RELOC) $(Q2_REFGLES3_RELOC)

LIBS = \
	$(CIRCLEV3DHOME)/v3d/gl/libv3d_gl_circle.a \
	$(CIRCLEV3DHOME)/v3d/mesa/libv3d_mesa_bridge.a \
	$(CIRCLEV3DHOME)/v3d/libv3d.a \
	$(CIRCLEHOME)/addon/wlan/hostap/wpa_supplicant/libwpa_supplicant.a \
	$(CIRCLEHOME)/addon/wlan/libwlan.a \
	$(CIRCLEHOME)/addon/fatfs/libfatfs.a \
	$(CIRCLEHOME)/addon/SDCard/libsdcard.a \
	$(CIRCLEHOME)/lib/net/libnet.a \
	$(CIRCLEHOME)/lib/sched/libsched.a \
	$(CIRCLEHOME)/lib/sound/libsound.a \
	$(CIRCLEHOME)/lib/usb/libusb.a \
	$(CIRCLEHOME)/lib/input/libinput.a \
	$(CIRCLEHOME)/lib/fs/libfs.a \
	$(CIRCLEHOME)/lib/libcircle.a

# Disable Circle's auto-.d inclusion for our build/ layout (we track dirs cleanly)
CHECK_DEPS = 0

include $(CIRCLEV3DHOME)/Rules.mk

# Prepend Mesa's Khronos EGL/GLES3 headers and our src/ + yquake2 headers
# BEFORE Circle's legacy VC4 headers.
INCLUDE := \
	-I $(MESA_ROOT)/include \
	-I src \
	-I $(YQ2_SRC) \
	-I $(CIRCLEV3DHOME) \
	-I $(CIRCLEV3DHOME)/v3d \
	-I $(CIRCLEV3DHOME)/v3d/drm_shim \
	-I $(CIRCLEV3DHOME)/v3d/gl \
	-isystem $(CIRCLEV3DHOME)/v3d/drm_shim/posix_include \
	$(INCLUDE)

Q2_COMMON_DEFS = \
	-DYQ2OSTYPE='"Circle"' \
	-DYQ2ARCH='"arm64"' \
	-DNOUNCRYPT \
	-DIOAPI_NO_64 \
	-D__unix__=1 \
	$(EXTRA_DEFS)

# Strict flags for our own bare-metal glue in src/ (0 warnings allowed)
APP_CFLAGS   = $(filter-out -ffreestanding,$(CFLAGS)) -std=gnu11 -fno-strict-aliasing -ffp-contract=off \
               -Wall -Wextra -Wconversion -Wno-unused-parameter $(Q2_COMMON_DEFS)
APP_CPPFLAGS = $(CPPFLAGS) -Wall -Wextra -Wconversion -Wno-unused-parameter $(Q2_COMMON_DEFS)

# Upstream Yamagi Quake II C flags (keep upstream third-party warnings quiet)
Q2_CFLAGS    = $(ARCH) -O2 -g -std=gnu11 -fsigned-char -fno-strict-aliasing -ffp-contract=off \
               -ffunction-sections -fdata-sections \
               -Wall -Wno-unused-result -Wno-format-truncation -Wno-format-overflow \
               -Wno-missing-braces -Wno-unused-function -Wno-sign-compare -Wno-unused-variable \
               -Wno-maybe-uninitialized \
               -I src/sdl_audio_shim -I $(YQ2_SRC) $(Q2_COMMON_DEFS)

Q2_GLES3_CFLAGS = $(Q2_CFLAGS) -DYQ2_GL3_GLES3 -DYQ2_GL3_GLES \
                  -I $(YQ2_SRC)/client/refresh/gl3/glad-gles3/include

EXTRALIBS := --whole-archive $(MESA_GL_BUILD)/libmesa_v3d_gl.a --no-whole-archive \
             $(LIBSTDCPP) $(LIBM) $(LIBC) $(LIBGCC)
LDFLAGS   += --allow-multiple-definition

.DEFAULT_GOAL := all
.PHONY: all libs check-end clean-all

all: libs $(TARGET).img check-end

$(LIBS): libs

check-end: $(TARGET).img
	@END_HEX=$$($(PREFIX)nm -n $(TARGET).elf | awk '/ _end$$/ { print $$1; exit }'); \
	END_DEC=$$((0x$$END_HEX)); \
	DIS=$$($(PREFIX)objdump -d --start-address=0x80000 --stop-address=0x80100 $(TARGET).elf); \
	SP_LIT=$$(printf '%s\n' "$$DIS" | awk '/mov[[:space:]]+sp,[[:space:]]*x0/{print prev; exit} {prev=$$0}' | sed -n 's/.*ldr[[:space:]]*x0,[[:space:]]*\([0-9a-fA-F]\+\).*/\1/p'); \
	SP_HEX=$$(printf '%s\n' "$$DIS" | awk -v a="$$SP_LIT:" '$$1 == a { print $$2; exit }'); \
	if [ -z "$$SP_HEX" ]; then \
		echo "ERROR: Could not read actual MEM_KERNEL_STACK from _start in $(TARGET).elf!" >&2; \
		exit 1; \
	fi; \
	SP_DEC=$$((0x$$SP_HEX)); \
	ACTUAL_END_DEC=$$((SP_DEC - 0x200000)); \
	echo "  END   _end = 0x$$END_HEX ($$((END_DEC / 1048576)) MiB) | actual MEM_KERNEL_END = $$(printf '0x%x' $$ACTUAL_END_DEC) ($$((ACTUAL_END_DEC / 1048576)) MiB, SP = 0x$$SP_HEX)"; \
	if [ "$$END_DEC" -ge "$$ACTUAL_END_DEC" ]; then \
		echo "ERROR: _end (0x$$END_HEX) overlaps actual MEM_KERNEL_END ($$(printf '0x%x' $$ACTUAL_END_DEC))! Rebuild Circle with KERNEL_MAX_SIZE=0x5000000 in Config2.mk." >&2; \
		exit 1; \
	fi

libs:
	@if ! grep -q 'KERNEL_MAX_SIZE=0x5000000' $(CIRCLEHOME)/Config2.mk || \
	    ! grep -q 'HEAP_BLOCK_BUCKET_SIZES=' $(CIRCLEHOME)/Config2.mk; then \
		echo "ERROR: $(CIRCLEHOME)/Config2.mk must define KERNEL_MAX_SIZE=0x5000000 and HEAP_BLOCK_BUCKET_SIZES up to 64 MiB!" >&2; \
		exit 1; \
	fi
	@if grep -q 'HEAP_DEFAULT_MALLOC=HEAP_ANY' $(CIRCLEHOME)/Config2.mk || \
	    grep -q 'HEAP_DEFAULT_MALLOC=HEAP_HIGH' $(CIRCLEHOME)/Config2.mk; then \
		echo "ERROR: HEAP_DEFAULT_MALLOC must remain HEAP_LOW (Circle addon/wlan emmc.c & sdmalloc require <1 GiB 30-bit DMA)!" >&2; \
		exit 1; \
	fi
	$(MAKE) -C $(CIRCLEV3DHOME) v3d
	$(MAKE) -C $(CIRCLEHOME)/lib/sched
	$(MAKE) -C $(CIRCLEHOME)/lib/net
	$(MAKE) -C $(CIRCLEHOME)/addon/SDCard
	$(MAKE) -C $(CIRCLEHOME)/addon/fatfs
	$(MAKE) -C $(CIRCLEHOME)/addon/wlan
	$(MAKE) -C $(CIRCLEHOME)/addon/wlan/hostap/wpa_supplicant -f Makefile.circle
	$(MAKE) -C $(CIRCLEHOME)/lib/sound

# -------------------------------------------------------------------------
# Compilation rules
# -------------------------------------------------------------------------
$(BUILD_DIR)/src/%.o: src/%.cpp
	@mkdir -p $(@D)
	@echo "  CPP   $@"
	@$(CPP) $(APP_CPPFLAGS) -MMD -MP -c -o $@ $<

$(BUILD_DIR)/src/%.o: src/%.c
	@mkdir -p $(@D)
	@echo "  CC    $@"
	@$(CC) $(APP_CFLAGS) -MMD -MP -c -o $@ $<

-include $(wildcard $(BUILD_DIR)/src/*.d)

$(BUILD_DIR)/client/%.o: $(YQ2_SRC)/%.c
	@mkdir -p $(@D)
	@echo "  Q2CL  $@"
	@$(CC) $(Q2_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/game/%.o: $(YQ2_SRC)/%.c
	@mkdir -p $(@D)
	@echo "  Q2GM  $@"
	@$(CC) $(Q2_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/ref_gles3/%.o: $(YQ2_SRC)/%.c
	@mkdir -p $(@D)
	@echo "  Q2GL  $@"
	@$(CC) $(Q2_GLES3_CFLAGS) -c -o $@ $<

$(BUILD_DIR)/ref_gles3/q2_gl3_circle.o: src/q2_gl3_circle.c
	@mkdir -p $(@D)
	@echo "  CC    $@"
	@$(CC) $(Q2_GLES3_CFLAGS) -I src -Wall -Wextra -Wconversion -Wno-unused-parameter -c -o $@ $<

# Partial-link game and ref_gles3 into isolated relocatable objects, keeping
# ONLY GetGameAPI / GetRefAPI as global symbols (identical to game.so / ref_gles3.so).
$(Q2_GAME_RELOC): $(Q2_GAME_OBJS)
	@mkdir -p $(@D)
	@echo "  RELOC $@"
	@$(LD) -r -o $@.tmp $(Q2_GAME_OBJS)
	@$(OBJCOPY) --keep-global-symbol=GetGameAPI $@.tmp $@
	@rm -f $@.tmp

$(Q2_REFGLES3_RELOC): $(Q2_REFGLES3_OBJS)
	@mkdir -p $(@D)
	@echo "  RELOC $@"
	@$(LD) -r -o $@.tmp $(Q2_REFGLES3_OBJS)
	@$(OBJCOPY) --keep-global-symbol=GetRefAPI $@.tmp $@
	@rm -f $@.tmp

clean-all: clean
	rm -rf $(BUILD_DIR)
