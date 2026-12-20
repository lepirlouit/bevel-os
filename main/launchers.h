// The Communicator's colour buttons as program launchers (launchers.c).
#pragma once
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include "input.h"

#define LAUNCHERS 6   // F1..F6: red, orange, yellow, green, blue, purple

typedef struct { const char *name; uint8_t r, g, b; uint8_t c222; } launcher_colour_t;
extern const launcher_colour_t launcher_colours[LAUNCHERS];

bool launcher_key(const event_t *e);       // a colour button nobody else used: true if it launched
void launcher_flash(int i);                // the LANA LED in colour i for a moment
const char *launcher_app(int i);
void launcher_set_app(int i, const char *name);
bool launchers_setting(const char *key, const char *val);   // settings.ini line; true if it was ours
void launchers_save(FILE *f);
