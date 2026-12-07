# Virus, native port: the desktop version (SDL2 + OpenGL).  See README.md.
#
#   make          build/virus
#   make clean
#
# The Dreamcast version: dc/Makefile.

CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter

SDL_CFLAGS := $(shell sdl2-config --cflags)
SDL_LIBS   := $(shell sdl2-config --libs)
ifeq ($(shell uname),Darwin)
GL_LIBS    := -framework OpenGL
else
GL_LIBS    := -lGL
endif

# The game (decompiled) and the platform layer.
GAME_SRC := src/main.c src/hud.c src/poly.c src/text.c src/sound.c src/video.c src/buckets.c \
            src/landscape.c src/models.c \
            src/player.c src/input.c src/title.c \
            src/particles.c src/scanner.c src/score.c src/waves.c \
            src/objects.c src/enemies.c src/gameover.c
PORT_SRC := src/sys.c src/audio.c src/bios_kbd.c src/input_dev.c src/interp.c \
            src/render.c src/render_soft.c src/render_hw.c src/render_gl.c src/hw_tex.c src/esnd.c \
            src/platform_sdl.c src/png.c
GEN      := build/vdata.c build/vars.c
HDR      := $(wildcard src/*.h) build/vdata.h build/vars.h

all: build/virus

include host.mk

build/virus: $(GAME_SRC) $(PORT_SRC) $(GEN) $(HDR)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -Isrc -Ibuild -o $@ $(GAME_SRC) $(PORT_SRC) $(GEN) $(SDL_LIBS) $(GL_LIBS) -lm

clean:
	rm -rf build

.PHONY: all clean
