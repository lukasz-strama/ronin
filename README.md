# Ronin

A small 3D game engine written in C23 with a CPU-based renderer.

No OpenGL or Vulkan rendering backend, no editor. Just C, a framebuffer and a simple API. SDL2 takes care of window creation, input and displaying the framebuffer.

**Latest addition: Dynamic lighting**

![Lighting demo](docs/demo_lighting.gif)

## What's in it?

- Software rasterization with perspective-correct texture mapping.
- Multithreaded, tile-based rendering and SIMD.
- OBJ/MTL loading with automatic texture loading.
- Scene management, procedural geometry and entity transformations.
- Camera movement, collisions, gravity and ray casting.
- Frustum culling, backface culling, chunking and early Z-rejection.
- Unlit, Flat, Gouraud and Phong shading.
- Colored ambient, directional, point and spot lighting with Blinn-Phong highlights.
- Configurable rendering resolution independent of window size.
- Fog, 2D drawing and text rendering.
- A descriptive C API with no unnecessary abstractions.

## Getting started

Here's a spinning cube:

```c
#include "ronin.h"

int main(void)
{
    RoninEngine *engine = roninCreateEngine(NULL);
    if (!engine)
        return 1;

    RoninModel *cube = roninCreateCubeModel(engine, 1.0f);
    RoninEntityId entity = roninCreateEntityFromModel(
        engine, cube, (Vec3){0, 0, 5}, 1.0f);

    if (entity == RONIN_INVALID_ENTITY_ID)
    {
        roninDestroyEngine(engine);
        return 1;
    }

    roninSetEntityRotationSpeed(engine, entity, (Vec3){0, 1, 0});

    while (roninIsWindowOpen(engine))
    {
        roninBeginFrame(engine);
        roninPollInputEvents(engine);
        roninUpdateScene(engine, roninGetFrameDeltaTime(engine));

        if (!roninIsWindowOpen(engine) || !roninRenderFrame(engine))
            break;
    }

    roninDestroyEngine(engine);
    return 0;
}
```

![Spinning cube](docs/demo_cube.gif)

Want to add some lighting?

```c
roninSetShadingMode(engine, RONIN_SHADING_PHONG);

RoninLightId light = roninCreatePointLight(engine, (Vec3){0, 3, 5});

roninSetLightColor(engine, light, 0xFFFF8800);
roninSetLightIntensity(engine, light, 2.0f);
roninSetLightRange(engine, light, 10.0f);
```

Or load an entire map?

```c
roninLoadWorldGeometryFromFile(engine, "assets/map.obj");
```

Ronin loads the geometry, materials and textures, and takes care of spatial partitioning and world collisions. No custom asset conversion required. Just export an OBJ from Blender and load it.

The API is meant to be explored by reading [ronin.h](src/ronin.h) from top to bottom. Start there.

## Building

You'll need GCC with C23 support, SDL2 development files, Make and pkg-config. Make downloads `stb_image` on the first build.

```sh
make                 # Build the demo
make run             # Run the demo
make run-minimal     # Run the minimal example
make libronin.a      # Build the static library
```

To build your own application:

```sh
gcc -std=c23 -Isrc game.c libronin.a \
    $(pkg-config --cflags --libs sdl2) -lm -pthread -o game
```

### Dependencies

| Used by | Library |
| --- | --- |
| Engine | [SDL2](https://github.com/libsdl-org/SDL/tree/SDL2) from the system, [stb_image 2.30](https://github.com/nothings/stb/tree/6b5799bae8a1fe3792691ef4b72ae26434c3e799) |
| Inspectable demo | [cJSON 1.7.19](https://github.com/DaveGamble/cJSON/tree/c859b25da02955fef659d658b8f324b5cde87be3) |
| Inspector | [CPPFX 0.38.0](https://github.com/OryginalnaNazwa/CPPFX/tree/8dd4a31b7022ec4b03dfb08fd31de5dfad11b6b5), [raylib 6.0](https://github.com/raysan5/raylib/tree/dbc56a87da87d973a9c5baa4e7438a9d20121d28) with its bundled [GLFW](https://github.com/glfw/glfw), [nlohmann/json 3.12.0](https://github.com/nlohmann/json/tree/55f93686c01528224f448c19128836e7df245f72) |

The engine also links the system math and POSIX threads libraries. The build downloads source dependencies at pinned revisions. You'll need curl or wget for the base build, curl for the inspectable demo, and a C++23 compiler, CMake 3.23 or newer, Git, and the Linux desktop development libraries required by raylib for the Inspector.

## Ronin Inspector

The Inspector ships with an embedded Latin subset of Iosevka Nerd Font Mono (Iosevka 33.2.1, [Nerd Fonts 3.4.0](https://github.com/ryanoasis/nerd-fonts/tree/v3.4.0/patched-fonts/Iosevka)), under the [SIL Open Font License](tools/inspector/fonts/OFL-Iosevka.md).

Ronin Inspector is a separate Linux window for poking at the running demo. Move the camera, edit entities and lights, change renderer settings, load maps, watch frame timings, or use the demo console without leaving the Inspector. The demo still draws the scene in its own window.

From the repository root, run `make run-inspectable` in one terminal and `make run-inspector` in another. The Inspector connects automatically over a local Unix socket. Use `make inspector` if you just want to build it.

![Ronin Inspector](docs/inspector.png)

## Examples

- [minimal.c](examples/minimal.c) — a good place to start.
- [demo.c](examples/demo.c) — a more complete example with FPS controls, map loading, collisions, projectiles, menus and a developer console.

Press `~` in the demo to open the console. You can load maps, place lights, switch shading modes, change the resolution and mess around with rendering settings without restarting the application.

Type `help` to see what's available.

## Status

Still a work in progress. There's plenty left to do, both in terms of features and performance.

## Credits

- Maps: [Sauerbraten Game Maps](https://github.com/Calinou/game-maps-obj).
- Utah Teapot: [Original Dataset](https://graphics.cs.utah.edu/teapot/).

## License

Ronin's source code is licensed under the [MIT License](LICENSE).

Third-party assets and dependencies are subject to their respective licenses.
