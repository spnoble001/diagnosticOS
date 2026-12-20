#pragma once
#include "events.h"
#include "status.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PCIE_LIMIT 32u
#define PCIE_JSON_SIZE (PCIE_LIMIT * 1024u + 512u)

struct pcie_aer_counts {
    bool available;
    uint64_t total;
    uint64_t rx_err;
    uint64_t bad_tlp;
    uint64_t bad_dllp;
    uint64_t replay_timeout;
    uint64_t cmplt_timeout;
    uint64_t surprise_down;
    uint64_t dlp;
};

struct pcie_link_state {
    unsigned speed; /* tenths of GT/s, e.g. 80 = 8.0 GT/s */
    unsigned width; /* lane count, e.g. 4 = x4 */
};

struct pcie_device {
    uint16_t id;
    char addr[24];
    char upstream[24];
    char class_name[24];
    char sysfs_path[256];
    uint32_t pci_class;
    uint16_t vendor_id;
    uint16_t device_id;
    bool has_upstream_caps;
    bool is_storage;
    bool lost;
    bool aer_available;
    bool up_aer_available;
    bool aer_lost;
    bool loaded_observed;
    struct pcie_link_state dev_max;
    struct pcie_link_state up_max;
    struct pcie_link_state eff_max;
    struct pcie_link_state initial;
    struct pcie_link_state loaded_best;
    struct pcie_link_state loaded_worst;
    struct pcie_link_state last_seen;
    struct pcie_link_state final_state;
    struct pcie_aer_counts cor_before, cor_after;
    struct pcie_aer_counts nonfatal_before, nonfatal_after;
    struct pcie_aer_counts fatal_before, fatal_after;
    struct pcie_aer_counts up_cor_before, up_cor_after;
    struct pcie_aer_counts up_nonfatal_before, up_nonfatal_after;
    struct pcie_aer_counts up_fatal_before, up_fatal_after;
    bool rp_cor_before_ok, rp_cor_after_ok;
    bool rp_nf_before_ok, rp_nf_after_ok;
    bool rp_fat_before_ok, rp_fat_after_ok;
    uint64_t rp_cor_before, rp_cor_after;
    uint64_t rp_nf_before, rp_nf_after;
    uint64_t rp_fat_before, rp_fat_after;
    uint64_t cor_delta, nonfatal_delta, fatal_delta;
    uint64_t up_cor_delta, up_nonfatal_delta, up_fatal_delta;
    uint64_t rx_err_delta, bad_tlp_delta, bad_dllp_delta, replay_timeout_delta;
    uint64_t cmplt_timeout_delta, surprise_down_delta, dlp_delta;
    unsigned width_changes, speed_changes;
    enum status result;
    const char *reason;
};

struct pcie_report {
    struct pcie_device rows[PCIE_LIMIT];
    unsigned count;
    bool discovered;
    bool overflow;
    bool aer_supported_any;
    bool monitored_load;
    unsigned width_downgraded;
    unsigned speed_degraded;
    unsigned aer_cor_devices;
    unsigned aer_uncor_devices;
    unsigned aer_lost_devices;
    unsigned lost_devices;
    enum status status;
};

unsigned pcie_parse_speed_gts(const char *s);
bool pcie_parse_aer_text(const char *text, const char *total_key, struct pcie_aer_counts *out);
enum status pcie_eval_link(unsigned cur_speed, unsigned cur_width,
                           unsigned dev_max_speed, unsigned dev_max_width,
                           unsigned up_max_speed, unsigned up_max_width);
enum status pcie_eval_device(struct pcie_device *d);

void bus_discover(struct pcie_report *r, struct event_log *events);
void bus_sample_load(struct pcie_report *r, struct event_log *events, const char *pci_addr);
enum status bus_finalize(struct pcie_report *r, struct event_log *events);
bool bus_json(const struct pcie_report *r, char *out, size_t cap);
enum status pcie_audit(void);
