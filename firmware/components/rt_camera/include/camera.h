/* Camera remote (focus / shutter) via opto couplers, active high. */
#pragma once

#include <stdbool.h>

void camera_init(void);
void camera_focus(bool on);
void camera_shutter(bool on);
void camera_release(void);
