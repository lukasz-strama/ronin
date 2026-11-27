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

STB_IMAGE_URL = https://raw.githubusercontent.com/nothings/stb/master/stb_image.h
STB_IMAGE_DEST = src/graphics/stb_image.h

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
		curl -sL $(STB_IMAGE_URL) -o $@; \
	elif command -v wget >/dev/null 2>&1; then \
		wget -q $(STB_IMAGE_URL) -O $@; \
	else \
		echo "Error: curl or wget is required to download dependencies."; \
		exit 1; \
	fi

$(OBJDIR)/%.o: src/%.c $(STB_IMAGE_DEST) Makefile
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
