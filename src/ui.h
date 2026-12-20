#pragma once
#include "engine.h"
#include <stdbool.h>

enum ui_color_id {
    UI_BG = 0,
    UI_PANEL = 1,
    UI_WHITE = 2,
    UI_MUTED = 3,
    UI_CYAN = 4,
    UI_GREEN = 5,
    UI_AMBER = 6,
    UI_RED = 7
};

enum ui_key_code {
    UI_KEY_UP = 256,
    UI_KEY_DOWN = 257,
    UI_KEY_RIGHT = 258,
    UI_KEY_LEFT = 259
};

struct ui_fb_info {
    unsigned char *base;
    unsigned xres, yres, xoff, yoff, pitch;
    unsigned r_shift, g_shift, b_shift;
};

bool ui_open(void);
bool ui_is_open(void);
bool ui_fb_info_get(struct ui_fb_info *out);
void ui_fb_invalidate(void);
void ui_screen(const char *title, const char *hint);
void ui_bar(int y, int x, int n, enum ui_color_id bg);
__attribute__((format(printf, 4, 5)))
void ui_label(int y, int x, enum ui_color_id fg, const char *fmt, ...);
void ui_present(void);
int ui_key(int ms);
int ui_raw_key(int ms);
const char *ui_choose(bool *automatic, unsigned *seconds);
void ui_progress(const char *phase);
void ui_tick(unsigned elapsed, unsigned total, bool known, int64_t temp);
void ui_telemetry_tick(unsigned elapsed, unsigned total, const struct telemetry_sample *s);
void ui_storage_tick(const char *dev, unsigned done, unsigned total, int temp_c);
void ui_results(const struct assessment *a, const char *mode, bool automatic);
bool ui_test_cancel(void);
void ui_flush_input(void);
