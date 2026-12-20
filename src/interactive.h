#pragma once
#include "status.h"
#include "events.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INTERACTIVE_JSON_SIZE 4096u

struct interactive_report {
    bool ran;
    enum status display;
    unsigned display_patterns;
    bool display_fb;

    enum status keyboard;
    unsigned kbd_keys_tested;
    unsigned kbd_stuck_keys;
    bool kbd_evdev_used;

    enum status pointer;
    bool pointer_moved;
    bool pointer_left;
    bool pointer_right;
    unsigned pointer_events;

    enum status ports;
    unsigned ports_usb_events;
    unsigned ports_typec_events;
    unsigned ports_typec_count;
    bool ports_usb3_seen;

    enum status camera;
    bool camera_found;
    char camera_name[48];
    unsigned camera_width;
    unsigned camera_height;
    unsigned camera_frames;
    bool camera_luma_ok;

    unsigned passed_count;
    unsigned failed_count;
    unsigned skipped_count;
    enum status status;
};

void interactive_init(struct interactive_report *r);
enum status interactive_eval(struct interactive_report *r);
uint32_t interactive_yuyv_to_rgb32(uint8_t y, uint8_t u, uint8_t v,
                                   unsigned r_sh, unsigned g_sh, unsigned b_sh);
bool interactive_frame_luma_ok(const uint8_t *yuyv, size_t bytes);
enum status interactive_run(struct interactive_report *r, struct event_log *events);
bool interactive_json(const struct interactive_report *r, char *out, size_t cap);
