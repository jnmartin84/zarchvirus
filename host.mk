# Host-side step shared by Makefile and dc/Makefile: what the port takes
# from your copy of Virus.
#
#   build/vdata.c/.h  the executable's tables, models, fonts and initialised
#                     memory (from VIRUSEGA.EXE)
#   build/vars.c/.h   the game's variables with their initial values (ditto)
#
# GAME is the folder holding the game's files (default: here).

GAME   ?= .
PYTHON ?= python3

# A game file, whatever the case of its name.
game_file = $(or $(shell find '$(GAME)/' -maxdepth 1 -iname '$(1)' 2>/dev/null | head -n 1),$(GAME)/$(1))

EXE := $(call game_file,VIRUSEGA.EXE)

# The tables are read at fixed offsets: other releases' VIRUSEGA.EXE differ.
EXE_SHA1 := efc2dde611e26e0f2fc2e30588f520d223ff1cc3

build/vdata.c: tools/gen_data.py tools/unexepack.py $(EXE)
	@mkdir -p build
	@$(PYTHON) -c 'import hashlib, sys; sys.exit(hashlib.sha1(open(sys.argv[1], "rb").read()).hexdigest() != sys.argv[2])' \
		'$(EXE)' $(EXE_SHA1) || echo "warning: $(EXE) is not the release this port was made from (see README.md)"
	$(PYTHON) -I tools/gen_data.py '$(EXE)' build/vdata.h build/vdata.c

build/vdata.h: build/vdata.c ;

build/vars.c: tools/gen_vars.py tools/unexepack.py $(wildcard tools/vars/*.py) $(EXE)
	@mkdir -p build
	$(PYTHON) -I tools/gen_vars.py '$(EXE)' build

build/vars.h: build/vars.c ;
