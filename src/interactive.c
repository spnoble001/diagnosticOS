#include "interactive.h"
#include "engine.h"
#include "export.h"
#include "output.h"
#include "ui.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/input.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

void interactive_init(struct interactive_report *r)
{
    if (!r) return;
    *r = (struct interactive_report){
        .display = UNAVAILABLE,
        .keyboard = UNAVAILABLE,
        .pointer = UNAVAILABLE,
        .ports = UNAVAILABLE,
        .camera = UNAVAILABLE,
        .status = UNAVAILABLE
    };
}

enum status interactive_eval(struct interactive_report *r)
{
    if (!r) return UNAVAILABLE;
    enum status checks[5] = {r->display, r->keyboard, r->pointer, r->ports, r->camera};
    r->passed_count = 0;
    r->failed_count = 0;
    r->skipped_count = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (checks[i] == PASS) ++r->passed_count;
        else if (checks[i] == FAIL) ++r->failed_count;
        else ++r->skipped_count;
    }
    if (r->failed_count > 0) r->status = FAIL;
    else if (r->passed_count == 5) r->status = PASS;
    else r->status = UNAVAILABLE;
    return r->status;
}

static inline int clamp_u8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

uint32_t interactive_yuyv_to_rgb32(uint8_t y, uint8_t u, uint8_t v,
                                   unsigned r_sh, unsigned g_sh, unsigned b_sh)
{
    int c = (int)y - 16;
    int d = (int)u - 128;
    int e = (int)v - 128;
    int r = clamp_u8((298 * c + 409 * e + 128) >> 8);
    int g = clamp_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
    int b = clamp_u8((298 * c + 516 * d + 128) >> 8);
    return ((uint32_t)r << r_sh) | ((uint32_t)g << g_sh) | ((uint32_t)b << b_sh);
}

bool interactive_frame_luma_ok(const uint8_t *yuyv, size_t bytes)
{
    if (!yuyv || bytes < 16) return false;
    uint8_t lo = 255, hi = 0;
    uint64_t sum = 0, count = 0;
    size_t step = bytes > 65536 ? 32 : 2;
    if (step & 1u) ++step;
    for (size_t i = 0; i < bytes; i += step) {
        uint8_t y = yuyv[i];
        if (y < lo) lo = y;
        if (y > hi) hi = y;
        sum += y;
        ++count;
    }
    if (!count) return false;
    uint64_t avg = sum / count;
    /* Non-black image with either real scene contrast or visible brightness. */
    return (hi - lo) >= 12 || avg >= 20;
}

static bool test_bit(const unsigned long *bits, unsigned bit)
{
    return (bits[bit / (sizeof(unsigned long) * 8u)] &
            (1UL << (bit % (sizeof(unsigned long) * 8u)))) != 0;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool read_line_trim(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || !cap) return false;
    buf[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)cap, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static enum status ask_verdict(const char *title, const char *summary)
{
    usleep(150000);
    ui_flush_input();
    for (;;) {
        ui_screen(title, "P  Pass      F  Fail      S  Skip");
        ui_label(8, 4, UI_CYAN, "OPERATOR VERDICT");
        ui_label(10, 4, UI_WHITE, "%s", summary);
        ui_bar(14, 4, 20, UI_GREEN);
        ui_label(14, 7, UI_BG, "P   Mark PASS");
        ui_bar(14, 27, 20, UI_RED);
        ui_label(14, 30, UI_BG, "F   Mark FAIL");
        ui_bar(14, 50, 20, UI_PANEL);
        ui_label(14, 53, UI_WHITE, "S   Skip check");
        int k = ui_key(-1);
        if (k < 0) return UNAVAILABLE;
        if (k == 'p') return PASS;
        if (k == 'f') return FAIL;
        if (k == 's') return UNAVAILABLE;
    }
}

/* =========================================================================
 * 1. DISPLAY TEST (Full-screen RGB / White / Black / Gradient / Grid)
 * ========================================================================= */
static void draw_display_pattern(const struct ui_fb_info *fb, unsigned idx)
{
    static const uint32_t solids[5] = {0xff0000u, 0x00ff00u, 0x0000ffu, 0xffffffu, 0x000000u};
    for (unsigned y = 0; y < fb->yres; ++y) {
        uint32_t *row = (uint32_t *)(fb->base + (fb->yoff + y) * fb->pitch) + fb->xoff;
        if (idx < 5) {
            uint32_t c = solids[idx];
            uint32_t px = (((c >> 16) & 255u) << fb->r_shift) |
                          (((c >> 8) & 255u) << fb->g_shift) |
                          ((c & 255u) << fb->b_shift);
            for (unsigned x = 0; x < fb->xres; ++x) row[x] = px;
        } else if (idx == 5) {
            /* Horizontal gradient in 4 bands: Gray, Red, Green, Blue. */
            unsigned band = (y * 4u) / (fb->yres ? fb->yres : 1u);
            for (unsigned x = 0; x < fb->xres; ++x) {
                uint32_t v = (x * 255u) / (fb->xres > 1 ? fb->xres - 1u : 1u);
                uint32_t r = (band == 0 || band == 1) ? v : 0;
                uint32_t g = (band == 0 || band == 2) ? v : 0;
                uint32_t b = (band == 0 || band == 3) ? v : 0;
                row[x] = (r << fb->r_shift) | (g << fb->g_shift) | (b << fb->b_shift);
            }
        } else {
            /* White border + 64px alignment grid on dark background. */
            uint32_t wh = (255u << fb->r_shift) | (255u << fb->g_shift) | (255u << fb->b_shift);
            uint32_t gr = (80u << fb->r_shift) | (100u << fb->g_shift) | (120u << fb->b_shift);
            bool border_y = (y == 0 || y + 1 == fb->yres);
            bool grid_y = (y % 64u) == 0;
            for (unsigned x = 0; x < fb->xres; ++x) {
                bool border_x = (x == 0 || x + 1 == fb->xres);
                bool grid_x = (x % 64u) == 0;
                row[x] = (border_x || border_y) ? wh : ((grid_x || grid_y) ? gr : 0u);
            }
        }
    }
}

static void run_display_test(struct interactive_report *r)
{
    static const char *names[7] = {
        "Solid Red", "Solid Green", "Solid Blue", "Solid White",
        "Solid Black", "RGB / Grayscale Gradient", "Border & Alignment Grid"
    };
    struct ui_fb_info fb = {0};
    bool has_fb = ui_fb_info_get(&fb);
    r->display_fb = has_fb;

    ui_screen("Interactive 1/5  /  Display", "Enter / Space  Start patterns      S  Skip");
    ui_label(6, 4, UI_CYAN, "LCD / PIXEL / BACKLIGHT CHECK");
    ui_label(8, 4, UI_WHITE, "Cycles 7 full-screen patterns: Red, Green, Blue, White, Black, Gradient, Grid.");
    ui_label(10, 4, UI_MUTED, "Inspect for dead/stuck pixels, lines, color tint or backlight bleed.");
    if (has_fb)
        ui_label(12, 4, UI_GREEN, "Framebuffer: 32-bit truecolor (%ux%u)", fb.xres, fb.yres);
    else
        ui_label(12, 4, UI_AMBER, "Framebuffer unavailable (VT fallback)");
    ui_label(15, 4, UI_WHITE, "Keys: Space/Right Next | Left Prev | P Pass | F Fail | S Skip");
    int k = ui_key(-1);
    if (k < 0 || k == 's' || k == 27) {
        r->display = UNAVAILABLE;
        return;
    }

    unsigned idx = 0, seen_mask = 0;
    enum status verdict = UNAVAILABLE;
    bool decided = false;
    while (!decided) {
        seen_mask |= (1u << idx);
        if (has_fb) {
            draw_display_pattern(&fb, idx);
            k = ui_raw_key(-1);
        } else {
            ui_screen("Interactive 1/5  /  Display", "Space/Right Next   Left Prev   P Pass   F Fail   S Skip");
            ui_label(10, 4, UI_CYAN, "Pattern %u/7: %s", idx + 1u, names[idx]);
            k = ui_key(-1);
        }
        if (k < 0 || k == 's' || k == 27) { verdict = UNAVAILABLE; decided = true; }
        else if (k == 'p') { verdict = PASS; decided = true; }
        else if (k == 'f') { verdict = FAIL; decided = true; }
        else if (k == UI_KEY_LEFT) { if (idx > 0) --idx; }
        else if (k == ' ' || k == '\r' || k == UI_KEY_RIGHT) {
            if (idx + 1u < 7u) ++idx;
            else {
                ui_fb_invalidate();
                verdict = ask_verdict("Interactive 1/5  /  Display",
                                      "All 7 display patterns viewed. Did the screen pass without defects?");
                decided = true;
            }
        }
    }
    ui_fb_invalidate();
    unsigned viewed = 0;
    for (unsigned i = 0; i < 7u; ++i)
        if (seen_mask & (1u << i)) ++viewed;
    r->display_patterns = viewed;
    r->display = verdict;
}

/* =========================================================================
 * 2. KEYBOARD MATRIX TEST (Direct evdev scancodes + visual QWERTY map)
 * ========================================================================= */
struct key_cell {
    unsigned code;
    int row, col, width;
    const char *label;
};

static const struct key_cell KBD_LAYOUT[] = {
    {KEY_ESC,6,3,3,"ESC"}, {KEY_F1,6,8,3,"F1"}, {KEY_F2,6,12,3,"F2"}, {KEY_F3,6,16,3,"F3"},
    {KEY_F4,6,20,3,"F4"}, {KEY_F5,6,25,3,"F5"}, {KEY_F6,6,29,3,"F6"}, {KEY_F7,6,33,3,"F7"},
    {KEY_F8,6,37,3,"F8"}, {KEY_F9,6,42,3,"F9"}, {KEY_F10,6,46,3,"F10"}, {KEY_F11,6,50,3,"F11"},
    {KEY_F12,6,54,3,"F12"}, {KEY_DELETE,6,59,4,"DEL"},

    {KEY_GRAVE,8,3,3,"`"}, {KEY_1,8,7,3,"1"}, {KEY_2,8,11,3,"2"}, {KEY_3,8,15,3,"3"},
    {KEY_4,8,19,3,"4"}, {KEY_5,8,23,3,"5"}, {KEY_6,8,27,3,"6"}, {KEY_7,8,31,3,"7"},
    {KEY_8,8,35,3,"8"}, {KEY_9,8,39,3,"9"}, {KEY_0,8,43,3,"0"}, {KEY_MINUS,8,47,3,"-"},
    {KEY_EQUAL,8,51,3,"="}, {KEY_BACKSPACE,8,55,6,"BKSP"},

    {KEY_TAB,10,3,4,"TAB"}, {KEY_Q,10,8,3,"Q"}, {KEY_W,10,12,3,"W"}, {KEY_E,10,16,3,"E"},
    {KEY_R,10,20,3,"R"}, {KEY_T,10,24,3,"T"}, {KEY_Y,10,28,3,"Y"}, {KEY_U,10,32,3,"U"},
    {KEY_I,10,36,3,"I"}, {KEY_O,10,40,3,"O"}, {KEY_P,10,44,3,"P"}, {KEY_LEFTBRACE,10,48,3,"["},
    {KEY_RIGHTBRACE,10,52,3,"]"}, {KEY_BACKSLASH,10,56,4,"\\"},

    {KEY_CAPSLOCK,12,3,5,"CAPS"}, {KEY_A,12,9,3,"A"}, {KEY_S,12,13,3,"S"}, {KEY_D,12,17,3,"D"},
    {KEY_F,12,21,3,"F"}, {KEY_G,12,25,3,"G"}, {KEY_H,12,29,3,"H"}, {KEY_J,12,33,3,"J"},
    {KEY_K,12,37,3,"K"}, {KEY_L,12,41,3,"L"}, {KEY_SEMICOLON,12,45,3,";"},
    {KEY_APOSTROPHE,12,49,3,"'"}, {KEY_ENTER,12,53,7,"ENTER"},

    {KEY_LEFTSHIFT,14,3,6,"LSHF"}, {KEY_Z,14,10,3,"Z"}, {KEY_X,14,14,3,"X"}, {KEY_C,14,18,3,"C"},
    {KEY_V,14,22,3,"V"}, {KEY_B,14,26,3,"B"}, {KEY_N,14,30,3,"N"}, {KEY_M,14,34,3,"M"},
    {KEY_COMMA,14,38,3,","}, {KEY_DOT,14,42,3,"."}, {KEY_SLASH,14,46,3,"/"},
    {KEY_RIGHTSHIFT,14,50,6,"RSHF"}, {KEY_UP,14,62,3,"^"},

    {KEY_LEFTCTRL,16,3,5,"LCTL"}, {KEY_LEFTMETA,16,9,4,"WIN"}, {KEY_LEFTALT,16,14,4,"ALT"},
    {KEY_SPACE,16,19,18,"SPACE"}, {KEY_RIGHTALT,16,38,4,"ALT"}, {KEY_RIGHTCTRL,16,43,5,"RCTL"},
    {KEY_LEFT,16,58,3,"<"}, {KEY_DOWN,16,62,3,"v"}, {KEY_RIGHT,16,66,3,">"}
};

static int open_evdev_devices(int *fds, int max_fds, bool want_kbd)
{
    int count = 0;
    DIR *d = opendir("/dev/input");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && count < max_fds) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[64];
        if (snprintf(path, sizeof path, "/dev/input/%s", e->d_name) >= (int)sizeof path)
            continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long ev_bits[(EV_MAX / (sizeof(unsigned long) * 8u)) + 1u] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof ev_bits), ev_bits) < 0) {
            close(fd);
            continue;
        }
        bool match = false;
        if (want_kbd && test_bit(ev_bits, EV_KEY)) {
            unsigned long key_bits[(KEY_MAX / (sizeof(unsigned long) * 8u)) + 1u] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key_bits), key_bits) >= 0 &&
                test_bit(key_bits, KEY_A) && test_bit(key_bits, KEY_SPACE))
                match = true;
        } else if (!want_kbd && (test_bit(ev_bits, EV_REL) || test_bit(ev_bits, EV_ABS))) {
            unsigned long key_bits[(KEY_MAX / (sizeof(unsigned long) * 8u)) + 1u] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key_bits), key_bits) >= 0 &&
                (test_bit(key_bits, BTN_LEFT) || test_bit(key_bits, BTN_TOUCH)))
                match = true;
        }
        if (match) fds[count++] = fd;
        else close(fd);
    }
    closedir(d);
    return count;
}

static void draw_kbd_screen(const uint8_t *state, unsigned tested, unsigned stuck,
                            bool evdev_ok, unsigned last_code)
{
    ui_screen("Interactive 2/5  /  Keyboard", "Press keys to light up green    |    Press ESC twice (or F10) to finish");
    ui_label(4, 3, UI_CYAN, "Keys tested: %u   |   Stuck: %u   |   Input: %s   |   Last code: %u",
             tested, stuck, evdev_ok ? "evdev" : "tty", last_code);
    size_t n = sizeof KBD_LAYOUT / sizeof KBD_LAYOUT[0];
    for (size_t i = 0; i < n; ++i) {
        const struct key_cell *kc = &KBD_LAYOUT[i];
        uint8_t st = kc->code < 512 ? state[kc->code] : 0;
        enum ui_color_id bg = (st & 2u) ? UI_CYAN : (st & 1u) ? UI_GREEN : UI_PANEL;
        enum ui_color_id fg = (st & 3u) ? UI_BG : UI_WHITE;
        ui_bar(kc->row, kc->col, kc->width, bg);
        ui_label(kc->row, kc->col, fg, "%s", kc->label);
    }
    ui_label(19, 3, UI_MUTED, "Legend:  Panel = untested    Cyan = held down    Green = pressed & released");
    ui_label(20, 3, UI_AMBER, "Press ESC twice within 1 second (or F10) when finished testing keys.");
    ui_present();
}

static void run_keyboard_test(struct interactive_report *r)
{
    int fds[16];
    int nfds = open_evdev_devices(fds, 16, true);
    r->kbd_evdev_used = nfds > 0;
    uint8_t state[512] = {0}; /* bit 0: tested, bit 1: currently held */
    unsigned tested = 0, stuck = 0, last_code = 0;

    if (nfds > 0) {
        /* Drain any pending events from menu selection before checking stuck keys. */
        usleep(120000);
        for (int i = 0; i < nfds; ++i) {
            struct input_event ev;
            while (read(fds[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {}
            unsigned long held[(KEY_MAX / (sizeof(unsigned long) * 8u)) + 1u] = {0};
            if (ioctl(fds[i], EVIOCGKEY(sizeof held), held) >= 0) {
                for (unsigned c = 1; c < 256; ++c) {
                    if (test_bit(held, c) && c != KEY_ENTER) {
                        state[c] |= 2u;
                        ++stuck;
                    }
                }
            }
        }
        uint64_t last_esc_ms = 0;
        bool done = false;
        draw_kbd_screen(state, tested, stuck, true, last_code);
        while (!done && nfds > 0) {
            struct pollfd pfds[16];
            bool dead[16] = {0};
            for (int i = 0; i < nfds; ++i) pfds[i] = (struct pollfd){fds[i], POLLIN, 0};
            if (poll(pfds, (nfds_t)nfds, 100) <= 0) continue;
            bool dirty = false;
            for (int i = 0; i < nfds; ++i) {
                if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    dead[i] = true;
                    continue;
                }
                if (!(pfds[i].revents & POLLIN)) continue;
                struct input_event ev;
                for (;;) {
                    ssize_t n = read(fds[i], &ev, sizeof ev);
                    if (n == (ssize_t)sizeof ev) {
                        if (ev.type != EV_KEY || ev.code >= 512) continue;
                        last_code = ev.code;
                        if (ev.value == 1) {
                            state[ev.code] |= 2u;
                            if (!(state[ev.code] & 1u)) {
                                state[ev.code] |= 1u;
                                ++tested;
                            }
                            dirty = true;
                            if (ev.code == KEY_F10) done = true;
                            if (ev.code == KEY_ESC) {
                                uint64_t t = now_ms();
                                if (last_esc_ms && (t - last_esc_ms) <= 1000u) done = true;
                                last_esc_ms = t;
                            } else {
                                last_esc_ms = 0;
                            }
                        } else if (ev.value == 0) {
                            state[ev.code] &= (uint8_t)~2u;
                            dirty = true;
                        }
                    } else if (n == 0) {
                        dead[i] = true;
                        break;
                    } else if (n < 0) {
                        if (errno == EINTR) continue;
                        if (errno != EAGAIN && errno != EWOULDBLOCK) dead[i] = true;
                        break;
                    } else {
                        break;
                    }
                }
            }
            int keep = 0;
            for (int i = 0; i < nfds; ++i) {
                if (dead[i]) {
                    close(fds[i]);
                    dirty = true;
                } else {
                    fds[keep++] = fds[i];
                }
            }
            nfds = keep;
            if (dirty && !done) draw_kbd_screen(state, tested, stuck, nfds > 0, last_code);
        }
        /* Re-count any key still held at exit (excluding ESC/F10). */
        unsigned still_held = 0;
        for (unsigned c = 1; c < 256; ++c)
            if ((state[c] & 2u) && c != KEY_ESC && c != KEY_F10) ++still_held;
        if (still_held > stuck) stuck = still_held;
        for (int i = 0; i < nfds; ++i) close(fds[i]);
    } else {
        /* Fallback TTY capture when evdev is unavailable. */
        uint64_t last_esc_ms = 0;
        draw_kbd_screen(state, tested, 0, false, 0);
        for (;;) {
            int k = ui_key(-1);
            if (k < 0) break;
            if (k == 27) {
                uint64_t t = now_ms();
                if (last_esc_ms && (t - last_esc_ms) <= 1000u) break;
                last_esc_ms = t;
                continue;
            }
            last_esc_ms = 0;
            if (k >= 0 && k < 512 && !(state[k] & 1u)) {
                state[k] |= 1u;
                ++tested;
            }
            draw_kbd_screen(state, tested, 0, false, (unsigned)(k > 0 ? k : 0));
        }
    }

    r->kbd_keys_tested = tested;
    r->kbd_stuck_keys = stuck;
    char msg[96];
    snprintf(msg, sizeof msg, "Tested %u unique keys (stuck=%u). Did all physical keys respond properly?",
             tested, stuck);
    r->keyboard = ask_verdict("Interactive 2/5  /  Keyboard", msg);
}

/* =========================================================================
 * 3. TOUCHPAD / POINTER TEST (evdev REL & ABS multitouch)
 * ========================================================================= */
struct ptr_dev {
    int fd;
    int min_x, max_x;
    int min_y, max_y;
};

static void run_pointer_test(struct interactive_report *r)
{
    int fds[16];
    int nfds = open_evdev_devices(fds, 16, false);
    struct ptr_dev devs[16];
    for (int i = 0; i < nfds; ++i) {
        devs[i] = (struct ptr_dev){.fd = fds[i]};
        struct input_absinfo ax, ay;
        if (ioctl(devs[i].fd, EVIOCGABS(ABS_X), &ax) == 0 && ax.maximum > ax.minimum) {
            devs[i].min_x = ax.minimum; devs[i].max_x = ax.maximum;
        }
        if (ioctl(devs[i].fd, EVIOCGABS(ABS_Y), &ay) == 0 && ay.maximum > ay.minimum) {
            devs[i].min_y = ay.minimum; devs[i].max_y = ay.maximum;
        }
    }

    int box_x = 10, box_y = 7, box_w = 56, box_h = 10;
    int cx = box_w / 2, cy = box_h / 2;
    int rel_acc_x = 0, rel_acc_y = 0;
    bool moved = false, left_ok = false, right_ok = false;
    unsigned events = 0;

    ui_flush_input();
    for (;;) {
        ui_screen("Interactive 3/5  /  Touchpad & Mouse", "P  Pass      F  Fail      S / Esc  Skip");
        ui_label(4, 4, UI_CYAN, "Pointer devices: %d   |   Events: %u   |   Move cursor & click buttons",
                 nfds, events);
        for (int row = 0; row < box_h; ++row)
            ui_bar(box_y + row, box_x, box_w, UI_PANEL);
        ui_label(box_y + cy, box_x + cx, UI_CYAN, "+");

        ui_bar(19, 10, 16, moved ? UI_GREEN : UI_PANEL);
        ui_label(19, 12, moved ? UI_BG : UI_WHITE, "MOVE %s", moved ? "OK" : "..");
        ui_bar(19, 30, 16, left_ok ? UI_GREEN : UI_PANEL);
        ui_label(19, 32, left_ok ? UI_BG : UI_WHITE, "LEFT %s", left_ok ? "OK" : "..");
        ui_bar(19, 50, 16, right_ok ? UI_GREEN : UI_PANEL);
        ui_label(19, 52, right_ok ? UI_BG : UI_WHITE, "RIGHT %s", right_ok ? "OK" : "..");
        ui_present();

        if (nfds > 0) {
            struct pollfd pfds[16];
            bool dead[16] = {0};
            for (int i = 0; i < nfds; ++i) pfds[i] = (struct pollfd){devs[i].fd, POLLIN, 0};
            if (poll(pfds, (nfds_t)nfds, 25) > 0) {
                for (int i = 0; i < nfds; ++i) {
                    if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                        dead[i] = true;
                        continue;
                    }
                    if (!(pfds[i].revents & POLLIN)) continue;
                    struct input_event ev;
                    for (;;) {
                        ssize_t n = read(devs[i].fd, &ev, sizeof ev);
                        if (n == (ssize_t)sizeof ev) {
                            if (ev.type == EV_REL) {
                                if (ev.code == REL_X) {
                                    rel_acc_x += ev.value;
                                    cx += rel_acc_x / 6;
                                    rel_acc_x %= 6;
                                    moved = true; ++events;
                                } else if (ev.code == REL_Y) {
                                    rel_acc_y += ev.value;
                                    cy += rel_acc_y / 10;
                                    rel_acc_y %= 10;
                                    moved = true; ++events;
                                }
                            } else if (ev.type == EV_ABS) {
                                if ((ev.code == ABS_X || ev.code == ABS_MT_POSITION_X) &&
                                    devs[i].max_x > devs[i].min_x) {
                                    cx = (int)(((int64_t)(ev.value - devs[i].min_x) * (box_w - 1)) /
                                               (devs[i].max_x - devs[i].min_x));
                                    moved = true; ++events;
                                } else if ((ev.code == ABS_Y || ev.code == ABS_MT_POSITION_Y) &&
                                           devs[i].max_y > devs[i].min_y) {
                                    cy = (int)(((int64_t)(ev.value - devs[i].min_y) * (box_h - 1)) /
                                               (devs[i].max_y - devs[i].min_y));
                                    moved = true; ++events;
                                }
                            } else if (ev.type == EV_KEY && ev.value == 1) {
                                if (ev.code == BTN_LEFT || ev.code == BTN_TOUCH) { left_ok = true; ++events; }
                                if (ev.code == BTN_RIGHT) { right_ok = true; ++events; }
                            }
                            if (cx < 0) cx = 0;
                            if (cx >= box_w) cx = box_w - 1;
                            if (cy < 0) cy = 0;
                            if (cy >= box_h) cy = box_h - 1;
                        } else if (n == 0) {
                            dead[i] = true;
                            break;
                        } else if (n < 0) {
                            if (errno == EINTR) continue;
                            if (errno != EAGAIN && errno != EWOULDBLOCK) dead[i] = true;
                            break;
                        } else {
                            break;
                        }
                    }
                }
                int keep = 0;
                for (int i = 0; i < nfds; ++i) {
                    if (dead[i]) close(devs[i].fd);
                    else devs[keep++] = devs[i];
                }
                nfds = keep;
            }
        }
        int k = ui_key(25);
        if (k == 'p') { r->pointer = PASS; break; }
        if (k == 'f') { r->pointer = FAIL; break; }
        if (k == 's' || k == 27) { r->pointer = UNAVAILABLE; break; }
    }
    for (int i = 0; i < nfds; ++i) close(devs[i].fd);
    r->pointer_moved = moved;
    r->pointer_left = left_ok;
    r->pointer_right = right_ok;
    r->pointer_events = events;
}

/* =========================================================================
 * 4. LIVE USB-A & USB-C HOTPLUG TEST
 * ========================================================================= */
struct usb_snap {
    char id[16];
    char speed[16];
    char product[48];
};

struct typec_snap {
    char port[16];
    char state[48];
};

static unsigned snapshot_usb(struct usb_snap *out, unsigned cap)
{
    unsigned n = 0;
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < cap) {
        if (e->d_name[0] == '.' || strncmp(e->d_name, "usb", 3) == 0 || strchr(e->d_name, ':'))
            continue;
        char p[128], vid[16], spd[16], prod[48];
        if (snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/idVendor", e->d_name) >= (int)sizeof p ||
            !read_line_trim(p, vid, sizeof vid))
            continue;
        struct usb_snap *s = &out[n++];
        *s = (struct usb_snap){0};
        snprintf(s->id, sizeof s->id, "%.15s", e->d_name);
        if (snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/speed", e->d_name) < (int)sizeof p &&
            read_line_trim(p, spd, sizeof spd))
            snprintf(s->speed, sizeof s->speed, "%.15s", spd);
        else
            snprintf(s->speed, sizeof s->speed, "?");
        if (snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/product", e->d_name) < (int)sizeof p &&
            read_line_trim(p, prod, sizeof prod) && prod[0])
            snprintf(s->product, sizeof s->product, "%.47s", prod);
        else
            snprintf(s->product, sizeof s->product, "USB %s", vid);
    }
    closedir(d);
    return n;
}

static unsigned snapshot_typec(struct typec_snap *out, unsigned cap)
{
    unsigned n = 0;
    DIR *d = opendir("/sys/class/typec");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < cap) {
        if (strncmp(e->d_name, "port", 4) != 0 || strchr(e->d_name, '-')) continue;
        struct typec_snap *s = &out[n++];
        *s = (struct typec_snap){0};
        snprintf(s->port, sizeof s->port, "%.15s", e->d_name);
        char p[128], pr[24] = "?", dr[24] = "?", ori[16] = "?";
        if (snprintf(p, sizeof p, "/sys/class/typec/%s/power_role", e->d_name) < (int)sizeof p)
            read_line_trim(p, pr, sizeof pr);
        if (snprintf(p, sizeof p, "/sys/class/typec/%s/data_role", e->d_name) < (int)sizeof p)
            read_line_trim(p, dr, sizeof dr);
        if (snprintf(p, sizeof p, "/sys/class/typec/%s/orientation", e->d_name) < (int)sizeof p)
            read_line_trim(p, ori, sizeof ori);
        snprintf(s->state, sizeof s->state, "%.14s/%.14s/%.12s", pr, dr, ori);
    }
    closedir(d);
    return n;
}

static void run_ports_test(struct interactive_report *r)
{
    struct usb_snap prev_u[32], cur_u[32];
    struct typec_snap prev_c[8], cur_c[8];
    unsigned prev_un = snapshot_usb(prev_u, 32);
    unsigned prev_cn = snapshot_typec(prev_c, 8);
    r->ports_typec_count = prev_cn;

    char log[10][72];
    unsigned log_n = 0;
    unsigned usb_ev = 0, tc_ev = 0;
    bool usb3 = false;

    ui_flush_input();
    for (;;) {
        ui_screen("Interactive 4/5  /  USB & USB-C Ports", "P  Pass      F  Fail      S / Esc  Skip");
        ui_label(4, 4, UI_CYAN, "Plug a test USB drive / USB-C cable into each port to verify hotplug");
        ui_label(6, 4, UI_WHITE, "USB events: %u (USB3+: %s)   |   Type-C ports: %u (events: %u)",
                 usb_ev, usb3 ? "yes" : "no", r->ports_typec_count, tc_ev);
        for (unsigned i = 0; i < 10; ++i) {
            ui_bar(8 + (int)i, 4, 70, UI_PANEL);
            if (i < log_n) ui_label(8 + (int)i, 5, UI_GREEN, "%s", log[i]);
            else if (i == 0 && log_n == 0)
                ui_label(8, 5, UI_MUTED, "Waiting for USB / Type-C plug or unplug event...");
        }
        ui_present();

        int k = ui_key(200);
        if (k == 'p') { r->ports = PASS; break; }
        if (k == 'f') { r->ports = FAIL; break; }
        if (k == 's' || k == 27) { r->ports = UNAVAILABLE; break; }

        unsigned cur_un = snapshot_usb(cur_u, 32);
        for (unsigned i = 0; i < cur_un; ++i) {
            bool existed = false;
            for (unsigned j = 0; j < prev_un; ++j)
                if (!strcmp(cur_u[i].id, prev_u[j].id)) { existed = true; break; }
            if (!existed) {
                ++usb_ev;
                if (atoi(cur_u[i].speed) >= 5000) usb3 = true;
                char entry[72];
                snprintf(entry, sizeof entry, "+ USB %-8.8s [%.6s Mbps] %.38s",
                         cur_u[i].id, cur_u[i].speed, cur_u[i].product);
                if (log_n < 10) snprintf(log[log_n++], sizeof log[0], "%s", entry);
                else {
                    memmove(log[0], log[1], 9 * sizeof log[0]);
                    snprintf(log[9], sizeof log[0], "%s", entry);
                }
            }
        }
        memcpy(prev_u, cur_u, cur_un * sizeof cur_u[0]);
        prev_un = cur_un;

        unsigned cur_cn = snapshot_typec(cur_c, 8);
        if (cur_cn > r->ports_typec_count) r->ports_typec_count = cur_cn;
        for (unsigned i = 0; i < cur_cn; ++i) {
            bool changed = true;
            for (unsigned j = 0; j < prev_cn; ++j)
                if (!strcmp(cur_c[i].port, prev_c[j].port) &&
                    !strcmp(cur_c[i].state, prev_c[j].state)) { changed = false; break; }
            if (changed) {
                ++tc_ev;
                char entry[72];
                snprintf(entry, sizeof entry, "+ Type-C %-6.10s %.47s", cur_c[i].port, cur_c[i].state);
                if (log_n < 10) snprintf(log[log_n++], sizeof log[0], "%s", entry);
                else {
                    memmove(log[0], log[1], 9 * sizeof log[0]);
                    snprintf(log[9], sizeof log[0], "%s", entry);
                }
            }
        }
        memcpy(prev_c, cur_c, cur_cn * sizeof cur_c[0]);
        prev_cn = cur_cn;
    }
    r->ports_usb_events = usb_ev;
    r->ports_typec_events = tc_ev;
    r->ports_usb3_seen = usb3;
}

/* =========================================================================
 * 5. LIVE WEBCAM TEST (V4L2 UVC YUYV -> direct 32-bit framebuffer preview)
 * ========================================================================= */
static int open_first_v4l2_camera(char *name_out, size_t cap)
{
    for (unsigned idx = 0; idx < 8; ++idx) {
        char dev[32];
        snprintf(dev, sizeof dev, "/dev/video%u", idx);
        int fd = open(dev, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        struct v4l2_capability vcap = {0};
        if (ioctl(fd, VIDIOC_QUERYCAP, &vcap) == 0) {
            uint32_t caps = (vcap.capabilities & V4L2_CAP_DEVICE_CAPS)
                            ? vcap.device_caps : vcap.capabilities;
            if ((caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING)) {
                snprintf(name_out, cap, "%.47s", (const char *)vcap.card);
                return fd;
            }
        }
        close(fd);
    }
    return -1;
}

static void blit_yuyv_preview(const struct ui_fb_info *fb, const uint8_t *yuyv,
                              unsigned sw, unsigned sh, size_t stride)
{
    if (!fb || !yuyv || sw < 2 || !sh || stride < (size_t)sw * 2u ||
        fb->xres < 160 || fb->yres < 160) return;
    unsigned dst_w = fb->xres / 2u;
    unsigned dst_h = (dst_w * sh) / sw;
    if (dst_h > (fb->yres * 55u) / 100u) {
        dst_h = (fb->yres * 55u) / 100u;
        dst_w = (dst_h * sw) / sh;
    }
    if (dst_w < 32 || dst_h < 32) return;
    unsigned x0 = fb->xoff + (fb->xres - dst_w) / 2u;
    unsigned y0 = fb->yoff + (fb->yres - dst_h) / 2u;
    for (unsigned dy = 0; dy < dst_h; ++dy) {
        unsigned sy = (dy * sh) / dst_h;
        const uint8_t *src_row = yuyv + (size_t)sy * stride;
        uint32_t *dst_row = (uint32_t *)(fb->base + (y0 + dy) * fb->pitch) + x0;
        for (unsigned dx = 0; dx < dst_w; ++dx) {
            unsigned sx = (dx * sw) / dst_w;
            unsigned px_pair = sx & ~1u;
            if (px_pair + 2u > sw) px_pair = (sw - 2u) & ~1u;
            size_t pair = (size_t)px_pair * 2u;
            uint8_t y = (sx & 1u) ? src_row[pair + 2] : src_row[pair];
            uint8_t u = src_row[pair + 1];
            uint8_t v = src_row[pair + 3];
            dst_row[dx] = interactive_yuyv_to_rgb32(y, u, v, fb->r_shift, fb->g_shift, fb->b_shift);
        }
    }
}

static void run_camera_test(struct interactive_report *r)
{
    int fd = open_first_v4l2_camera(r->camera_name, sizeof r->camera_name);
    if (fd < 0) {
        r->camera_found = false;
        r->camera = ask_verdict("Interactive 5/5  /  Webcam",
                                "No UVC/V4L2 capture camera detected. Skip (no camera) or Fail?");
        return;
    }
    r->camera_found = true;

    struct v4l2_format fmt = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    fmt.fmt.pix.width = 640;
    fmt.fmt.pix.height = 480;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_ANY;
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) < 0 || fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        close(fd);
        r->camera = ask_verdict("Interactive 5/5  /  Webcam",
                                "Camera found but YUYV capture format unsupported. Pass, Fail or Skip?");
        return;
    }
    r->camera_width = fmt.fmt.pix.width;
    r->camera_height = fmt.fmt.pix.height;
    size_t stride = fmt.fmt.pix.bytesperline >= (uint32_t)(r->camera_width * 2u)
                    ? fmt.fmt.pix.bytesperline : (size_t)r->camera_width * 2u;

    struct v4l2_requestbuffers req = {
        .count = 2, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP
    };
    void *maps[2] = {NULL, NULL};
    size_t lens[2] = {0, 0};
    unsigned nbufs = 0, queued = 0;
    bool streaming = false;

    if (ioctl(fd, VIDIOC_REQBUFS, &req) == 0 && req.count >= 1) {
        nbufs = req.count > 2 ? 2 : req.count;
        for (unsigned i = 0; i < nbufs; ++i) {
            struct v4l2_buffer b = {
                .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i
            };
            if (ioctl(fd, VIDIOC_QUERYBUF, &b) < 0) { nbufs = i; break; }
            void *m = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
            if (m == MAP_FAILED) { nbufs = i; break; }
            maps[i] = m; lens[i] = b.length;
            if (ioctl(fd, VIDIOC_QBUF, &b) < 0) { nbufs = i + 1; break; }
            ++queued;
        }
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (queued > 0 && ioctl(fd, VIDIOC_STREAMON, &type) == 0)
            streaming = true;
    }

    struct ui_fb_info fb = {0};
    bool has_fb = ui_fb_info_get(&fb);
    ui_flush_input();

    ui_screen("Interactive 5/5  /  Webcam", "P  Pass      F  Fail      S / Esc  Skip");
    ui_label(4, 4, UI_CYAN, "Camera: %.40s (%ux%u YUYV)",
             r->camera_name, r->camera_width, r->camera_height);
    ui_present();

    for (;;) {
        if (streaming) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, 60) > 0 && (p.revents & POLLIN)) {
                struct v4l2_buffer b = {
                    .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP
                };
                if (ioctl(fd, VIDIOC_DQBUF, &b) == 0 && b.index < nbufs && maps[b.index]) {
                    ++r->camera_frames;
                    if (interactive_frame_luma_ok((const uint8_t *)maps[b.index], b.bytesused))
                        r->camera_luma_ok = true;
                    ui_label(5, 4, r->camera_luma_ok ? UI_GREEN : UI_AMBER,
                             "Frames: %u   |   Signal: %s   (check privacy shutter if dark)   ",
                             r->camera_frames, r->camera_luma_ok ? "LIVE" : "DARK/COVERED");
                    ui_present();
                    if (has_fb && b.bytesused >= stride * r->camera_height)
                        blit_yuyv_preview(&fb, (const uint8_t *)maps[b.index],
                                          r->camera_width, r->camera_height, stride);
                    (void)ioctl(fd, VIDIOC_QBUF, &b);
                }
            }
        }
        int k = ui_raw_key(30);
        if (k == 'p') { r->camera = PASS; break; }
        if (k == 'f') { r->camera = FAIL; break; }
        if (k == 's' || k == 27) { r->camera = UNAVAILABLE; break; }
    }

    if (streaming) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        (void)ioctl(fd, VIDIOC_STREAMOFF, &type);
    }
    for (unsigned i = 0; i < nbufs; ++i)
        if (maps[i]) munmap(maps[i], lens[i]);
    close(fd);
    ui_fb_invalidate();
}

enum status interactive_run(struct interactive_report *r, struct event_log *events)
{
    if (!r) return UNAVAILABLE;
    interactive_init(r);
    r->ran = true;

    if (!ui_is_open()) {
        report("--- Interactive hardware checks ---\n");
        report("Interactive checks require local console/framebuffer UI (skipped in headless mode)\n");
        return interactive_eval(r);
    }

    run_display_test(r);
    run_keyboard_test(r);
    run_pointer_test(r);
    run_ports_test(r);
    run_camera_test(r);

    enum status st = interactive_eval(r);
    if (events) {
        if (r->display == FAIL)
            event_log_add(events, EVT_SRC_INTERACTIVE, EVT_INTERACTIVE_FAIL, 1, EVT_FAIL, 0, r->display_patterns);
        if (r->keyboard == FAIL)
            event_log_add(events, EVT_SRC_INTERACTIVE, EVT_INTERACTIVE_FAIL, 2, EVT_FAIL, r->kbd_stuck_keys, r->kbd_keys_tested);
        if (r->pointer == FAIL)
            event_log_add(events, EVT_SRC_INTERACTIVE, EVT_INTERACTIVE_FAIL, 3, EVT_FAIL, 0, r->pointer_events);
        if (r->ports == FAIL)
            event_log_add(events, EVT_SRC_INTERACTIVE, EVT_INTERACTIVE_FAIL, 4, EVT_FAIL, r->ports_typec_events, r->ports_usb_events);
        if (r->camera == FAIL)
            event_log_add(events, EVT_SRC_INTERACTIVE, EVT_INTERACTIVE_FAIL, 5, EVT_FAIL, r->camera_found ? 1 : 0, r->camera_frames);
    }

    report("--- Interactive hardware checks ---\n");
    report("Display: %s (patterns=%u fb=%s)\n",
           status_name(r->display), r->display_patterns, r->display_fb ? "yes" : "no");
    report("Keyboard: %s (keys=%u stuck=%u input=%s)\n",
           status_name(r->keyboard), r->kbd_keys_tested, r->kbd_stuck_keys,
           r->kbd_evdev_used ? "evdev" : "tty");
    report("Touchpad/Mouse: %s (moved=%s left=%s right=%s events=%u)\n",
           status_name(r->pointer), r->pointer_moved ? "yes" : "no",
           r->pointer_left ? "yes" : "no", r->pointer_right ? "yes" : "no", r->pointer_events);
    report("USB/Type-C Ports: %s (usb_events=%u usb3=%s typec_ports=%u typec_events=%u)\n",
           status_name(r->ports), r->ports_usb_events, r->ports_usb3_seen ? "yes" : "no",
           r->ports_typec_count, r->ports_typec_events);
    report("Webcam: %s (found=%s name=%s res=%ux%u frames=%u luma=%s)\n",
           status_name(r->camera), r->camera_found ? "yes" : "no",
           r->camera_name[0] ? r->camera_name : "none",
           r->camera_width, r->camera_height, r->camera_frames,
           r->camera_luma_ok ? "ok" : "dark");
    report("Interactive summary: %s (passed=%u failed=%u skipped=%u)\n",
           status_name(st), r->passed_count, r->failed_count, r->skipped_count);
    return st;
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool interactive_json(const struct interactive_report *r, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!r || !r->ran) return true;
    char ecam[96];
    json_escape(r->camera_name[0] ? r->camera_name : "none", ecam, sizeof ecam);
    ADD("  \"interactive\":{\"status\":\"%s\",\"passed\":%u,\"failed\":%u,\"skipped\":%u,"
        "\"display\":{\"status\":\"%s\",\"patterns\":%u,\"framebuffer\":%s},"
        "\"keyboard\":{\"status\":\"%s\",\"keys_tested\":%u,\"stuck_keys\":%u,\"evdev\":%s},"
        "\"pointer\":{\"status\":\"%s\",\"moved\":%s,\"left\":%s,\"right\":%s,\"events\":%u},"
        "\"ports\":{\"status\":\"%s\",\"usb_events\":%u,\"usb3_seen\":%s,\"typec_ports\":%u,\"typec_events\":%u},"
        "\"camera\":{\"status\":\"%s\",\"found\":%s,\"name\":\"%s\",\"width\":%u,\"height\":%u,\"frames\":%u,\"luma_ok\":%s}},\n",
        status_name(r->status), r->passed_count, r->failed_count, r->skipped_count,
        status_name(r->display), r->display_patterns, r->display_fb ? "true" : "false",
        status_name(r->keyboard), r->kbd_keys_tested, r->kbd_stuck_keys, r->kbd_evdev_used ? "true" : "false",
        status_name(r->pointer), r->pointer_moved ? "true" : "false",
        r->pointer_left ? "true" : "false", r->pointer_right ? "true" : "false", r->pointer_events,
        status_name(r->ports), r->ports_usb_events, r->ports_usb3_seen ? "true" : "false",
        r->ports_typec_count, r->ports_typec_events,
        status_name(r->camera), r->camera_found ? "true" : "false", ecam,
        r->camera_width, r->camera_height, r->camera_frames, r->camera_luma_ok ? "true" : "false");
    return true;
}
