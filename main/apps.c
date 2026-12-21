// App registry.
#include <string.h>
#include "apps.h"
#include "os.h"

const app_def_t os_apps[] = {
    {"Files",     "&Files",              &icon16_drive,    &icon32_drive,    app_files,    APP_ON_DESKTOP, MENU_TOP},
    {"Editor",    "&Text Editor",        &icon16_text,     &icon32_text,     app_editor,   0,              MENU_PROGRAMS},
    {"Browser",   "&Web Browser",        &icon16_app,      &icon32_app,      app_browser,  APP_ON_DESKTOP, MENU_PROGRAMS},
    {"Terminal",  "T&erminal",           &icon16_terminal, &icon32_terminal, app_terminal, APP_ON_DESKTOP, MENU_PROGRAMS},
    {"SSH",       "SS&H Client",         &icon16_terminal, &icon32_terminal, app_ssh,      0,              MENU_PROGRAMS},
    {"Sound Recorder", "S&ound Recorder", &icon16_app,     &icon32_app,      app_sound,    0,              MENU_PROGRAMS},
    {"Web Radio", "Web &Radio",          &icon16_app,      &icon32_app,      app_radio,    0,              MENU_PROGRAMS},
    {"IR Remote", "&IR Remote",          &icon16_app,      &icon32_app,      app_ir,       0,              MENU_PROGRAMS},
    {"Simon",     "Si&mon",              &icon16_game,     &icon32_game,     app_simon,    APP_ON_DESKTOP, MENU_GAMES},
    {"Retro-Go",  "&Retro-Go",           &icon16_game,     &icon32_game,     app_retrogo,  APP_ON_DESKTOP, MENU_GAMES},
    {"Badge",     "&Badge LEDs and Sensors", &icon16_computer, &icon32_computer, app_badge, 0,              MENU_SYSTEM},
    {"System",    "System &Information", &icon16_computer, &icon32_computer, app_system,   0,              MENU_SYSTEM},
    {"Tasks",     "T&asks",              &icon16_tasks,    &icon32_tasks,    app_tasks,    0,              MENU_SYSTEM},
    {"USB Drive", "&USB Drive",          &icon16_drive,    &icon32_drive,    app_usbdrive, 0,              MENU_SYSTEM},
    {"Benchmark", "Ben&chmark",          &icon16_tasks,    &icon32_tasks,    app_bench,    0,              MENU_SYSTEM},
    {"Gallery",   "&Widget Gallery",     &icon16_app,      &icon32_app,      app_gallery,  0,              MENU_SYSTEM},
    {"Settings",  "&Settings",           &icon16_settings, &icon32_settings, app_settings, APP_ON_DESKTOP, MENU_SETTINGS},
    {"Communicator", "&Communicator",    &icon16_settings, &icon32_settings, app_buttons,  0,              MENU_SETTINGS},
    {"Network",   "&Network",            &icon16_computer, &icon32_computer, app_network,  0,              MENU_SETTINGS},
    {"Help",      "&Help",               &icon16_help,     &icon32_help,     app_help,     0,              MENU_TOP},
    {"Viewer",    "&Picture Viewer",     &icon16_image,    &icon32_image,    app_viewer,   APP_HIDDEN,     MENU_TOP},
};
const int os_app_count = sizeof(os_apps) / sizeof(os_apps[0]);

void app_launch(int idx, const char *arg)
{
    if (idx >= 0 && idx < os_app_count) os_apps[idx].launch(arg);
}

void app_launch_name(const char *name, const char *arg)
{
    for (int i = 0; i < os_app_count; i++) {
        if (!strcmp(os_apps[i].name, name)) { os_apps[i].launch(arg); return; }
    }
}
