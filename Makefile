# tracker-mini-linux — host (x86-64... actually -m32, see ABI) build of tracker-ce
# core, Tracker Mini profile. Compiles ../tracker-ce sources (via an isolated,
# patched git worktree at src-ce) plus src/ (Linux Platform impl).
# tracker-ce itself is never modified.
#
# Include/D sets are split per module (core vs synth) exactly like the firmware
# makefiles: both modules do `#include "config.h"` and rely on -I ordering.

CE      ?= $(abspath ../tracker-ce)
SRC     := $(abspath src-ce)
BUILD   := build
OBJ     := $(BUILD)/obj
BIN     := $(BUILD)/tracker-mini-linux
BRANCH  ?= HEAD
NPROC   ?= $(shell nproc)

PRODUCT := MINI
-include $(SRC)/version.mk

# -m32 + -malign-double: serialized structs in core (strInstrument == 372 bytes)
# embed 32-bit pointers and ARM-aligned int64s; the host ABI must match ARM's AAPCS.
ABI := -m32 -malign-double
COMMON := -g -O0 -MMD $(ABI)
CORE_DEFINES := $(FW_VERSION_DEFINES) \
	-DPLATFORM_IMX -DFEATURE_SYNTH -DTRACKER_MINI -DTRACKER_LINUX -DAUDIO_NULL_IS_SILENCE=1 \
	-DBUILD_TAG_STR=\"$(shell git -C $(SRC) rev-parse --short=7 HEAD 2>/dev/null || echo dev)\"
CORE_INC_DIRS := include config source synth libs libs/Audio libs/ElapsedMillis \
	libs/SerialFlash libs/SPI libs/Audio/utility libs/FT812 libs/fonts libs/NewDisplay \
	interface effector FileManager Exporter AudioEngine libs/Audio/Polyverb \
	AudioEngine/ConstantValues AudioEngine/MasterEnhancer
# polyassert is pulled in via header chains on device; declare it everywhere here
CORE_CXX := -std=gnu++20 -fno-rtti -fno-exceptions -include cstdint \
	-include $(SRC)/core/config/polyassert.h $(COMMON) $(CORE_DEFINES) \
	$(foreach d,$(CORE_INC_DIRS),-I$(SRC)/core/$(d)) \
	-Isrc -I$(SRC)/util/include -I$(SRC)/util/3rdparty -I$(SRC)/synth/include -I$(SRC)/synth-plugin-sdk/include
CORE_C   := -std=gnu11 $(COMMON) $(CORE_DEFINES) \
	$(foreach d,$(CORE_INC_DIRS),-I$(SRC)/core/$(d)) -I$(SRC)/util/include -I$(SRC)/util/3rdparty

# synth module: same -I/-D set as synth/makefile with PLATFORM=IMX PRODUCT=TrackerPlus
SYNTH_DEFINES := -DPRODUCT_TRACKER_PLUS -DTRACKER_LINUX -DFMT_STATIC_THOUSANDS_SEPARATOR="','"
SYNTH_INC_DIRS := include config source tests . ../synth-plugin-sdk/include \
	../util/3rdparty/nanopb 3rdparty ../util/3rdparty ../util/include
SYNTH_CXX := -std=c++20 -fno-rtti -fno-exceptions -include cstdint -Wno-psabi \
	-fsingle-precision-constant -ffast-math $(COMMON) \
	$(SYNTH_DEFINES) $(foreach d,$(SYNTH_INC_DIRS),-I$(SRC)/synth/$(d))
SYNTH_C := -std=gnu11 -fsingle-precision-constant -ffast-math $(COMMON) $(SYNTH_DEFINES) \
	$(foreach d,$(SYNTH_INC_DIRS),-I$(SRC)/synth/$(d)) -I$(SRC)/util/include -I$(SRC)/util/3rdparty

LDLIBS := -lm -lpthread -lX11

# ---- source sets (same file globs as core/makefile and synth/makefile) ----
CORE_CPP := $(filter-out %/bus_route_check.cpp,$(shell find $(SRC)/core/source $(SRC)/core/libs $(SRC)/core/interface \
	$(SRC)/core/effector $(SRC)/core/FileManager $(SRC)/core/Exporter \
	$(SRC)/core/AudioEngine $(SRC)/core/synth -name '*.cpp' 2>/dev/null))
CORE_C_ALL := $(shell find $(SRC)/core/libs -name '*.c' 2>/dev/null)
SYNTH_CPP := $(shell find $(SRC)/synth/source $(SRC)/synth/config -name '*.cpp' 2>/dev/null) \
	$(SRC)/util/source/AudioCS.cpp
SYNTH_CC := $(wildcard $(SRC)/util/3rdparty/fmt/*.cc)
SYNTH_C_ALL := $(wildcard $(SRC)/util/3rdparty/nanopb/*.c) \
	$(shell find $(SRC)/synth/source -name '*.c' 2>/dev/null)
LOCAL := src/main.cpp src/fs.cpp src/eve.cpp src/audio.cpp src/audio_input.cpp

OBJS := $(CORE_CPP:$(SRC)/%.cpp=$(OBJ)/%.o) $(CORE_C_ALL:$(SRC)/%.c=$(OBJ)/%.o) \
	$(SYNTH_CPP:$(SRC)/%.cpp=$(OBJ)/%.o) $(SYNTH_CC:$(SRC)/%.cc=$(OBJ)/%.o) \
	$(SYNTH_C_ALL:$(SRC)/%.c=$(OBJ)/%.o) $(LOCAL:src/%.cpp=$(OBJ)/linux/%.o)
DEPS := $(OBJS:.o=.d)

.PHONY: all run clean prepare
all: prepare $(BIN) build/libchip.so build/libsidechain.so

$(SRC):
	git -C $(CE) worktree prune
	git -C $(CE) worktree add --detach $(SRC) $(BRANCH)

prepare: $(SRC)
	@# apply the portability patchset when the worktree is clean (i.e. not yet applied)
	@if git -C $(SRC) diff --quiet; then git -C $(SRC) apply $(abspath patches/portability.patch); fi

$(BIN): $(OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $(ABI) $(OBJS) $(LDFLAGS) $(LDLIBS) -o $@

# objects must wait for the worktree setup + patchset (fresh builds race otherwise)
$(OBJS): | prepare

$(OBJ)/linux/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CORE_CXX) -c $< -o $@

$(OBJ)/core/%.o: $(SRC)/core/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CORE_CXX) -c $< -o $@

$(OBJ)/core/%.o: $(SRC)/core/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CORE_C) -c $< -o $@

$(OBJ)/synth/%.o: $(SRC)/synth/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(SYNTH_CXX) -c $< -o $@

$(OBJ)/synth/%.o: $(SRC)/synth/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(SYNTH_CXX) -c $< -o $@

$(OBJ)/synth/%.o: $(SRC)/synth/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SYNTH_C) -c $< -o $@

$(OBJ)/util/%.o: $(SRC)/util/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(SYNTH_CXX) -c $< -o $@

$(OBJ)/util/%.o: $(SRC)/util/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(SYNTH_CXX) -c $< -o $@

$(OBJ)/util/%.o: $(SRC)/util/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SYNTH_C) -c $< -o $@

run: $(BIN)
	./$(BIN) SD

clean:
	rm -rf $(BUILD)

-include $(DEPS)

# standalone renderer harness (Phase 1): glyph geometry vs the chip
test-eve: $(OBJ)/linux/test_eve.o $(OBJ)/linux/eve.o $(OBJ)/core/libs/NewDisplay/CompressionRLE.o $(OBJ)/core/libs/fonts/RobotoMono-Regular_12_L4.o
	@mkdir -p $(dir $(BIN))
	$(CXX) $(ABI) $^ $(LDLIBS) -o $(BUILD)/test-eve
	./$(BUILD)/test-eve /tmp/eve-test.bmp

# native CHIP engine shared library (loaded via dlopen by PsynLoader)
build/libchip.so: src/psyn_native_chip.cpp
	@mkdir -p build
	g++ -m32 -std=gnu++20 -fno-rtti -fno-exceptions -include cstdint -g -O0 -shared -fPIC \
	  -Isrc -Isrc-ce/synth/include -Isrc-ce/synth-plugin-sdk/include -Isrc-ce/util/include -Isrc-ce/util/3rdparty \
	  src/psyn_native_chip.cpp -o build/libchip.so 2>&1 | grep -v "warning:" || true

# native SIDECHAIN engine shared library (loaded via dlopen by PsynLoader)
build/libsidechain.so: src/psyn_native_sidechain.cpp
	@mkdir -p build
	g++ -m32 -std=gnu++20 -fno-rtti -fno-exceptions -include cstdint -g -O0 -shared -fPIC \
	  -Isrc -Isrc-ce/synth/include -Isrc-ce/synth-plugin-sdk/include -Isrc-ce/util/include -Isrc-ce/util/3rdparty \
	  src/psyn_native_sidechain.cpp -o build/libsidechain.so 2>&1 | grep -v "warning:" || true
