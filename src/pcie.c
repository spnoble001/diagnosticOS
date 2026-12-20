#include "pcie.h"
#include "engine.h"
#include "output.h"
#include <dirent.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef BUS_TEST
extern void bus_fixture_discover(struct pcie_report *r);
extern void bus_fixture_load(struct pcie_report *r);
extern void bus_fixture_finalize(struct pcie_report *r);
#endif

/* Parse strings like "8.0 GT/s PCIe" into tenths of GT/s (e.g., 80). */
unsigned pcie_parse_speed_gts(const char *s)
{
    if (!s) return 0;
    unsigned whole = 0, frac = 0;
    if (sscanf(s, "%u.%u", &whole, &frac) == 2)
        return whole * 10u + (frac % 10u);
    if (sscanf(s, "%u", &whole) == 1)
        return whole * 10u;
    return 0;
}

static unsigned min_nonzero(unsigned a, unsigned b)
{
    if (!a) return b;
    if (!b) return a;
    return a < b ? a : b;
}

enum status pcie_eval_link(unsigned cur_speed, unsigned cur_width,
                           unsigned dev_max_speed, unsigned dev_max_width,
                           unsigned up_max_speed, unsigned up_max_width)
{
    unsigned eff_speed = min_nonzero(dev_max_speed, up_max_speed);
    unsigned eff_width = min_nonzero(dev_max_width, up_max_width);
    if (!cur_speed || !cur_width || !eff_speed || !eff_width)
        return UNAVAILABLE;
    if (cur_width < eff_width || cur_speed < eff_speed)
        return WARN;
    return PASS;
}

bool pcie_parse_aer_text(const char *text, const char *total_key, struct pcie_aer_counts *out)
{
    if (!out) return false;
    *out = (struct pcie_aer_counts){0};
    if (!text || !total_key) return false;
    bool found_total = false;
    const char *p = text;
    while (*p) {
        char key[64];
        unsigned long long val = 0;
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && len < 120) {
            char line[128];
            memcpy(line, p, len);
            line[len] = 0;
            if (sscanf(line, "%63s %llu", key, &val) == 2) {
                if (!strcmp(key, total_key)) {
                    out->total = (uint64_t)val;
                    found_total = true;
                } else if (!strcmp(key, "RxErr")) {
                    out->rx_err = (uint64_t)val;
                } else if (!strcmp(key, "BadTLP")) {
                    out->bad_tlp = (uint64_t)val;
                } else if (!strcmp(key, "BadDLLP")) {
                    out->bad_dllp = (uint64_t)val;
                } else if (!strcmp(key, "Timeout")) {
                    out->replay_timeout = (uint64_t)val;
                } else if (!strcmp(key, "CmpltTO")) {
                    out->cmplt_timeout = (uint64_t)val;
                } else if (!strcmp(key, "SDES")) {
                    out->surprise_down = (uint64_t)val;
                } else if (!strcmp(key, "DLP")) {
                    out->dlp = (uint64_t)val;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    out->available = found_total;
    return found_total;
}

static bool read_file_text(const char *dir, const char *file, char *buf, size_t cap)
{
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", dir, file) >= (int)sizeof path)
        return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, cap - 1, f);
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) return false;
    buf[n] = 0;
    return n > 0;
}

static bool read_line_at(const char *dir, const char *file, char *buf, size_t len)
{
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", dir, file) >= (int)sizeof path)
        return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static unsigned read_uint_at(const char *dir, const char *file)
{
    char buf[64];
    unsigned v = 0;
    if (!read_line_at(dir, file, buf, sizeof buf)) return 0;
    return sscanf(buf, "%u", &v) == 1 ? v : 0;
}

static uint32_t read_hex_at(const char *dir, const char *file)
{
    char buf[64];
    unsigned long v = 0;
    if (!read_line_at(dir, file, buf, sizeof buf)) return 0;
    return sscanf(buf, "0x%lx", &v) == 1 ? (uint32_t)v : 0;
}

static unsigned read_speed_at(const char *dir, const char *file)
{
    char buf[64];
    if (!read_line_at(dir, file, buf, sizeof buf)) return 0;
    return pcie_parse_speed_gts(buf);
}

static bool read_u64_at(const char *dir, const char *file, uint64_t *out)
{
    char buf[64];
    unsigned long long v = 0;
    char extra = 0;
    if (!read_line_at(dir, file, buf, sizeof buf)) return false;
    if (sscanf(buf, "%llu%c", &v, &extra) != 1) return false;
    *out = (uint64_t)v;
    return true;
}

static void read_aer_set(const char *dir, struct pcie_aer_counts *cor,
                         struct pcie_aer_counts *nonfatal,
                         struct pcie_aer_counts *fatal)
{
    char text[2048];
    *cor = (struct pcie_aer_counts){0};
    *nonfatal = (struct pcie_aer_counts){0};
    *fatal = (struct pcie_aer_counts){0};
    if (read_file_text(dir, "aer_dev_correctable", text, sizeof text))
        pcie_parse_aer_text(text, "TOTAL_ERR_COR", cor);
    if (read_file_text(dir, "aer_dev_nonfatal", text, sizeof text))
        pcie_parse_aer_text(text, "TOTAL_ERR_NONFATAL", nonfatal);
    if (read_file_text(dir, "aer_dev_fatal", text, sizeof text))
        pcie_parse_aer_text(text, "TOTAL_ERR_FATAL", fatal);
}

static bool read_upstream_aer(const char *up_addr,
                              struct pcie_aer_counts *cor,
                              struct pcie_aer_counts *nonfatal,
                              struct pcie_aer_counts *fatal,
                              bool *rp_cor_ok, uint64_t *rp_cor,
                              bool *rp_nf_ok, uint64_t *rp_nf,
                              bool *rp_fat_ok, uint64_t *rp_fat)
{
    *cor = (struct pcie_aer_counts){0};
    *nonfatal = (struct pcie_aer_counts){0};
    *fatal = (struct pcie_aer_counts){0};
    *rp_cor_ok = *rp_nf_ok = *rp_fat_ok = false;
    *rp_cor = *rp_nf = *rp_fat = 0;
    if (!up_addr || !*up_addr) return false;
    char dir[128];
    if (snprintf(dir, sizeof dir, "/sys/bus/pci/devices/%.23s", up_addr) >= (int)sizeof dir)
        return false;
    read_aer_set(dir, cor, nonfatal, fatal);
    *rp_cor_ok = read_u64_at(dir, "aer_rootport_total_err_cor", rp_cor);
    *rp_nf_ok = read_u64_at(dir, "aer_rootport_total_err_nonfatal", rp_nf);
    *rp_fat_ok = read_u64_at(dir, "aer_rootport_total_err_fatal", rp_fat);
    return cor->available || nonfatal->available || fatal->available ||
           *rp_cor_ok || *rp_nf_ok || *rp_fat_ok;
}

static const char *classify_pci_class(uint32_t cls, bool *is_storage)
{
    if (is_storage) *is_storage = false;
    if ((cls >> 8) == 0x0108u) {
        if (is_storage) *is_storage = true;
        return "NVMe";
    }
    if ((cls >> 8) == 0x0106u) {
        if (is_storage) *is_storage = true;
        return "SATA";
    }
    if ((cls >> 16) == 0x01u) {
        if (is_storage) *is_storage = true;
        return "Storage";
    }
    if ((cls >> 16) == 0x03u) return "GPU";
    if ((cls >> 16) == 0x02u) return "Network";
    if ((cls >> 16) == 0x0cu) return "SerialBus";
    if ((cls >> 16) == 0x06u) return "Bridge";
    return "PCIe";
}

static uint64_t safe_delta(uint64_t before, uint64_t after, bool ok_before, bool ok_after)
{
    if (!ok_before || !ok_after || after < before) return 0;
    return after - before;
}

static bool aer_stream_lost(bool ok_before, uint64_t before, bool ok_after, uint64_t after)
{
    return ok_before && (!ok_after || after < before);
}

static uint64_t max_u64(uint64_t a, uint64_t b)
{
    return a > b ? a : b;
}

static const char *speed_gen_label(unsigned speed)
{
    if (speed >= 640) return "Gen6";
    if (speed >= 320) return "Gen5";
    if (speed >= 160) return "Gen4";
    if (speed >= 80) return "Gen3";
    if (speed >= 50) return "Gen2";
    if (speed >= 25) return "Gen1";
    return "N/A";
}

enum status pcie_eval_device(struct pcie_device *d)
{
    if (!d) return UNAVAILABLE;
    d->aer_lost =
        aer_stream_lost(d->cor_before.available, d->cor_before.total,
                        d->cor_after.available, d->cor_after.total) ||
        aer_stream_lost(d->nonfatal_before.available, d->nonfatal_before.total,
                        d->nonfatal_after.available, d->nonfatal_after.total) ||
        aer_stream_lost(d->fatal_before.available, d->fatal_before.total,
                        d->fatal_after.available, d->fatal_after.total) ||
        aer_stream_lost(d->up_cor_before.available, d->up_cor_before.total,
                        d->up_cor_after.available, d->up_cor_after.total) ||
        aer_stream_lost(d->up_nonfatal_before.available, d->up_nonfatal_before.total,
                        d->up_nonfatal_after.available, d->up_nonfatal_after.total) ||
        aer_stream_lost(d->up_fatal_before.available, d->up_fatal_before.total,
                        d->up_fatal_after.available, d->up_fatal_after.total) ||
        aer_stream_lost(d->rp_cor_before_ok, d->rp_cor_before,
                        d->rp_cor_after_ok, d->rp_cor_after) ||
        aer_stream_lost(d->rp_nf_before_ok, d->rp_nf_before,
                        d->rp_nf_after_ok, d->rp_nf_after) ||
        aer_stream_lost(d->rp_fat_before_ok, d->rp_fat_before,
                        d->rp_fat_after_ok, d->rp_fat_after);

    d->cor_delta = safe_delta(d->cor_before.total, d->cor_after.total,
                              d->cor_before.available, d->cor_after.available);
    d->nonfatal_delta = safe_delta(d->nonfatal_before.total, d->nonfatal_after.total,
                                   d->nonfatal_before.available, d->nonfatal_after.available);
    d->fatal_delta = safe_delta(d->fatal_before.total, d->fatal_after.total,
                                d->fatal_before.available, d->fatal_after.available);

    d->up_cor_delta = max_u64(
        safe_delta(d->up_cor_before.total, d->up_cor_after.total,
                   d->up_cor_before.available, d->up_cor_after.available),
        safe_delta(d->rp_cor_before, d->rp_cor_after,
                   d->rp_cor_before_ok, d->rp_cor_after_ok));
    d->up_nonfatal_delta = max_u64(
        safe_delta(d->up_nonfatal_before.total, d->up_nonfatal_after.total,
                   d->up_nonfatal_before.available, d->up_nonfatal_after.available),
        safe_delta(d->rp_nf_before, d->rp_nf_after,
                   d->rp_nf_before_ok, d->rp_nf_after_ok));
    d->up_fatal_delta = max_u64(
        safe_delta(d->up_fatal_before.total, d->up_fatal_after.total,
                   d->up_fatal_before.available, d->up_fatal_after.available),
        safe_delta(d->rp_fat_before, d->rp_fat_after,
                   d->rp_fat_before_ok, d->rp_fat_after_ok));

    d->rx_err_delta = max_u64(
        safe_delta(d->cor_before.rx_err, d->cor_after.rx_err,
                   d->cor_before.available, d->cor_after.available),
        safe_delta(d->up_cor_before.rx_err, d->up_cor_after.rx_err,
                   d->up_cor_before.available, d->up_cor_after.available));
    d->bad_tlp_delta = max_u64(
        safe_delta(d->cor_before.bad_tlp, d->cor_after.bad_tlp,
                   d->cor_before.available, d->cor_after.available),
        safe_delta(d->up_cor_before.bad_tlp, d->up_cor_after.bad_tlp,
                   d->up_cor_before.available, d->up_cor_after.available));
    d->bad_dllp_delta = max_u64(
        safe_delta(d->cor_before.bad_dllp, d->cor_after.bad_dllp,
                   d->cor_before.available, d->cor_after.available),
        safe_delta(d->up_cor_before.bad_dllp, d->up_cor_after.bad_dllp,
                   d->up_cor_before.available, d->up_cor_after.available));
    d->replay_timeout_delta = max_u64(
        safe_delta(d->cor_before.replay_timeout, d->cor_after.replay_timeout,
                   d->cor_before.available, d->cor_after.available),
        safe_delta(d->up_cor_before.replay_timeout, d->up_cor_after.replay_timeout,
                   d->up_cor_before.available, d->up_cor_after.available));
    d->cmplt_timeout_delta = max_u64(
        safe_delta(d->nonfatal_before.cmplt_timeout, d->nonfatal_after.cmplt_timeout,
                   d->nonfatal_before.available, d->nonfatal_after.available) +
        safe_delta(d->fatal_before.cmplt_timeout, d->fatal_after.cmplt_timeout,
                   d->fatal_before.available, d->fatal_after.available),
        safe_delta(d->up_nonfatal_before.cmplt_timeout, d->up_nonfatal_after.cmplt_timeout,
                   d->up_nonfatal_before.available, d->up_nonfatal_after.available) +
        safe_delta(d->up_fatal_before.cmplt_timeout, d->up_fatal_after.cmplt_timeout,
                   d->up_fatal_before.available, d->up_fatal_after.available));
    d->surprise_down_delta = max_u64(
        safe_delta(d->nonfatal_before.surprise_down, d->nonfatal_after.surprise_down,
                   d->nonfatal_before.available, d->nonfatal_after.available) +
        safe_delta(d->fatal_before.surprise_down, d->fatal_after.surprise_down,
                   d->fatal_before.available, d->fatal_after.available),
        safe_delta(d->up_nonfatal_before.surprise_down, d->up_nonfatal_after.surprise_down,
                   d->up_nonfatal_before.available, d->up_nonfatal_after.available) +
        safe_delta(d->up_fatal_before.surprise_down, d->up_fatal_after.surprise_down,
                   d->up_fatal_before.available, d->up_fatal_after.available));
    d->dlp_delta = max_u64(
        safe_delta(d->nonfatal_before.dlp, d->nonfatal_after.dlp,
                   d->nonfatal_before.available, d->nonfatal_after.available) +
        safe_delta(d->fatal_before.dlp, d->fatal_after.dlp,
                   d->fatal_before.available, d->fatal_after.available),
        safe_delta(d->up_nonfatal_before.dlp, d->up_nonfatal_after.dlp,
                   d->up_nonfatal_before.available, d->up_nonfatal_after.available) +
        safe_delta(d->up_fatal_before.dlp, d->up_fatal_after.dlp,
                   d->up_fatal_before.available, d->up_fatal_after.available));

    if (d->lost) {
        d->result = FAIL;
        d->reason = "device_lost";
        return FAIL;
    }
    if (d->fatal_delta > 0 || d->up_fatal_delta > 0) {
        d->result = FAIL;
        d->reason = d->fatal_delta > 0 ? "aer_fatal" : "rootport_aer_fatal";
        return FAIL;
    }
    if (d->nonfatal_delta > 0 || d->up_nonfatal_delta > 0) {
        d->result = FAIL;
        d->reason = d->nonfatal_delta > 0 ? "aer_nonfatal" : "rootport_aer_nonfatal";
        return FAIL;
    }
    if (d->aer_lost) {
        d->result = UNAVAILABLE;
        d->reason = "aer_telemetry_lost";
        return UNAVAILABLE;
    }
    if (d->width_changes > 0) {
        d->result = WARN;
        d->reason = "link_width_changed";
        return WARN;
    }
    if (d->cor_delta > 0 || d->up_cor_delta > 0) {
        d->result = WARN;
        d->reason = d->cor_delta > 0 ? "aer_correctable" : "rootport_aer_correctable";
        return WARN;
    }
    if (d->has_upstream_caps) {
        unsigned obs_width = d->loaded_observed ? d->loaded_worst.width :
                             d->final_state.width ? d->final_state.width : d->initial.width;
        if (obs_width && d->eff_max.width && obs_width < d->eff_max.width) {
            d->result = WARN;
            d->reason = "width_downgraded";
            return WARN;
        }
        if (d->loaded_observed && d->loaded_best.speed && d->eff_max.speed &&
            d->loaded_best.speed < d->eff_max.speed) {
            d->result = WARN;
            d->reason = "speed_degraded_under_load";
            return WARN;
        }
        d->result = PASS;
        d->reason = (d->aer_available || d->up_aer_available) ?
                    "link_and_aer_ok" : "link_ok_aer_unavailable";
        return PASS;
    }
    if (d->aer_available || d->up_aer_available) {
        d->result = PASS;
        d->reason = "aer_ok_no_upstream_caps";
        return PASS;
    }
    d->result = UNAVAILABLE;
    d->reason = "upstream_caps_unavailable";
    return UNAVAILABLE;
}

static int cmp_device_addr(const void *a, const void *b)
{
    const struct pcie_device *da = a;
    const struct pcie_device *db = b;
    return strcmp(da->addr, db->addr);
}

void bus_discover(struct pcie_report *r, struct event_log *events)
{
    if (!r) return;
    (void)events;
    *r = (struct pcie_report){.discovered = true, .status = UNAVAILABLE};
#ifdef BUS_TEST
    bus_fixture_discover(r);
    return;
#endif
    DIR *dir = opendir("/sys/bus/pci/devices");
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        if (strlen(e->d_name) >= sizeof r->rows[0].addr) continue;
        char dev_link[PATH_MAX], dev_dir[PATH_MAX];
        if (snprintf(dev_link, sizeof dev_link, "/sys/bus/pci/devices/%s", e->d_name) >= (int)sizeof dev_link)
            continue;
        if (!realpath(dev_link, dev_dir)) continue;

        uint32_t cls = read_hex_at(dev_dir, "class");
        if ((cls >> 16) == 0x06u) continue; /* Skip bridges / root ports as endpoints. */

        unsigned cur_speed = read_speed_at(dev_dir, "current_link_speed");
        unsigned cur_width = read_uint_at(dev_dir, "current_link_width");
        unsigned max_speed = read_speed_at(dev_dir, "max_link_speed");
        unsigned max_width = read_uint_at(dev_dir, "max_link_width");
        struct pcie_aer_counts cor, nonfatal, fatal;
        read_aer_set(dev_dir, &cor, &nonfatal, &fatal);
        bool aer_ok = cor.available || nonfatal.available || fatal.available;
        bool link_ok = cur_speed && cur_width && max_speed && max_width;
        if (!link_ok && !aer_ok) continue;

        if (r->count >= PCIE_LIMIT) {
            r->overflow = true;
            continue;
        }
        struct pcie_device *d = &r->rows[r->count++];
        *d = (struct pcie_device){0};
        strcpy(d->addr, e->d_name);
        if (snprintf(d->sysfs_path, sizeof d->sysfs_path, "/sys/bus/pci/devices/%s", e->d_name) >= (int)sizeof d->sysfs_path)
            d->sysfs_path[0] = 0;
        d->pci_class = cls;
        d->vendor_id = (uint16_t)read_hex_at(dev_dir, "vendor");
        d->device_id = (uint16_t)read_hex_at(dev_dir, "device");
        snprintf(d->class_name, sizeof d->class_name, "%s", classify_pci_class(cls, &d->is_storage));
        d->dev_max = (struct pcie_link_state){max_speed, max_width};
        d->initial = (struct pcie_link_state){cur_speed, cur_width};
        d->last_seen = d->initial;
        d->final_state = d->initial;
        d->cor_before = d->cor_after = cor;
        d->nonfatal_before = d->nonfatal_after = nonfatal;
        d->fatal_before = d->fatal_after = fatal;
        d->aer_available = aer_ok;
        if (aer_ok) r->aer_supported_any = true;

        char parent_dir[PATH_MAX];
        strcpy(parent_dir, dev_dir);
        char *slash = strrchr(parent_dir, '/');
        if (slash && slash != parent_dir) {
            *slash = 0;
            char vchk[64];
            if (read_line_at(parent_dir, "vendor", vchk, sizeof vchk)) {
                const char *up_base = strrchr(parent_dir, '/');
                if (up_base && up_base[1] && strlen(up_base + 1) < sizeof d->upstream)
                    strcpy(d->upstream, up_base + 1);
                unsigned up_speed = read_speed_at(parent_dir, "max_link_speed");
                unsigned up_width = read_uint_at(parent_dir, "max_link_width");
                if (up_speed && up_width) {
                    d->has_upstream_caps = true;
                    d->up_max = (struct pcie_link_state){up_speed, up_width};
                }
                if (*d->upstream) {
                    d->up_aer_available = read_upstream_aer(
                        d->upstream, &d->up_cor_before, &d->up_nonfatal_before, &d->up_fatal_before,
                        &d->rp_cor_before_ok, &d->rp_cor_before,
                        &d->rp_nf_before_ok, &d->rp_nf_before,
                        &d->rp_fat_before_ok, &d->rp_fat_before);
                    d->up_cor_after = d->up_cor_before;
                    d->up_nonfatal_after = d->up_nonfatal_before;
                    d->up_fatal_after = d->up_fatal_before;
                    d->rp_cor_after_ok = d->rp_cor_before_ok; d->rp_cor_after = d->rp_cor_before;
                    d->rp_nf_after_ok = d->rp_nf_before_ok; d->rp_nf_after = d->rp_nf_before;
                    d->rp_fat_after_ok = d->rp_fat_before_ok; d->rp_fat_after = d->rp_fat_before;
                    if (d->up_aer_available) r->aer_supported_any = true;
                }
            }
        }
        d->eff_max.speed = min_nonzero(d->dev_max.speed, d->up_max.speed);
        d->eff_max.width = min_nonzero(d->dev_max.width, d->up_max.width);
    }
    closedir(dir);

    if (r->count > 1)
        qsort(r->rows, r->count, sizeof r->rows[0], cmp_device_addr);
    for (unsigned i = 0; i < r->count; ++i)
        r->rows[i].id = (uint16_t)(i + 1u);
}

static void observe_loaded_link(struct pcie_device *d, struct event_log *events,
                                unsigned cur_speed, unsigned cur_width)
{
    if (!cur_speed || !cur_width) return;
    if (!d->loaded_observed) {
        d->loaded_best = (struct pcie_link_state){cur_speed, cur_width};
        d->loaded_worst = d->loaded_best;
        d->loaded_observed = true;
    } else {
        if (cur_speed > d->loaded_best.speed) d->loaded_best.speed = cur_speed;
        if (cur_width > d->loaded_best.width) d->loaded_best.width = cur_width;
        if (cur_speed < d->loaded_worst.speed) d->loaded_worst.speed = cur_speed;
        if (cur_width < d->loaded_worst.width) d->loaded_worst.width = cur_width;
    }
    if (d->last_seen.width && cur_width != d->last_seen.width) {
        ++d->width_changes;
        event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_WIDTH_CHANGE, d->id,
                      cur_width < d->last_seen.width ? EVT_WARN : EVT_INFO,
                      d->last_seen.width, cur_width);
    }
    if (d->last_seen.speed && cur_speed != d->last_seen.speed) {
        ++d->speed_changes;
        event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_SPEED_CHANGE, d->id,
                      EVT_INFO, d->last_seen.speed, cur_speed);
    }
    d->last_seen = (struct pcie_link_state){cur_speed, cur_width};
}

void bus_sample_load(struct pcie_report *r, struct event_log *events, const char *pci_addr)
{
    if (!r || !r->count || !pci_addr || !*pci_addr) return;
#ifdef BUS_TEST
    bus_fixture_load(r);
    for (unsigned i = 0; i < r->count; ++i) {
        struct pcie_device *d = &r->rows[i];
        if (strcmp(d->addr, pci_addr)) continue;
        r->monitored_load = true;
        if (d->lost) {
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_DEVICE_LOST, d->id, EVT_FAIL, 1, 0);
            continue;
        }
        observe_loaded_link(d, events, d->final_state.speed, d->final_state.width);
    }
    return;
#endif
    for (unsigned i = 0; i < r->count; ++i) {
        struct pcie_device *d = &r->rows[i];
        if (strcmp(d->addr, pci_addr)) continue;
        r->monitored_load = true;
        if (d->lost) continue;
        if (access(d->sysfs_path, F_OK) != 0) {
            d->lost = true;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_DEVICE_LOST, d->id, EVT_FAIL, 1, 0);
            continue;
        }
        unsigned cur_speed = read_speed_at(d->sysfs_path, "current_link_speed");
        unsigned cur_width = read_uint_at(d->sysfs_path, "current_link_width");
        observe_loaded_link(d, events, cur_speed, cur_width);
    }
}

enum status bus_finalize(struct pcie_report *r, struct event_log *events)
{
    if (!r) return UNAVAILABLE;
#ifdef BUS_TEST
    bus_fixture_finalize(r);
#endif
    r->width_downgraded = 0;
    r->speed_degraded = 0;
    r->aer_cor_devices = 0;
    r->aer_uncor_devices = 0;
    r->aer_lost_devices = 0;
    r->lost_devices = 0;

    if (!r->count) {
        report("PCIe & bus integrity: N/A (no PCIe link or AER telemetry)\n");
        r->status = UNAVAILABLE;
        return UNAVAILABLE;
    }

    report("--- PCIe & Bus Integrity ---\n");
    unsigned passed = 0, warned = 0, failed = 0;
    for (unsigned i = 0; i < r->count; ++i) {
        struct pcie_device *d = &r->rows[i];
#ifndef BUS_TEST
        if (!d->lost && access(d->sysfs_path, F_OK) != 0) {
            d->lost = true;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_DEVICE_LOST, d->id, EVT_FAIL, 1, 0);
        }
        if (!d->lost) {
            unsigned cur_speed = read_speed_at(d->sysfs_path, "current_link_speed");
            unsigned cur_width = read_uint_at(d->sysfs_path, "current_link_width");
            d->final_state = (struct pcie_link_state){cur_speed, cur_width};
            if (d->last_seen.width && cur_width && cur_width != d->last_seen.width) {
                ++d->width_changes;
                event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_WIDTH_CHANGE, d->id,
                              cur_width < d->last_seen.width ? EVT_WARN : EVT_INFO,
                              d->last_seen.width, cur_width);
            }
            read_aer_set(d->sysfs_path, &d->cor_after, &d->nonfatal_after, &d->fatal_after);
        }
        if (*d->upstream) {
            read_upstream_aer(
                d->upstream, &d->up_cor_after, &d->up_nonfatal_after, &d->up_fatal_after,
                &d->rp_cor_after_ok, &d->rp_cor_after,
                &d->rp_nf_after_ok, &d->rp_nf_after,
                &d->rp_fat_after_ok, &d->rp_fat_after);
        }
#endif
        enum status st = pcie_eval_device(d);
        if (d->lost) ++r->lost_devices;
        if (d->aer_lost) {
            ++r->aer_lost_devices;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_AER_LOST, d->id, EVT_WARN, 1, 0);
        }
        uint64_t eff_fat = max_u64(d->fatal_delta, d->up_fatal_delta);
        uint64_t eff_nf = max_u64(d->nonfatal_delta, d->up_nonfatal_delta);
        uint64_t eff_cor = max_u64(d->cor_delta, d->up_cor_delta);
        if (eff_fat > 0) {
            ++r->aer_uncor_devices;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_AER_FATAL, d->id, EVT_FAIL,
                          d->fatal_delta > 0 ? d->fatal_before.total : d->rp_fat_before,
                          d->fatal_delta > 0 ? d->fatal_after.total : d->rp_fat_before + eff_fat);
        }
        if (eff_nf > 0) {
            if (!eff_fat) ++r->aer_uncor_devices;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_AER_NONFATAL, d->id, EVT_FAIL,
                          d->nonfatal_delta > 0 ? d->nonfatal_before.total : d->rp_nf_before,
                          d->nonfatal_delta > 0 ? d->nonfatal_after.total : d->rp_nf_before + eff_nf);
        }
        if (eff_cor > 0) {
            ++r->aer_cor_devices;
            event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_AER_COR, d->id, EVT_WARN,
                          d->cor_delta > 0 ? d->cor_before.total : d->rp_cor_before,
                          d->cor_delta > 0 ? d->cor_after.total : d->rp_cor_before + eff_cor);
        }
        if (d->has_upstream_caps) {
            unsigned obs_w = d->loaded_observed ? d->loaded_worst.width : d->final_state.width;
            if (obs_w && d->eff_max.width && obs_w < d->eff_max.width) {
                ++r->width_downgraded;
                event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_WIDTH_DEGRADED, d->id, EVT_WARN,
                              d->eff_max.width, obs_w);
            }
            if (d->loaded_observed && d->loaded_best.speed && d->eff_max.speed &&
                d->loaded_best.speed < d->eff_max.speed) {
                ++r->speed_degraded;
                event_log_add(events, EVT_SRC_PCIE, EVT_PCIE_SPEED_DEGRADED, d->id, EVT_WARN,
                              d->eff_max.speed, d->loaded_best.speed);
            }
        }
        if (st == FAIL) ++failed;
        else if (st == WARN) ++warned;
        else if (st == PASS) ++passed;

        char load_str[32] = "not-sampled";
        if (d->loaded_observed) {
            snprintf(load_str, sizeof load_str, "%s x%u",
                     speed_gen_label(d->loaded_best.speed), d->loaded_worst.width);
        }
        report("PCIe %s %s (%s) | upstream=%s | max=%s x%u | init=%s x%u load=%s final=%s x%u | "
               "AER cor=+%" PRIu64 " nf=+%" PRIu64 " fatal=+%" PRIu64 " up_cor=+%" PRIu64
               " up_nf=+%" PRIu64 " up_fatal=+%" PRIu64 " (%s) | width_chg=%u | %s\n",
               status_name(st), d->addr, d->class_name,
               *d->upstream ? d->upstream : "N/A",
               speed_gen_label(d->eff_max.speed), d->eff_max.width,
               speed_gen_label(d->initial.speed), d->initial.width,
               load_str,
               speed_gen_label(d->final_state.speed), d->final_state.width,
               d->cor_delta, d->nonfatal_delta, d->fatal_delta,
               d->up_cor_delta, d->up_nonfatal_delta, d->up_fatal_delta,
               (d->aer_available || d->up_aer_available) ? "AER" : "no-AER",
               d->width_changes, d->reason ? d->reason : "ok");
        if (st == WARN || st == FAIL) {
            report("PCIe advisory %s: communication instability observed; inspect seating, connector and bus path before replacing component\n",
                   d->addr);
        }
    }

    if (failed) r->status = FAIL;
    else if (warned) r->status = WARN;
    else if (r->overflow || r->aer_lost_devices) r->status = UNAVAILABLE;
    else if (passed) r->status = PASS;
    else r->status = UNAVAILABLE;

    report("PCIe & bus integrity: %s | devices=%u monitored_load=%s aer=%s | "
           "width_down=%u speed_down=%u aer_cor=%u aer_uncor=%u aer_lost=%u lost=%u%s\n",
           status_name(r->status), r->count,
           r->monitored_load ? "yes" : "no",
           r->aer_supported_any ? "available" : "unavailable",
           r->width_downgraded, r->speed_degraded,
           r->aer_cor_devices, r->aer_uncor_devices, r->aer_lost_devices, r->lost_devices,
           r->overflow ? " (device limit reached)" : "");
    return r->status;
}

enum status pcie_audit(void)
{
    struct pcie_report r;
    bus_discover(&r, NULL);
    return bus_finalize(&r, NULL);
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool bus_json(const struct pcie_report *r, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!r || (!r->count && !r->overflow)) return true;
    ADD("  \"bus_integrity\":{\"status\":\"%s\",\"aer_available\":%s,\"monitored_under_load\":%s,"
        "\"overflow\":%s,\"devices\":[",
        status_name(r->status), r->aer_supported_any ? "true" : "false",
        r->monitored_load ? "true" : "false", r->overflow ? "true" : "false");
    for (unsigned i = 0; i < r->count; ++i) {
        const struct pcie_device *d = &r->rows[i];
        ADD("%s{\"id\":%u,\"address\":\"%s\",\"upstream\":\"%s\",\"class\":\"%s\","
            "\"vendor_id\":\"0x%04x\",\"device_id\":\"0x%04x\","
            "\"upstream_caps\":%s,\"max_speed_gts\":%u,\"max_width\":%u,"
            "\"effective_speed_gts\":%u,\"effective_width\":%u,"
            "\"initial_speed_gts\":%u,\"initial_width\":%u,"
            "\"loaded_observed\":%s,\"loaded_max_speed_gts\":%u,\"loaded_min_width\":%u,"
            "\"final_speed_gts\":%u,\"final_width\":%u,"
            "\"width_changes\":%u,\"speed_changes\":%u,"
            "\"aer_available\":%s,\"upstream_aer_available\":%s,\"aer_lost\":%s,"
            "\"aer_correctable_delta\":%" PRIu64 ","
            "\"aer_nonfatal_delta\":%" PRIu64 ",\"aer_fatal_delta\":%" PRIu64 ","
            "\"upstream_aer_correctable_delta\":%" PRIu64 ","
            "\"upstream_aer_nonfatal_delta\":%" PRIu64 ",\"upstream_aer_fatal_delta\":%" PRIu64 ","
            "\"aer_rx_err_delta\":%" PRIu64 ",\"aer_bad_tlp_delta\":%" PRIu64 ","
            "\"aer_bad_dllp_delta\":%" PRIu64 ",\"aer_replay_timeout_delta\":%" PRIu64 ","
            "\"aer_cmplt_timeout_delta\":%" PRIu64 ",\"aer_surprise_down_delta\":%" PRIu64 ","
            "\"aer_dlp_delta\":%" PRIu64 ",\"lost\":%s,\"status\":\"%s\",\"reason\":\"%s\"}",
            i ? "," : "", (unsigned)d->id, d->addr, *d->upstream ? d->upstream : "",
            d->class_name, (unsigned)d->vendor_id, (unsigned)d->device_id,
            d->has_upstream_caps ? "true" : "false",
            d->dev_max.speed, d->dev_max.width,
            d->eff_max.speed, d->eff_max.width,
            d->initial.speed, d->initial.width,
            d->loaded_observed ? "true" : "false",
            d->loaded_best.speed, d->loaded_worst.width,
            d->final_state.speed, d->final_state.width,
            d->width_changes, d->speed_changes,
            d->aer_available ? "true" : "false",
            d->up_aer_available ? "true" : "false",
            d->aer_lost ? "true" : "false",
            d->cor_delta, d->nonfatal_delta, d->fatal_delta,
            d->up_cor_delta, d->up_nonfatal_delta, d->up_fatal_delta,
            d->rx_err_delta, d->bad_tlp_delta, d->bad_dllp_delta,
            d->replay_timeout_delta, d->cmplt_timeout_delta,
            d->surprise_down_delta, d->dlp_delta,
            d->lost ? "true" : "false", status_name(d->result),
            d->reason ? d->reason : "ok");
    }
    ADD("]},\n");
    return true;
}
