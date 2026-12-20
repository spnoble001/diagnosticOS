#pragma once
#include "engine.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct mem_layout {
    unsigned arrays;
    unsigned slots_reported;
    unsigned devices_seen;
    unsigned populated;
    unsigned empty_slots;
    unsigned replaceable_populated;
    unsigned replaceable_empty;
    unsigned soldered_populated;
    unsigned unknown_form;
    unsigned unknown_size_modules;
    bool layout_inconsistent;
    uint64_t total_mib;
    unsigned speed_mts;
    uint8_t mem_type;
};

bool smbios_parse_memory(const uint8_t *buf, size_t len, struct mem_layout *out);
bool smbios_read_memory(struct mem_layout *out);
void smbios_report(void);

struct battery_info {
    uint64_t energy_full_uwh;
    uint64_t energy_design_uwh;
    uint64_t charge_full_uah;
    uint64_t charge_design_uah;
    uint64_t power_now_uw;
    uint64_t current_now_ua;
    uint64_t voltage_now_uv;
    int discharging; /* 1 = discharging */
    int charging;    /* 1 = charging */
    int idle;        /* 1 = Full or Not charging */
};

enum status battery_eval(const struct battery_info *b, unsigned *health_pct,
                         bool *has_health, int64_t *net_mw, bool *has_power);
uint64_t usb_pd_power_mw(bool online, uint64_t v_now_uv, uint64_t i_now_ua,
                         uint64_t v_max_uv, uint64_t i_max_ua,
                         bool *is_instantaneous);
const char *upgrade_ram_summary(const struct mem_layout *m);
enum status power_and_upgrade_report(void);

bool efivar_parse_bool(const uint8_t *buf, size_t len, bool *out);
void audit_run(struct assessment *a);

int hwmon_cpu_priority(const char *name);
bool temp_mc_plausible(int64_t mc);
unsigned throughput_retention_pct(uint64_t initial_ops, uint64_t sustained_ops, bool *valid);
bool rapl_avg_power_mw(uint64_t start_uj, uint64_t end_uj, uint64_t max_range_uj,
                       uint64_t elapsed_ms, uint64_t *mw_out);
enum status thermal_run(unsigned requested_s, unsigned cooldown_secs,
                        const char *profile_path, struct assessment *a);
#define THERMAL_ABORT_MC 98000
bool read_cpu_temp_mc(int64_t *out_mc);
