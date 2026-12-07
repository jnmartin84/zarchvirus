# Virus for the Dreamcast (KallistiOS).  See README.md.  From the
# repository's root:
#
#   source /opt/toolchains/dc/kos/environ.sh
#   make -f dc/Makefile          build/dc/virus.elf
#   make -f dc/Makefile cdi      build/dc/virus.cdi (with VIRUS.ART on the disc)
#
# The hw rendering backend drawn by the PowerVR (dc/render_pvr.c); sound on
# the AICA (dc/audio_dc.c) instead of src/audio.c; no SDL, no OpenGL.

BUILD := build/dc
MKDCDISC ?= mkdcdisc
GAME ?= .
.DEFAULT_GOAL := $(BUILD)/virus.elf
include host.mk
ART := $(call game_file,VIRUS.ART)

SRC := src/main.c src/hud.c src/poly.c src/text.c src/sound.c src/video.c src/buckets.c \
       src/landscape.c src/models.c \
       src/player.c src/input.c src/title.c \
       src/particles.c src/scanner.c src/score.c src/waves.c \
       src/objects.c src/enemies.c src/gameover.c \
       src/sys.c src/bios_kbd.c src/input_dev.c src/interp.c \
       src/render.c src/render_soft.c src/render_hw.c src/hw_tex.c src/esnd.c src/png.c \
       build/vdata.c build/vars.c \
       dc/main_dc.c dc/platform_dc.c dc/render_pvr.c dc/audio_dc.c
HDR := $(wildcard src/*.h) dc/dc.h build/vdata.h build/vars.h
OBJ := $(patsubst %.c,$(BUILD)/%.o,$(SRC))

CFLAGS := -O2 -DVIRUS_DC -Isrc -Ibuild -I$(BUILD) -Wall -Wno-unused-parameter $(DC_CFLAGS)

$(BUILD)/virus.elf: $(OBJ)
	kos-cc -o $@ $(OBJ) -lm

# the game's main() is called by dc/main_dc.c
$(BUILD)/src/main.o: src/main.c $(HDR) dc/Makefile
	@mkdir -p $(dir $@)
	kos-cc $(CFLAGS) -Dmain=virus_main -c $< -o $@

$(BUILD)/%.o: %.c $(HDR) dc/Makefile
	@mkdir -p $(dir $@)
	kos-cc $(CFLAGS) -c $< -o $@

cdi: $(BUILD)/virus.cdi

$(BUILD)/virus.cdi: $(BUILD)/virus.elf $(ART)
	$(MKDCDISC) -N -n 'Virus' -e $< -f '$(ART)' -o $@

clean:
	rm -rf $(BUILD)

.PHONY: cdi clean
