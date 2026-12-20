#pragma once
#include "status.h"
#include "events.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PERIPH_MAX_PCI 16u
#define PERIPH_MAX_USB 16u
#define PERIPH_JSON_SIZE 16384u

struct pci_periph {
    char addr[24];
    char category[16];     /* "gpu", "wifi", "ethernet", "audio" */
    char vendor_name[24];
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t pci_class;
    char driver[40];
    char net_iface[32];
    char mac[24];
    char power_state[16];
    bool link_up;
    int speed_mbps;
    bool rfkill_hard;
    bool rfkill_soft;
    enum status result;
    const char *reason;
};

struct usb_periph {
    char bus_dev[16];
    char category[16];     /* "camera", "bluetooth", "hid", "net", "storage", "hub", "audio", "other" */
    char vid_pid[16];
    char product[64];
    char speed[16];
};

struct periph_report {
    bool scanned;
    bool fw_staged;
    unsigned fw_files;
    char fw_profile[32];
    unsigned gpu_count;
    unsigned wifi_count;
    unsigned eth_count;
    unsigned audio_count;
    unsigned wifi_ready;
    unsigned eth_ready;
    unsigned fw_missing_count;
    unsigned init_failed_count;
    unsigned rfkill_hard_count;
    unsigned pci_count;
    bool pci_overflow;
    struct pci_periph pci[PERIPH_MAX_PCI];
    unsigned usb_count;
    bool usb_overflow;
    unsigned usb_camera_count;
    unsigned usb_bt_count;
    struct usb_periph usb[PERIPH_MAX_USB];
    enum status status;
};

const char *periph_vendor_name(uint16_t vid);
enum status periph_eval_pci(struct pci_periph *p, bool fw_staged);
enum status periph_scan_sysfs(struct periph_report *r, struct event_log *events,
                              const char *sysfs_root);
enum status periph_run(struct periph_report *r, struct event_log *events);
bool periph_json(const struct periph_report *r, char *out, size_t cap);
