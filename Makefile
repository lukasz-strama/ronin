# Software Renderer Engine
# C23 + SDL2

CC      = gcc
OPTFLAGS ?= -O3 -flto
CFLAGS  = $(OPTFLAGS) -std=c23 -Wall -Wextra -pedantic -g -march=native -DUSE_SIMD
LDFLAGS = $(OPTFLAGS) $(shell pkg-config --libs sdl2) -lm -lpthread
CFLAGS += $(shell pkg-config --cflags sdl2)
CFLAGS += -I src

TARGET  = engine
LIBRARY = libronin.a

SRC     = src/ronin.c \
          src/core/log.c \
          src/core/camera.c \
          src/core/obj_loader.c \
          src/core/entity.c \
          src/core/level.c \
          src/core/collision_grid.c \
          src/core/chunk.c \
          src/core/threads.c \
          src/math/math.c \
          src/graphics/render.c \
          src/graphics/clip.c \
          src/graphics/texture.c \
          src/graphics/mesh.c \
          src/graphics/hud.c

DEMO_SRC = src/core/console.c

OBJDIR  = build
OBJ     = $(patsubst src/%.c,$(OBJDIR)/%.o,$(SRC))
DEMO_OBJ = $(OBJDIR)/examples/demo.o
DEMO_SUPPORT_OBJ = $(patsubst src/%.c,$(OBJDIR)/%.o,$(DEMO_SRC))
MINIMAL_OBJ = $(OBJDIR)/examples/minimal.o
MINIMAL_TARGET = $(OBJDIR)/examples/minimal

# stb_image 2.30, pinned to an immutable upstream revision.
STB_IMAGE_REV = 6b5799bae8a1fe3792691ef4b72ae26434c3e799
STB_IMAGE_DIR = $(OBJDIR)/deps/stb-$(STB_IMAGE_REV)
STB_IMAGE_URL = https://raw.githubusercontent.com/nothings/stb/$(STB_IMAGE_REV)/stb_image.h
STB_IMAGE_DEST = $(STB_IMAGE_DIR)/stb_image.h

all: demo

demo: $(TARGET)

minimal: $(MINIMAL_TARGET)

run-minimal: $(MINIMAL_TARGET)
	$(abspath $(MINIMAL_TARGET))

$(LIBRARY): $(OBJ) Makefile
	rm -f $@
	$(AR) rcs $@ $(OBJ)

$(TARGET): $(DEMO_OBJ) $(DEMO_SUPPORT_OBJ) $(LIBRARY)
	$(CC) $^ -o $(TARGET) $(LDFLAGS)

$(MINIMAL_TARGET): $(MINIMAL_OBJ) $(LIBRARY)
	$(CC) $^ -o $@ $(LDFLAGS)

$(STB_IMAGE_DEST):
	@echo "Downloading stb_image.h..."
	@mkdir -p $(dir $@)
	@if command -v curl >/dev/null 2>&1; then \
		curl -fsSL "$(STB_IMAGE_URL)" -o "$@.tmp"; \
	elif command -v wget >/dev/null 2>&1; then \
		wget -q "$(STB_IMAGE_URL)" -O "$@.tmp"; \
	else \
		echo "Error: curl or wget is required to download dependencies."; \
		exit 1; \
	fi
	mv "$@.tmp" "$@"

$(OBJDIR)/graphics/texture.o: CFLAGS += -I $(STB_IMAGE_DIR)
$(OBJDIR)/graphics/texture.o: $(STB_IMAGE_DEST)

$(OBJDIR)/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJDIR)/examples/%.o: examples/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

clean:
	rm -rf $(OBJDIR) $(TARGET) $(LIBRARY)

run: $(TARGET)
	./$(TARGET)

$(OBJDIR)/test_floor_culling: tests/test_floor_culling.c $(DEMO_SUPPORT_OBJ) $(LIBRARY)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(OBJDIR)/test_threaded_render: tests/test_threaded_render.c $(DEMO_SUPPORT_OBJ) $(LIBRARY)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

test: $(OBJDIR)/test_floor_culling $(OBJDIR)/test_threaded_render
	./$(OBJDIR)/test_floor_culling
	./$(OBJDIR)/test_threaded_render

$(OBJDIR)/bench_render: tests/bench_render.c $(DEMO_SUPPORT_OBJ) $(LIBRARY)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

bench: $(OBJDIR)/bench_render
	./$(OBJDIR)/bench_render default
	./$(OBJDIR)/bench_render fc4
	./$(OBJDIR)/bench_render curvedm

-include $(OBJ:.o=.d) $(DEMO_OBJ:.o=.d) $(DEMO_SUPPORT_OBJ:.o=.d) $(MINIMAL_OBJ:.o=.d)

.PHONY: all demo minimal run-minimal clean run test bench

# Optional inspector and demo bridge. Default builds do not fetch these dependencies.
# cJSON 1.7.19
CJSON_REV = c859b25da02955fef659d658b8f324b5cde87be3
CJSON_DIR ?= $(OBJDIR)/deps/cjson-$(CJSON_REV)
CJSON_URL = https://raw.githubusercontent.com/DaveGamble/cJSON/$(CJSON_REV)
INSPECTABLE = $(OBJDIR)/ronin-inspectable
BRIDGE_OBJ = $(OBJDIR)/inspectable/bridge.o
INSPECTABLE_DEMO_OBJ = $(OBJDIR)/inspectable/demo.o
INSPECTOR_BUILD ?= $(OBJDIR)/inspector
INSPECTOR_CMAKE_FLAGS ?=

$(CJSON_DIR)/cJSON.c $(CJSON_DIR)/cJSON.h:
	@mkdir -p $(CJSON_DIR)
	curl -fsSL "$(CJSON_URL)/$(@F)" -o "$@.tmp"
	mv "$@.tmp" "$@"

$(OBJDIR)/inspectable/cJSON.o: $(CJSON_DIR)/cJSON.c $(CJSON_DIR)/cJSON.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BRIDGE_OBJ): examples/inspector_bridge/bridge.c $(CJSON_DIR)/cJSON.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I $(CJSON_DIR) -MMD -MP -c $< -o $@

$(INSPECTABLE_DEMO_OBJ): examples/demo.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DRONIN_INSPECTABLE -MMD -MP -c $< -o $@

$(INSPECTABLE): $(INSPECTABLE_DEMO_OBJ) $(BRIDGE_OBJ) $(OBJDIR)/inspectable/cJSON.o $(DEMO_SUPPORT_OBJ) $(LIBRARY)
	$(CC) $^ -o $@ $(LDFLAGS)

inspectable: $(INSPECTABLE)

run-inspectable: $(INSPECTABLE)
	./$(INSPECTABLE)

inspector:
	cmake -S tools/inspector -B $(INSPECTOR_BUILD) -DCMAKE_BUILD_TYPE=Release $(INSPECTOR_CMAKE_FLAGS)
	cmake --build $(INSPECTOR_BUILD) --parallel

run-inspector: inspector
	./$(INSPECTOR_BUILD)/ronin-inspector

-include $(BRIDGE_OBJ:.o=.d) $(INSPECTABLE_DEMO_OBJ:.o=.d)

.PHONY: inspectable run-inspectable inspector run-inspector
