#include "ronin.h"

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    RoninEngineConfiguration configuration = roninGetDefaultEngineConfiguration();
    configuration.windowTitle = "Hello, Ronin";

    RoninEngine *engine = roninCreateEngine(&configuration);
    if (!engine)
        return 1;

    RoninModel *cube = roninCreateCubeModel(engine, 1.0f);
    if (!cube)
    {
        roninDestroyEngine(engine);
        return 1;
    }

    RoninEntityId entity = roninCreateEntityFromModel(engine, cube, (Vec3){0, 0, 5}, 1.0f);
    if (entity == RONIN_INVALID_ENTITY_ID ||
        !roninSetCameraPosition(engine, (Vec3){2, 2, 0}) ||
        !roninSetCameraTarget(engine, (Vec3){0, 0, 5}))
    {
        roninDestroyEngine(engine);
        return 1;
    }

    int status = 0;
    while (roninIsWindowOpen(engine))
    {
        roninBeginFrame(engine);
        roninPollInputEvents(engine);
        if (roninIsKeyPressed(engine, SDL_SCANCODE_ESCAPE))
            roninRequestWindowClose(engine);
        if (!roninIsWindowOpen(engine))
            break;

        float delta_time = roninGetFrameDeltaTime(engine);
        roninRotateEntity(engine, entity, (Vec3){0, delta_time, 0});
        roninUpdateScene(engine, delta_time);

        if (!roninRenderFrame(engine))
        {
            status = 1;
            break;
        }
    }

    // Ronin owns the cube and entity and releases them with the engine.
    roninDestroyEngine(engine);
    return status;
}
