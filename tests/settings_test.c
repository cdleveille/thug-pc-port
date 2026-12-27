/* The settings file and the automatic aspect ratio (src/ui/settings.c).
 * argv[1]: a scratch directory for the file. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "settings.h"

void xbox_InputSetRumbleScale(float scale) { (void)scale; }
void xbox_ApuSetVolume(float gain) { (void)gain; }

static int s_failed;
#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); s_failed = 1; } } while (0)

static void put_env(const char *name, const char *value)
{
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static int shape(int w, int h, const char *name)
{
    return !strcmp(thug_aspect_name(thug_aspect_for_display(w, h)), name);
}

static void write_file(const char *text)
{
    FILE *f = fopen(thug_settings_path(), "w");
    CHECK(f != NULL);
    if (f) {
        fputs(text, f);
        fclose(f);
    }
    put_env("THUG_ASPECT", "");        /* what an earlier load exported */
    put_env("THUG_RES_SCALE", "");
}

int main(int argc, char **argv)
{
    char line[256];
    int found = 0;
    FILE *f;

    if (argc < 2)
        return 2;
    put_env("XDG_CONFIG_HOME", argv[1]);
    put_env("APPDATA", argv[1]);
    put_env("THUG_WIDESCREEN", "");

    CHECK(shape(1920, 1080, "16:9") && shape(3840, 2160, "16:9") && shape(1366, 768, "16:9"));
    CHECK(shape(3440, 1440, "16:9") && shape(5120, 1440, "16:9") && shape(2560, 1080, "16:9"));
    CHECK(shape(1920, 1200, "16:10") && shape(1280, 800, "16:10") && shape(2256, 1504, "16:10"));
    CHECK(shape(1024, 768, "4:3") && shape(1280, 1024, "4:3"));
    CHECK(shape(1080, 1920, "16:9") && shape(0, 0, "16:9"));

    /* A first start: native, and the monitor's shape. */
    CHECK(g_thug_settings.aspect_auto && g_thug_settings.res_scale == 0.0f);
    thug_settings_set_display_aspect(1.6f);
    CHECK(fabsf(g_thug_settings.aspect - 1.6f) < 0.001f);
    CHECK(thug_settings_save() == 0);
    f = fopen(thug_settings_path(), "r");
    while (f && fgets(line, sizeof line, f))
        found |= !strcmp(line, "aspect_ratio = auto\n");
    if (f)
        fclose(f);
    CHECK(found);

    /* A chosen shape stays, whatever the monitor; older files count. */
    write_file("aspect_ratio = 4:3\nresolution_scale = 2.25\n");
    thug_settings_load();
    thug_settings_set_display_aspect(1.6f);
    CHECK(!g_thug_settings.aspect_auto && !thug_aspect_is_wide(g_thug_settings.aspect));
    CHECK(g_thug_settings.res_scale == 2.25f);
    thug_settings_reset();
    CHECK(g_thug_settings.aspect_auto && fabsf(g_thug_settings.aspect - 1.6f) < 0.001f);
    write_file("widescreen = 0\n");
    thug_settings_load();
    CHECK(!g_thug_settings.aspect_auto && !thug_aspect_is_wide(g_thug_settings.aspect));
    write_file("aspect_ratio = auto\n");
    thug_settings_load();
    CHECK(g_thug_settings.aspect_auto && fabsf(g_thug_settings.aspect - 1.6f) < 0.001f);

    /* The flipped camera: off unless asked for, kept in the file, and off
     * again with the defaults. */
    CHECK(!g_thug_settings.flip_camera_x);
    put_env("THUG_FLIP_CAMERA_X", "");
    write_file("flip_camera_left_right = 1\n");
    thug_settings_load();
    CHECK(g_thug_settings.flip_camera_x == 1);
    CHECK(thug_settings_save() == 0);
    found = 0;
    f = fopen(thug_settings_path(), "r");
    while (f && fgets(line, sizeof line, f))
        found |= !strcmp(line, "flip_camera_left_right = 1\n");
    if (f)
        fclose(f);
    CHECK(found);
    thug_settings_reset();
    CHECK(!g_thug_settings.flip_camera_x);

    if (!s_failed)
        puts("settings: ok");
    return s_failed;
}
