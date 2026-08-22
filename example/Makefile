# fdv64 example ROM.
#
#   make            -> example.z64
#   make assets     -> re-encode assets/elyan.{fdv,wav64} from SRC_VIDEO
#
# You need a libdragon toolchain. Point N64_INST at it — the directory that
# contains n64.mk and mips64-elf/. On a stock libdragon install that is
# /opt/libdragon or wherever you ran ./build.sh.
#
#   make N64_INST=/opt/libdragon
#
# Many boxes export a stale N64_INST, so this Makefile checks that the path it
# is given actually contains an n64.mk before trusting it, and says so loudly
# rather than failing on a missing include three lines later.
N64_INST ?= /opt/libdragon
ifeq ($(wildcard $(N64_INST)/n64.mk),)
  $(warning N64_INST=$(N64_INST) has no n64.mk in it.)
  $(warning Set it to your libdragon install: make N64_INST=/path/to/libdragon)
  $(error cannot find libdragon)
endif

BUILD_DIR = build
# APPENDED, never assigned: `make CFLAGS=...` would discard everything n64.mk set.
CFLAGS += $(EXTRA)
SRC_VIDEO ?= /home/scott/legend-of-elya-genesis/train/intro_source.mp4
AUDIOCONV64 ?= $(N64_INST)/bin/audioconv64

HOSTONLY_GOALS = assets clean
GOALS := $(if $(MAKECMDGOALS),$(MAKECMDGOALS),all)
ifneq ($(filter-out $(HOSTONLY_GOALS),$(GOALS)),)
include $(N64_INST)/n64.mk
endif

all: example.z64
.PHONY: all assets clean

example.z64: N64_ROM_TITLE="fdv64 example"

# Objects depend on the Makefile: make does not track compiler flags, and a
# stale object that silently survives a flag change is a whole afternoon.
$(BUILD_DIR)/example.o: example.c ../src/fdv64.h Makefile
$(BUILD_DIR)/fdv64.o:   ../src/fdv64.c ../src/fdv64.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) -c $(CFLAGS) -o $@ ../src/fdv64.c

$(BUILD_DIR)/example.elf: $(BUILD_DIR)/example.o $(BUILD_DIR)/fdv64.o

$(BUILD_DIR)/example.dfs: assets/elyan.fdv assets/elyan.wav64
	@mkdir -p $(BUILD_DIR)/fsroot
	cp assets/elyan.fdv   $(BUILD_DIR)/fsroot/elyan.fdv
	cp assets/elyan.wav64 $(BUILD_DIR)/fsroot/elyan.wav64
	@echo "    [DFS] $@"
	$(N64_MKDFS) $@ $(BUILD_DIR)/fsroot >/dev/null

example.z64: $(BUILD_DIR)/example.dfs

assets:
	AUDIOCONV64=$(AUDIOCONV64) python3 ../tools/fdvenc.py "$(SRC_VIDEO)" assets/elyan \
		--fps 12 --denoise medium --audioconv64 $(AUDIOCONV64)

# `make check` proves YOUR encode decodes on the console exactly as it does on
# the host, and that the video is tracking the audio. It needs an emulator that
# can print the IS-Viewer channel; ares is what this was developed against.
#   make check ARES="flatpak run dev.ares.ares"
ARES ?= flatpak run dev.ares.ares
check: clean-obj
	$(MAKE) EXTRA=-DFDV_EX_SELFTEST
	python3 ../tools/run_rom.py example.z64 $(BUILD_DIR)/check_log.txt FDV_SELFTEST_DONE 600
	python3 ../tools/check_fdv.py assets/elyan.fdv --receipts $(BUILD_DIR)/check_log.txt

clean-obj:
	rm -rf $(BUILD_DIR)/example.o $(BUILD_DIR)/fdv64.o $(BUILD_DIR)/example.elf

clean:
	rm -rf $(BUILD_DIR) example.z64

.PHONY: check clean-obj
