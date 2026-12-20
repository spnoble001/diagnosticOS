#include "audit.h"
#include "export.h"
#include "output.h"
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool read_ps_str(const char *dir, const char *file, char *buf, size_t len)
{
    char path[256];
    if (snprintf(path, sizeof path, "%s/%s", dir, file) >= (int)sizeof path)
        return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static bool read_ps_u64(const char *dir, const char *file, uint64_t *out)
{
    char buf[64];
    if (!read_ps_str(dir, file, buf, sizeof buf)) return false;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (!end || end == buf || *end || v < 0) return false;
    *out = (uint64_t)v;
    return true;
}

static bool read_ps_abs_u64(const char *dir, const char *file, uint64_t *out)
{
    char buf[64];
    if (!read_ps_str(dir, file, buf, sizeof buf)) return false;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (!end || end == buf || *end || v == INT64_MIN) return false;
    *out = v < 0 ? (uint64_t)(-v) : (uint64_t)v;
    return true;
}

static uint64_t uv_ua_to_mw(uint64_t uv, uint64_t ua)
{
    return ((ua / 1000u) * (uv / 1000u)) / 1000u;
}

uint64_t usb_pd_power_mw(bool online, uint64_t v_now_uv, uint64_t i_now_ua,
                         uint64_t v_max_uv, uint64_t i_max_ua,
                         bool *is_instantaneous)
{
    if (is_instantaneous) *is_instantaneous = false;
    if (!online) return 0;
    if (v_now_uv > 0 && i_now_ua > 0) {
        if (is_instantaneous) *is_instantaneous = true;
        return uv_ua_to_mw(v_now_uv, i_now_ua);
    }
    if (v_max_uv > 0 && i_max_ua > 0)
        return uv_ua_to_mw(v_max_uv, i_max_ua);
    return 0;
}

enum status battery_eval(const struct battery_info *b, unsigned *health_pct,
                         bool *has_health, int64_t *net_mw, bool *has_power)
{
    if (health_pct) *health_pct = 0;
    if (has_health) *has_health = false;
    if (net_mw) *net_mw = 0;
    if (has_power) *has_power = false;
    if (!b) return UNAVAILABLE;

    bool has_e = b->energy_full_uwh > 0 && b->energy_design_uwh > 0;
    bool has_c = b->charge_full_uah > 0 && b->charge_design_uah > 0;
    uint64_t e_pct = has_e ? (b->energy_full_uwh * 100u) / b->energy_design_uwh : 0;
    uint64_t c_pct = has_c ? (b->charge_full_uah * 100u) / b->charge_design_uah : 0;

    bool got_health = false;
    unsigned pct = 0;
    if (has_e && has_c) {
        uint64_t diff = e_pct > c_pct ? (e_pct - c_pct) : (c_pct - e_pct);
        if (diff <= 15 && e_pct > 0 && e_pct <= 120) {
            pct = (unsigned)e_pct;
            got_health = true;
        }
    } else if (has_e && e_pct > 0 && e_pct <= 120) {
        pct = (unsigned)e_pct;
        got_health = true;
    } else if (has_c && c_pct > 0 && c_pct <= 120) {
        pct = (unsigned)c_pct;
        got_health = true;
    }
    if (health_pct) *health_pct = pct;
    if (has_health) *has_health = got_health;

    uint64_t mag_mw = 0;
    bool got_mag = false;
    if (b->power_now_uw > 0) {
        mag_mw = b->power_now_uw / 1000u;
        got_mag = true;
    } else if (b->current_now_ua > 0 && b->voltage_now_uv > 0) {
        mag_mw = uv_ua_to_mw(b->voltage_now_uv, b->current_now_ua);
        got_mag = true;
    }

    if (net_mw && has_power && !(b->discharging && b->charging)) {
        if (b->discharging && got_mag) {
            *net_mw = -(int64_t)mag_mw;
            *has_power = true;
        } else if (b->charging && got_mag) {
            *net_mw = (int64_t)mag_mw;
            *has_power = true;
        } else if (b->idle && !got_mag) {
            *net_mw = 0;
            *has_power = true;
        }
    }

    if (!got_health) return UNAVAILABLE;
    if (pct < 60) return FAIL;
    return pct < 80 ? WARN : PASS;
}

const char *upgrade_ram_summary(const struct mem_layout *m)
{
    if (!m || (!m->arrays && !m->devices_seen))
        return "uncertain (SMBIOS memory layout unavailable)";
    if (m->replaceable_empty > 0) {
        if (m->layout_inconsistent)
            return "possible open replaceable slot(s), but SMBIOS Type 16/17 counts conflict (manual inspection required)";
        return "open replaceable slot(s) reported (max capacity unknown)";
    }
    if (m->layout_inconsistent || m->unknown_form > 0)
        return "uncertain (incomplete or contradictory SMBIOS slot data)";
    if (m->replaceable_populated > 0 && m->soldered_populated == 0 && m->empty_slots == 0)
        return "replaceable modules only (replacement required; max capacity unknown)";
    if (m->soldered_populated > 0 && m->replaceable_populated == 0 && m->empty_slots == 0)
        return "soldered only (not upgradeable)";
    if (m->soldered_populated > 0 && m->replaceable_populated > 0)
        return "hybrid soldered + replaceable (replacement required; max capacity unknown)";
    return "uncertain (incomplete SMBIOS form-factor data)";
}

static enum status merge_battery_status(enum status cur, enum status next)
{
    if (cur == FAIL || next == FAIL) return FAIL;
    if (cur == WARN || next == WARN) return WARN;
    if (cur == PASS || next == PASS) return PASS;
    return UNAVAILABLE;
}

static enum status report_power_supplies(void)
{
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) {
        report("Power supply: N/A (interface unavailable)\n");
        return UNAVAILABLE;
    }
    unsigned batteries = 0, adapters = 0;
    bool ac_online = false;
    bool bat_discharging_with_power = false;
    enum status worst_bat = UNAVAILABLE;

    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char dir[192], type[64];
        if (snprintf(dir, sizeof dir, "/sys/class/power_supply/%s", e->d_name) >= (int)sizeof dir)
            continue;
        if (!read_ps_str(dir, "type", type, sizeof type))
            continue;

        if (!strcmp(type, "Battery")) {
            uint64_t present = 1;
            char scope[32] = "";
            if (read_ps_u64(dir, "present", &present) && !present) continue;
            if (read_ps_str(dir, "scope", scope, sizeof scope) && !strcmp(scope, "Device"))
                continue;
            ++batteries;
            struct battery_info b = {0};
            read_ps_u64(dir, "energy_full", &b.energy_full_uwh);
            read_ps_u64(dir, "energy_full_design", &b.energy_design_uwh);
            read_ps_u64(dir, "charge_full", &b.charge_full_uah);
            read_ps_u64(dir, "charge_full_design", &b.charge_design_uah);
            read_ps_abs_u64(dir, "power_now", &b.power_now_uw);
            read_ps_abs_u64(dir, "current_now", &b.current_now_ua);
            read_ps_u64(dir, "voltage_now", &b.voltage_now_uv);

            char status[32] = "Unknown";
            read_ps_str(dir, "status", status, sizeof status);
            b.discharging = !strcmp(status, "Discharging");
            b.charging = !strcmp(status, "Charging");
            b.idle = !strcmp(status, "Full") || !strcmp(status, "Not charging");

            uint64_t soc = 0, cycles = 0;
            bool has_soc = read_ps_u64(dir, "capacity", &soc) && soc <= 100;
            bool has_cycles = read_ps_u64(dir, "cycle_count", &cycles) && cycles > 0;

            unsigned health = 0;
            int64_t net_mw = 0;
            bool has_health = false, has_power = false;
            enum status st = battery_eval(&b, &health, &has_health, &net_mw, &has_power);
            worst_bat = merge_battery_status(worst_bat, st);
            if (b.discharging && has_power && net_mw < 0)
                bat_discharging_with_power = true;

            char hbuf[16] = "N/A", sbuf[16] = "N/A", pbuf[32] = "N/A", cbuf[24] = "N/A";
            if (has_health) snprintf(hbuf, sizeof hbuf, "%u%%", health);
            if (has_soc) snprintf(sbuf, sizeof sbuf, "%" PRIu64 "%%", soc);
            if (has_power) snprintf(pbuf, sizeof pbuf, "%+" PRId64 " mW", net_mw);
            if (has_cycles) snprintf(cbuf, sizeof cbuf, "%" PRIu64, cycles);

            report("Battery %s %s | health=%s soc=%s status=%s net_power=%s cycles=%s\n",
                   e->d_name, status_name(st), hbuf, sbuf, status, pbuf, cbuf);
        } else if (!strcmp(type, "Mains") || !strncmp(type, "USB", 3)) {
            ++adapters;
            uint64_t online = 0, vnow = 0, inow = 0, vmax = 0, imax = 0;
            bool has_online = read_ps_u64(dir, "online", &online);
            bool is_online = has_online && online == 1;
            if (is_online) ac_online = true;
            read_ps_u64(dir, "voltage_now", &vnow);
            read_ps_u64(dir, "current_now", &inow);
            read_ps_u64(dir, "voltage_max", &vmax);
            read_ps_u64(dir, "current_max", &imax);

            bool active = false;
            uint64_t pd_mw = usb_pd_power_mw(is_online, vnow, inow, vmax, imax, &active);
            const char *state = has_online ? (is_online ? "online" : "offline") : "unknown";
            if (pd_mw > 0 && active) {
                report("Adapter %s (%s): %s | instantaneous_power=%" PRIu64 " mW\n",
                       e->d_name, type, state, pd_mw);
            } else if (pd_mw > 0) {
                report("Adapter %s (%s): %s | max_capability=%" PRIu64 " mW (not active draw)\n",
                       e->d_name, type, state, pd_mw);
            } else {
                report("Adapter %s (%s): %s | instantaneous_power=N/A\n",
                       e->d_name, type, state);
            }
        }
    }
    closedir(d);

    if (!batteries) report("Battery: none detected\n");
    if (!adapters) report("Adapter: none detected\n");
    if (ac_online && bat_discharging_with_power) {
        report("Battery discharging on AC at inventory time. A single reading is inconclusive.\n");
    }
    return worst_bat;
}

static void report_ucsi(void)
{
    DIR *d = opendir("/sys/class/typec");
    if (!d) {
        report("UCSI / Type-C: N/A (interface unavailable)\n");
        return;
    }
    unsigned ports = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "port", 4) || strchr(e->d_name, '-'))
            continue;
        char dir[192], partner[224], mode[64] = "unknown", role[64] = "unknown";
        if (snprintf(dir, sizeof dir, "/sys/class/typec/%s", e->d_name) >= (int)sizeof dir)
            continue;
        if (snprintf(partner, sizeof partner, "/sys/class/typec/%s-partner", e->d_name) >= (int)sizeof partner)
            continue;
        bool connected = access(partner, F_OK) == 0;
        read_ps_str(dir, "power_operation_mode", mode, sizeof mode);
        read_ps_str(dir, "power_role", role, sizeof role);
        ++ports;
        report("Type-C %s: partner=%s mode=%s power_role=%s\n",
               e->d_name, connected ? "connected" : "none", mode, role);
    }
    closedir(d);
    if (!ports) report("UCSI / Type-C: no ports detected\n");
}

static void report_upgrade_options(void)
{
    struct mem_layout m;
    bool has_mem = smbios_read_memory(&m);
    report("RAM upgrade: %s\n", upgrade_ram_summary(has_mem ? &m : NULL));

    unsigned nvme = 0, sata = 0;
    DIR *d = opendir("/sys/class/nvme");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            unsigned id;
            char extra;
            if (sscanf(e->d_name, "nvme%u%c", &id, &extra) == 1) ++nvme;
        }
        closedir(d);
    }
    d = opendir("/sys/block");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strncmp(e->d_name, "sd", 2) && !is_diag_usb_disk(e->d_name)) ++sata;
        }
        closedir(d);
    }
    report("Storage upgrade: detected nvme=%u sata=%u (empty physical bays unverified)\n",
           nvme, sata);
}

enum status power_and_upgrade_report(void)
{
    enum status bat = report_power_supplies();
    report_ucsi();
    report_upgrade_options();
    return bat;
}

/* Avoid mixing voltages or incomplete power totals across different packs. */
void sample_power(struct telemetry_sample *s)
{
    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) return;
    unsigned packs = 0, online = 0, adapter_sources = 0;
    bool offline = false, missing = false, valid = true;
    int64_t total = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        char path[192], type[64], state[32];
        if (e->d_name[0] == '.' ||
            snprintf(path,sizeof path,"/sys/class/power_supply/%s",e->d_name) >= (int)sizeof path ||
            !read_ps_str(path,"type",type,sizeof type)) continue;
        uint64_t v, i, flag;
        if (!strcmp(type,"Mains") || !strncmp(type,"USB",3)) {
            if (!read_ps_u64(path,"online",&flag) || flag > 1) missing = true;
            else if (!flag) offline = true;
            else {
                online++;
                if (read_ps_u64(path,"voltage_now",&v) && read_ps_u64(path,"current_now",&i)
                    && v && v <= 100000000 && i <= 100000000) {
                    s->adapter_mw = uv_ua_to_mw(v,i);
                    ++adapter_sources;
                }
            }
        } else if (!strcmp(type,"Battery")) {
            if (read_ps_u64(path,"present",&flag) && !flag) continue;
            if (read_ps_str(path,"scope",state,sizeof state) && !strcmp(state,"Device")) continue;
            ++packs;
            struct battery_info b = {0};
            if (read_ps_u64(path,"voltage_now",&v) && v && v <= 100000000) {
                b.voltage_now_uv = v;
                s->battery_mv = v / 1000;
            }
            bool have_power = read_ps_abs_u64(path,"power_now",&b.power_now_uw);
            bool have_current = read_ps_abs_u64(path,"current_now",&b.current_now_ua);
            if (!read_ps_str(path,"status",state,sizeof state) ||
                (!have_power && !(have_current && b.voltage_now_uv)) ||
                b.power_now_uw > 1000000000 || b.current_now_ua > 100000000) {
                valid = false;
                continue;
            }
            b.charging = !strcmp(state,"Charging");
            b.discharging = !strcmp(state,"Discharging");
            b.idle = !strcmp(state,"Full") || !strcmp(state,"Not charging");
            int64_t mw;
            bool known;
            battery_eval(&b,NULL,NULL,&mw,&known);
            if (known) total += mw;
            else valid = false;
        }
    }
    closedir(dir);
    if (online) s->ac = 1;
    else if (offline && !missing) s->ac = 0;
    if (adapter_sources != 1) s->adapter_mw = NO_VALUE;
    if (packs != 1) s->battery_mv = NO_VALUE;
    if (packs && valid) s->battery_mw = total;
}
