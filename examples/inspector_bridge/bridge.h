#ifndef RONIN_INSPECTOR_BRIDGE_H
#define RONIN_INSPECTOR_BRIDGE_H

#include "core/console.h"

void inspector_start(Console *console);
void inspector_stop(Console *console);
void inspector_poll(Console *console, CommandContext *context, bool *frustum);
void inspector_frame(double frame_ms, double update_ms, double render_ms, double present_ms);

#endif
