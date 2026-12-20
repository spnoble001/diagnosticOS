#include "engine.h"
#include "export.h"
#include "ui.h"
#include <stdlib.h>
#include "output.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/nvme_ioctl.h>
#include <scsi/sg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool nonzero(const uint8_t *p, size_t count)
{
    while (count--) if (*p++) return true;
    return false;
}

static uint64_t read_le48(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 5; i >= 0; --i)
        v = (v << 8) | p[i];
    return v;
}

struct ata_counts {
    unsigned attrs_seen;
    bool has_reallocated;
    bool has_pending;
    bool has_uncorrectable;
    uint64_t reallocated;
    uint64_t pending;
    uint64_t uncorrectable;
};

static bool ata_checksum_valid(const uint8_t *data, size_t len)
{
    if (!data || len < 512) return false;
    uint8_t sum = 0;
    for (size_t i = 0; i < 512; ++i) sum = (uint8_t)(sum + data[i]);
    return sum == 0;
}

static struct ata_counts parse_ata_counts(const uint8_t *data)
{
    struct ata_counts c = {0};
    for (size_t i = 0; i < 30; ++i) {
        const uint8_t *attr = data + 2 + i * 12;
        uint8_t id = attr[0];
        if (id == 0) continue;
        ++c.attrs_seen;
        uint64_t raw = read_le48(attr + 5);
        if (id == 5) {
            c.has_reallocated = true;
            if (raw > c.reallocated) c.reallocated = raw;
        } else if (id == 197) {
            c.has_pending = true;
            if (raw > c.pending) c.pending = raw;
        } else if (id == 198) {
            c.has_uncorrectable = true;
            if (raw > c.uncorrectable) c.uncorrectable = raw;
        }
    }
    return c;
}

enum status nvme_health(const uint8_t *log, size_t len)
{
    if (!log || len < 512 || !nonzero(log, 512)) return UNAVAILABLE;
    if (log[0] || nonzero(log + 160, 16)) return FAIL;
    if (log[3] > 100 || log[4] > 100) return UNAVAILABLE;
    if (log[3] < log[4]) return FAIL;
    unsigned kelvin = log[1] | (unsigned)log[2] << 8;
    return log[5] >= 80 || (kelvin >= 343 && kelvin != 65535) ? WARN : PASS;
}

static int ata_temp_c(const uint8_t *data)
{
    int fallback = -1;
    for (unsigned i = 0; i < 30; ++i) {
        const uint8_t *attr = data + 2 + i * 12;
        if (attr[0] == 194 && attr[5] && attr[5] < 150) return attr[5];
        if (attr[0] == 190 && attr[5] && attr[5] < 150 && fallback < 0) fallback = attr[5];
    }
    return fallback;
}

enum status ata_health(const uint8_t *data, size_t len, bool threshold_exceeded)
{
    if (threshold_exceeded) return FAIL;
    if (!data || len < 512 || !nonzero(data, 512)) return UNAVAILABLE;
    if (!ata_checksum_valid(data, len)) return UNAVAILABLE;
    struct ata_counts c = parse_ata_counts(data);
    if (!c.has_reallocated && !c.has_pending && !c.has_uncorrectable)
        return UNAVAILABLE;
    if ((c.has_pending && c.pending) ||
        (c.has_uncorrectable && c.uncorrectable))
        return FAIL;
    int temp = ata_temp_c(data);
    return (c.has_reallocated && c.reallocated) || temp >= 60 ? WARN : PASS;
}

/* Saturate wide counters instead of wrapping them to a false zero. */
static int64_t counter(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof value);
    return nonzero(p + 8, 8) || value > INT64_MAX ? INT64_MAX : (int64_t)value;
}

static enum status probe_nvme(const char *name, struct health *h, bool quiet)
{
    char path[64];
    if (snprintf(path, sizeof path, "/dev/%s", name) >= (int)sizeof path)
        return UNAVAILABLE;
    uint8_t log[512] = {0};
    /* NVMe Get Log Page, SMART/Health, all namespaces, retain events. */
    struct nvme_admin_cmd cmd = {
        .opcode = 0x02, .nsid = UINT32_MAX, .addr = (uintptr_t)log,
        .data_len = sizeof log, .cdw10 = (127u << 16) | (1u << 15) | 2u,
        .timeout_ms = 3000
    };
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    int rc = fd < 0 ? -1 : ioctl(fd, NVME_IOCTL_ADMIN_CMD, &cmd);
    int error = errno;
    if (fd >= 0) close(fd);
    if (rc) {
        if (!quiet) {
            if (rc < 0) report("%s SMART N/A | %s\n", name, strerror(error));
            else report("%s SMART N/A | controller status 0x%x\n", name, (unsigned)rc);
        }
        return UNAVAILABLE;
    }
    enum status result = nvme_health(log, sizeof log);
    if (result != UNAVAILABLE) {
        h->used = log[5];
        h->critical = log[0];
        h->spare = log[3];
        h->threshold = log[4];
        int kelvin = log[1] | log[2] << 8;
        if (kelvin >= 273 && kelvin < 65535) h->temp = kelvin - 273;
        h->cycles = counter(log + 112);
        h->hours = counter(log + 128);
        h->unsafe = counter(log + 144);
        h->media = counter(log + 160);
        h->errors = counter(log + 176);
        uint32_t minutes[2];
        memcpy(minutes, log + 192, sizeof minutes);
        h->warning_minutes = minutes[0];
        h->critical_minutes = minutes[1];
    }
    if (!quiet) {
        if (result == UNAVAILABLE) report("%s SMART N/A | invalid log\n", name);
        else report("%s SMART %s | used=%u%% critical=0x%02x media errors=%s\n",
                    name, status_name(result), log[5], log[0],
                    nonzero(log + 160, 16) ? "yes" : "no");
    }
    return result;
}

static int ata_smart_status(int fd, bool *exceeded)
{
    /* SCSI ATA PASS-THROUGH (16): SMART RETURN STATUS (0xB0 / 0xDA). */
    uint8_t cdb[16] = {
        0x85, 3u << 1, 0x20, 0, 0xDA, 0, 0, 0, 0, 0, 0x4F, 0, 0xC2, 0, 0xB0, 0
    };
    uint8_t sense[64] = {0};
    sg_io_hdr_t io = {
        .interface_id = 'S',
        .dxfer_direction = SG_DXFER_NONE,
        .cmd_len = sizeof cdb,
        .mx_sb_len = sizeof sense,
        .cmdp = cdb,
        .sbp = sense,
        .timeout = 3000
    };
    if (ioctl(fd, SG_IO, &io) < 0) return -1;
    if (io.host_status || (io.driver_status & ~0x08u)) return -2;
    if (io.sb_len_wr < 8 || (sense[0] != 0x72 && sense[0] != 0x73)) return -2;
    size_t limit = io.sb_len_wr;
    size_t extra = (size_t)sense[7] + 8;
    if (extra < limit) limit = extra;
    for (size_t off = 8; off + 2 <= limit; ) {
        uint8_t type = sense[off];
        uint8_t dlen = sense[off + 1];
        if (off + 2 + dlen > limit) break;
        if (type == 0x09 && dlen >= 12) {
            uint8_t lba_mid = sense[off + 9];
            uint8_t lba_high = sense[off + 11];
            uint8_t ata_status = sense[off + 13];
            if (ata_status & 0x01) return -2;
            if (lba_mid == 0x4F && lba_high == 0xC2) {
                *exceeded = false;
                return 0;
            }
            if (lba_mid == 0xF4 && lba_high == 0x2C) {
                *exceeded = true;
                return 0;
            }
            return -2;
        }
        off += (size_t)dlen + 2;
    }
    return -2;
}

static int ata_smart_read_data(int fd, uint8_t data[512])
{
    /* SCSI ATA PASS-THROUGH (16): SMART READ DATA (0xB0 / 0xD0). */
    uint8_t cdb[16] = {
        0x85, 4u << 1, 0x0E, 0, 0xD0, 0, 1, 0, 0, 0, 0x4F, 0, 0xC2, 0, 0xB0, 0
    };
    uint8_t sense[64] = {0};
    sg_io_hdr_t io = {
        .interface_id = 'S',
        .dxfer_direction = SG_DXFER_FROM_DEV,
        .cmd_len = sizeof cdb,
        .mx_sb_len = sizeof sense,
        .dxfer_len = 512,
        .dxferp = data,
        .cmdp = cdb,
        .sbp = sense,
        .timeout = 3000
    };
    if (ioctl(fd, SG_IO, &io) < 0) return -1;
    if (io.host_status || (io.driver_status & ~0x08u) || io.status || io.resid != 0)
        return -2;
    return 0;
}

static enum status probe_ata(const char *name, struct health *h, bool quiet)
{
    char path[64];
    if (snprintf(path, sizeof path, "/dev/%s", name) >= (int)sizeof path)
        return UNAVAILABLE;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (!quiet) report("%s SMART N/A | %s\n", name, strerror(errno));
        return UNAVAILABLE;
    }
    bool exceeded = false;
    int status_rc = ata_smart_status(fd, &exceeded);
    int status_err = errno;
    if (status_rc != 0) {
        close(fd);
        if (!quiet) {
            if (status_rc == -1) report("%s SMART N/A | %s\n", name, strerror(status_err));
            else report("%s SMART N/A | ATA pass-through unavailable\n", name);
        }
        return UNAVAILABLE;
    }
    uint8_t data[512] = {0};
    int data_rc = ata_smart_read_data(fd, data);
    int data_err = errno;
    close(fd);
    if (data_rc != 0 && !exceeded) {
        if (!quiet) {
            if (data_rc == -1) report("%s SMART N/A | %s\n", name, strerror(data_err));
            else report("%s SMART N/A | SMART data unavailable\n", name);
        }
        return UNAVAILABLE;
    }
    enum status result = ata_health(data, data_rc == 0 ? sizeof data : 0, exceeded);
    if (result == UNAVAILABLE) {
        if (!quiet) {
            if (data_rc == 0 && nonzero(data, sizeof data) && !ata_checksum_valid(data, sizeof data))
                report("%s SMART N/A | invalid SMART checksum\n", name);
            else
                report("%s SMART N/A | empty or incomplete SMART table\n", name);
        }
        return UNAVAILABLE;
    }
    if (data_rc == 0 && ata_checksum_valid(data, sizeof data)) {
        struct ata_counts c = parse_ata_counts(data);
        if (c.has_reallocated) h->reallocated = c.reallocated;
        if (c.has_pending) h->pending = c.pending;
        if (c.has_uncorrectable) h->uncorrectable = c.uncorrectable;
        for (unsigned i = 0; i < 30; i++) {
            const uint8_t *attr = data + 2 + i * 12;
            if (attr[0] == 9) h->hours = read_le48(attr + 5);
            if (attr[0] == 12) h->cycles = read_le48(attr + 5);
            if (attr[0] == 199) h->udma_crc = read_le48(attr + 5);
        }
        h->temp = ata_temp_c(data);
        if (!quiet) {
            char rb[24] = "N/A", pb[24] = "N/A", ub[24] = "N/A";
            if (c.has_reallocated) snprintf(rb, sizeof rb, "%" PRIu64, c.reallocated);
            if (c.has_pending) snprintf(pb, sizeof pb, "%" PRIu64, c.pending);
            if (c.has_uncorrectable) snprintf(ub, sizeof ub, "%" PRIu64, c.uncorrectable);
            report("%s SMART %s | status=%s reallocated=%s pending=%s uncorrectable=%s\n",
                   name, status_name(result), exceeded ? "exceeded" : "ok", rb, pb, ub);
        }
    } else if (!quiet) {
        report("%s SMART %s | status=exceeded\n", name, status_name(result));
    }
    return result;
}

struct health read_health(const struct drive *d, bool quiet)
{
    struct health h = {
        .status = UNAVAILABLE, .temp = -1, .used = -1, .spare = -1, .threshold = -1,
        .critical = -1, .warning_minutes = -1, .critical_minutes = -1,
        .hours = -1, .cycles = -1, .unsafe = -1, .errors = -1, .media = -1,
        .reallocated = -1, .pending = -1, .uncorrectable = -1, .udma_crc = -1
    };
    h.status = d->nvme ? probe_nvme(d->name, &h, quiet) : probe_ata(d->name, &h, quiet);
    return h;
}

static bool local_ata_block(const char *name)
{
    char path[128], real[4096];
    snprintf(path, sizeof path, "/sys/block/%.31s", name);
    return realpath(path, real) && !strstr(real, "/usb") && strstr(real, "/ata") != NULL;
}

static bool empty_removable_usb(const char *name)
{
    char path[128], real[4096];
    snprintf(path, sizeof path, "/sys/block/%.31s", name);
    if (!realpath(path, real) || !strstr(real, "/usb")) return false;
    unsigned rem = 0;
    unsigned long long sectors = 1;
    snprintf(path, sizeof path, "/sys/block/%.31s/removable", name);
    FILE *f = fopen(path, "r");
    if (!f || fscanf(f, "%u", &rem) != 1) {
        if (f) fclose(f);
        return false;
    }
    fclose(f);
    if (!rem) return false;
    snprintf(path, sizeof path, "/sys/block/%.31s/size", name);
    f = fopen(path, "r");
    if (!f || fscanf(f, "%llu", &sectors) != 1) {
        if (f) fclose(f);
        return false;
    }
    fclose(f);
    return sectors == 0;
}

static bool local_nvme_controller(const char *controller)
{
    char path[128], real[4096];
    snprintf(path, sizeof path, "/sys/class/nvme/%.31s", controller);
    return realpath(path, real) && !strstr(real, "/usb");
}

/* Match a single unambiguous local namespace (supports both standard and multipath sysfs). */
static void find_namespace(struct drive *d)
{
    if (!local_nvme_controller(d->name)) return;
    char dir_path[128];
    snprintf(dir_path, sizeof dir_path, "/sys/class/nvme/%.31s", d->name);
    DIR *dir = opendir(dir_path);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        const char *n = e->d_name;
        unsigned subsys = 0, ctrl = 0, ns = 0;
        char extra = 0, cand[32], blk[64];
        if (sscanf(n, "nvme%un%u%c", &subsys, &ns, &extra) == 2) {
            if (strlen(n) >= sizeof cand) {
                d->block[0] = 0;
                break;
            }
            strcpy(cand, n);
        } else if (sscanf(n, "nvme%uc%un%u%c", &subsys, &ctrl, &ns, &extra) == 3) {
            if (snprintf(cand, sizeof cand, "nvme%un%u", subsys, ns) >= (int)sizeof cand) {
                d->block[0] = 0;
                break;
            }
        } else {
            continue;
        }
        snprintf(blk, sizeof blk, "/sys/block/%s", cand);
        if (access(blk, F_OK) != 0) continue;
        if (*d->block && strcmp(d->block, cand)) {
            d->block[0] = 0;
            break;
        }
        strcpy(d->block, cand);
    }
    closedir(dir);
}

static bool looks_like_pci_bdf(const char *s)
{
    unsigned dom = 0, bus = 0, dev = 0, fn = 0;
    char extra = 0;
    return s && sscanf(s, "%x:%x:%x.%u%c", &dom, &bus, &dev, &fn, &extra) == 4;
}

static void resolve_drive_pci(struct drive *d)
{
    char path[128], real[4096];
    if (d->nvme)
        snprintf(path, sizeof path, "/sys/class/nvme/%.31s/device", d->name);
    else
        snprintf(path, sizeof path, "/sys/block/%.31s/device", d->name);
    if (!realpath(path, real)) return;
    while (*real) {
        const char *base = strrchr(real, '/');
        if (!base) break;
        if (looks_like_pci_bdf(base + 1) && strlen(base + 1) < sizeof d->pci_addr) {
            strcpy(d->pci_addr, base + 1);
            return;
        }
        if (base == real) break;
        real[base - real] = 0;
    }
}

static void check_one(struct summary *s, struct storage_report *r, const char *name, bool nvme,
                      struct pcie_report *bus, struct event_log *events)
{
    if (r->count == STORAGE_LIMIT || strlen(name) >= sizeof r->rows[0].name) {
        r->overflow = true;
        return;
    }
    struct drive *d = &r->rows[r->count++];
    strcpy(d->name, name);
    d->nvme = nvme;
    if (nvme) find_namespace(d);
    else strcpy(d->block, name);
    resolve_drive_pci(d);
    d->before = read_health(d, false);
    d->peak = d->before.temp;
    if (d->before.hours >= 0)
        report("%s power-on hours=%" PRId64 "\n", name, d->before.hours);
    if (!nvme && d->before.udma_crc >= 0)
        report("%s SATA UDMA CRC baseline=%" PRId64 "\n", name, d->before.udma_crc);
    if (nvme && d->before.status != UNAVAILABLE)
        report("%s spare=%d%% threshold=%d%% unsafe shutdowns=%" PRId64
               " error entries=%" PRId64 " critical temp minutes=%" PRId64 "\n",
               name, d->before.spare, d->before.threshold, d->before.unsafe,
               d->before.errors, d->before.critical_minutes);
    d->result = d->before.status;
    if (d->result == FAIL) {
        d->reason = "protection";
        report("%s PROTECTION MODE | prioritize data recovery, active reads blocked\n", name);
    } else if (d->result != PASS) d->reason = "health_gate";
    else if (r->mode == PASSIVE || r->cancelled || !*d->block) {
        d->reason = r->cancelled ? "cancelled" : !*d->block ? "namespace_unavailable" : "passive";
        d->result = UNAVAILABLE;
    } else sample_drive(d, r, bus, events);
    record(s, d->result);
    report("%s storage %s | %s | read=%" PRIu64 "/%" PRIu64 " bytes | regions=%u/%u | max=%" PRIu64 " us | elapsed=%" PRIu64 " ms\n",
           name, status_name(d->result), d->reason, d->bytes, d->target,
           d->completed, d->regions, d->max_us, d->elapsed_ms);
    if (d->result == FAIL && d->before.status == PASS)
        report("%s PROTECTION MODE | testing stopped, prioritize data recovery\n", name);
    if (d->error) report("Read stopped at byte %" PRIu64 " | %s\n", d->offset, strerror(d->error));
    if (d->peak >= 0) report("Drive peak temperature: %d C\n", d->peak);
}

enum status assess_storage(struct summary *s, struct storage_report *r, enum read_mode mode,
                           struct pcie_report *bus, struct event_log *events)
{
    *r = (struct storage_report){.mode = mode};
    if (mode != PASSIVE) ui_flush_input();
    DIR *dir = opendir("/sys/block");
    unsigned namespaces = 0;
    struct dirent *e;
    if (!dir) record(s, UNAVAILABLE);
    else {
        while ((e = readdir(dir))) {
            const char *n = e->d_name;
            if (!strncmp(n, "nvme", 4)) ++namespaces;
            else if (!strncmp(n, "sd", 2)) {
                if (local_ata_block(n)) check_one(s, r, n, false, bus, events);
                else if (!is_diag_usb_disk(n) && !empty_removable_usb(n)) {
                    report("%s storage N/A | unsupported or external block device\n", n);
                    record(s, UNAVAILABLE);
                }
            } else if (n[0] != '.' && strncmp(n,"loop",4) && strncmp(n,"ram",3) &&
                       strncmp(n,"zram",4) && strncmp(n,"sr",2) && strncmp(n,"dm-",3)) {
                report("%s storage N/A | unsupported block device\n", n);
                record(s, UNAVAILABLE);
            }
        }
        closedir(dir);
    }
    dir = opendir("/sys/class/nvme");
    if (dir) {
        while ((e = readdir(dir))) {
            unsigned id;
            char extra;
            if (sscanf(e->d_name, "nvme%u%c", &id, &extra) == 1)
                check_one(s, r, e->d_name, true, bus, events);
        }
        closedir(dir);
    } else if (errno != ENOENT) record(s, UNAVAILABLE);
    unsigned matched = 0;
    for (unsigned i = 0; i < r->count; ++i)
        if (r->rows[i].nvme && *r->rows[i].block) ++matched;
    if (namespaces > matched) {
        report("Storage N/A | unassigned or multiple NVMe namespaces\n");
        record(s, UNAVAILABLE);
    }
    if (r->overflow || !r->count) {
        report("Storage N/A | %s\n", r->overflow ? "device limit reached" : "no supported devices detected");
        record(s, UNAVAILABLE);
    }
    if (s->failures) return FAIL;
    if (s->missing) return UNAVAILABLE;
    return s->warnings ? WARN : PASS;
}
