# Ronin

A small 3D game engine written in C23 with a CPU-based renderer.

No OpenGL or Vulkan rendering backend, no editor. Just C, a framebuffer and a simple API. SDL2 takes care of window creation, input and displaying the framebuffer.

**Latest addition: dynamic lighting.**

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

You'll need GCC with C23 support, SDL2, Make and pkg-config. The only other external library is `stb_image`, downloaded automatically during the build.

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