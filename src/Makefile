SRC := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
BRANCH := $(shell git -C $(SRC) branch --show-current)
BUILD ?= $(abspath $(SRC)/../build/$(or $(BRANCH),detached))

ifeq ($(origin CXX),default)
CXX := clang++
endif
PROFDATA ?= llvm-profdata

LIB_SOURCES := types.cpp rules.cpp board.cpp engine.cpp bot.cpp evaluate.cpp movegen.cpp tt.cpp search.cpp \
	forecast.cpp search_context.cpp search_timing.cpp tune.cpp game/replay.cpp \
	solo/runner.cpp solo/opening.cpp selfplay/controller.cpp selfplay/protocol.cpp \
	selfplay/stats.cpp selfplay/client.cpp selfplay/runner.cpp
CMD_SOURCES := main.cpp commands.cpp solo/main.cpp bench.cpp selfplay/main.cpp

IDENTITY := $(BUILD)/generated/build_identity.hpp
PROFILE := $(BUILD)/pgo/profile.profdata

DEBUG_LIB_OBJECTS := $(LIB_SOURCES:%.cpp=$(BUILD)/debug/obj/%.o)
DEBUG_CMD_OBJECTS := $(CMD_SOURCES:%.cpp=$(BUILD)/debug/obj/%.o)
DEBUG_MODULE_OBJECT := $(BUILD)/debug/obj/selfplay/module.o
PGO_LIB_OBJECTS := $(LIB_SOURCES:%.cpp=$(BUILD)/pgo/obj/%.o)
PGO_CMD_OBJECTS := $(CMD_SOURCES:%.cpp=$(BUILD)/pgo/obj/%.o)
RELEASE_LIB_OBJECTS := $(LIB_SOURCES:%.cpp=$(BUILD)/obj/%.o)
RELEASE_CMD_OBJECTS := $(CMD_SOURCES:%.cpp=$(BUILD)/obj/%.o)
RELEASE_MODULE_OBJECT := $(BUILD)/obj/selfplay/module.o


CPPFLAGS := -I$(SRC) -I$(SRC)/game -I$(BUILD)/generated -MMD -MP
CXXFLAGS := -std=c++23 -Wall -Wextra -Wpedantic -fno-exceptions -mavx2 -mbmi2 -mpopcnt -mlzcnt
DEBUG_FLAGS := -O0 -g
RELEASE_FLAGS := -O3 -DNDEBUG
PGO_GENERATE := -fprofile-generate
PGO_USE := -fprofile-use=$(PROFILE) -Werror=profile-instr-out-of-date
MODULE_FLAGS := -fvisibility=hidden -fvisibility-inlines-hidden


MAKEFLAGS += --no-print-directory
.DEFAULT_GOAL := help
.PHONY: help debug release clean FORCE

help:
	@echo "Usage: make <target> [BUILD=dir] [-j N]"
	@echo
	@echo "Targets: debug release clean"
	@echo
	@echo "Output: $(BUILD)"

debug:
	@echo ">>> Building debug executable"
	@$(MAKE) $(BUILD)/debug/lemoni $(BUILD)/debug/bot.so

release: clean
	@echo ">>> Building instrumented executable"
	@$(MAKE) $(BUILD)/pgo/lemoni
	@echo ">>> Running bench"
	@$(MAKE) $(PROFILE)
	@echo ">>> Building release executable"
	@$(MAKE) $(BUILD)/lemoni $(BUILD)/bot.so

clean:
	rm -rf $(BUILD)


$(DEBUG_LIB_OBJECTS): $(BUILD)/debug/obj/%.o: $(SRC)/%.cpp | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEBUG_FLAGS) -fPIC -c $< -o $@

$(DEBUG_CMD_OBJECTS): $(BUILD)/debug/obj/%.o: $(SRC)/%.cpp | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEBUG_FLAGS) -c $< -o $@

$(DEBUG_MODULE_OBJECT): $(SRC)/selfplay/module.cpp | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(DEBUG_FLAGS) -fPIC $(MODULE_FLAGS) -c $< -o $@

$(BUILD)/debug/lemoni: $(DEBUG_CMD_OBJECTS) $(DEBUG_LIB_OBJECTS)
	$(CXX) $(LDFLAGS) $^ -ldl $(LDLIBS) -o $@

$(BUILD)/debug/bot.so: $(DEBUG_MODULE_OBJECT) $(DEBUG_LIB_OBJECTS) $(SRC)/selfplay/module.exports
	$(CXX) $(LDFLAGS) -shared -Wl,--version-script=$(SRC)/selfplay/module.exports \
		$(DEBUG_MODULE_OBJECT) $(DEBUG_LIB_OBJECTS) -ldl $(LDLIBS) -o $@


$(PGO_LIB_OBJECTS): $(BUILD)/pgo/obj/%.o: $(SRC)/%.cpp | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(RELEASE_FLAGS) -fPIC $(PGO_GENERATE) -c $< -o $@

$(PGO_CMD_OBJECTS): $(BUILD)/pgo/obj/%.o: $(SRC)/%.cpp | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(RELEASE_FLAGS) $(PGO_GENERATE) -c $< -o $@

$(BUILD)/pgo/lemoni: $(PGO_LIB_OBJECTS) $(PGO_CMD_OBJECTS)
	$(CXX) -O3 $(PGO_GENERATE) $^ -ldl $(LDLIBS) -o $@

$(PROFILE): $(BUILD)/pgo/lemoni
	rm -rf $(BUILD)/pgo/raw
	LLVM_PROFILE_FILE=$(BUILD)/pgo/raw/workload-%p-%m.profraw $< bench > $(BUILD)/pgo/train.log
	$(PROFDATA) merge -o $@.tmp $(BUILD)/pgo/raw/*.profraw
	mv $@.tmp $@


$(RELEASE_LIB_OBJECTS): $(BUILD)/obj/%.o: $(SRC)/%.cpp $(PROFILE) | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(RELEASE_FLAGS) -fPIC -flto=thin $(PGO_USE) -c $< -o $@

$(RELEASE_CMD_OBJECTS): $(BUILD)/obj/%.o: $(SRC)/%.cpp $(PROFILE) | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(RELEASE_FLAGS) -flto=thin $(PGO_USE) -c $< -o $@

$(RELEASE_MODULE_OBJECT): $(SRC)/selfplay/module.cpp $(PROFILE) | $(IDENTITY)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(RELEASE_FLAGS) -fPIC $(MODULE_FLAGS) -flto=thin $(PGO_USE) -c $< -o $@

$(BUILD)/lemoni: $(RELEASE_CMD_OBJECTS) $(RELEASE_LIB_OBJECTS)
	$(CXX) -O3 -flto=thin $(LDFLAGS) $^ -ldl $(LDLIBS) -o $@

$(BUILD)/bot.so: $(RELEASE_MODULE_OBJECT) $(RELEASE_LIB_OBJECTS) $(SRC)/selfplay/module.exports
	$(CXX) -O3 -flto=thin $(LDFLAGS) -shared -Wl,--version-script=$(SRC)/selfplay/module.exports \
		$(RELEASE_MODULE_OBJECT) $(RELEASE_LIB_OBJECTS) -ldl $(LDLIBS) -o $@


$(IDENTITY): FORCE
	@mkdir -p $(@D)
	@revision=$$(git -C $(SRC) rev-parse HEAD) && \
	printf '#pragma once\n#define LEMONI_BUILD_REVISION "%s"\n#define LEMONI_BOT_REVISION "%s"\n' $$revision $$revision > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

FORCE:

-include $(DEBUG_LIB_OBJECTS:.o=.d) $(DEBUG_CMD_OBJECTS:.o=.d) $(DEBUG_MODULE_OBJECT:.o=.d)
-include $(PGO_LIB_OBJECTS:.o=.d) $(PGO_CMD_OBJECTS:.o=.d)
-include $(RELEASE_LIB_OBJECTS:.o=.d) $(RELEASE_CMD_OBJECTS:.o=.d) $(RELEASE_MODULE_OBJECT:.o=.d)
