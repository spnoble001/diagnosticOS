#define _GNU_SOURCE
#include "engine.h"
#include "ui.h"
#include "output.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define REGION (4ULL * 1024 * 1024)
#define ALIGNMENT 4096

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* Spread non-overlapping requests across all complete 4 KiB blocks. */
uint64_t sample_offset(uint64_t size, unsigned count, unsigned i)
{
    if (count <= 1 || size < REGION) return 0;
    return ((size - REGION) / ALIGNMENT * i / (count - 1)) * ALIGNMENT;
}

static bool recheck(struct drive *d, struct event_log *events)
{
    d->after = read_health(d, true);
    d->rechecked = true;
    if (d->after.temp > d->peak) d->peak = d->after.temp;
    if (d->after.status != PASS || (d->before.temp >= 0 && d->after.temp < 0)) {
        d->result = d->after.status == PASS ? UNAVAILABLE : d->after.status;
        d->reason = "health_changed";
        if (d->after.temp >= 0)
            report("%s SMART %s during sampling | temp=%d C\n",
                   d->name, status_name(d->after.status), d->after.temp);
        else
            report("%s SMART %s during sampling | temp=N/A\n",
                   d->name, status_name(d->after.status));
        return false;
    }
    if (d->after.errors > d->before.errors) {
        d->result = WARN;
        d->reason = "new_error_log_entries";
        report("%s SMART WARN during sampling | error_entries=%" PRId64 " -> %" PRId64 "\n",
               d->name, d->before.errors, d->after.errors);
        return false;
    }
    if (!d->nvme && d->before.udma_crc >= 0 && d->after.udma_crc > d->before.udma_crc) {
        d->result = WARN;
        d->reason = "sata_crc_delta";
        report("%s SATA UDMA CRC increased during sampling | %" PRId64 " -> %" PRId64
               " (check cable, connector and bus integrity)\n",
               d->name, d->before.udma_crc, d->after.udma_crc);
        event_log_add(events, EVT_SRC_SATA, EVT_SATA_CRC_DELTA, 0, EVT_WARN,
                      (uint64_t)d->before.udma_crc, (uint64_t)d->after.udma_crc);
        return false;
    }
    return true;
}

void sample_drive(struct drive *d, struct storage_report *r,
                  struct pcie_report *bus, struct event_log *events)
{
    bool extended = r->mode == EXTENDED;
    char path[64];
    snprintf(path, sizeof path, "/dev/%s", d->block);
    d->result = UNAVAILABLE;
    d->reason = "direct_io_unavailable";
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_DIRECT | O_NOFOLLOW);
    if (fd < 0) return;
    int logical = 0;
    void *buf = NULL;
    if (ioctl(fd, BLKGETSIZE64, &d->capacity) || ioctl(fd, BLKSSZGET, &logical) ||
        logical <= 0 || ALIGNMENT % logical || d->capacity < ALIGNMENT ||
        d->capacity > INT64_MAX || posix_memalign(&buf, ALIGNMENT, REGION)) goto done;
    unsigned limit = extended ? 256 : 64;
    d->regions = d->capacity / REGION < limit ? d->capacity / REGION : limit;
    if (!d->regions) d->regions = 1;
    size_t len = d->capacity < REGION ? d->capacity / ALIGNMENT * ALIGNMENT : REGION;
    d->target = len * d->regions;
    report("%s | %s read | %u regions | Q/Esc to stop\n", d->block,
           extended ? "Extended" : "Safe", d->regions);
    ui_storage_tick(d->block, 0, d->regions, d->before.temp);
    uint64_t start = now_us(), next_check = start + 1000000, next_ui = start + 250000;
    uint64_t deadline = start + (extended ? 60000000 : 10000000);
    const char *pci = *d->pci_addr ? d->pci_addr : NULL;
    for (unsigned i = 0; i < d->regions; i++) {
        if (ui_test_cancel()) {
            r->cancelled = true;
            d->reason = "cancelled";
            break;
        }
        if (now_us() >= next_check) {
            if (pci) bus_sample_load(bus, events, pci);
            if (!recheck(d, events)) break;
            next_check = now_us() + 1000000;
        }
        uint64_t t = now_us();
        if (t >= deadline) {
            d->reason = "time_budget";
            break;
        }
        d->offset = sample_offset(d->capacity, d->regions, i);
        ssize_t got = pread(fd, buf, len, (off_t)d->offset);
        int err = errno;
        uint64_t now = now_us();
        uint64_t latency = now - t;
        if (latency > d->max_us) d->max_us = latency;
        if (got > 0) d->bytes += got;
        if (got != (ssize_t)len) {
            d->error = got < 0 ? err : EIO;
            /* Linux maps BLK_STS_MEDIUM to ENODATA and protection to EILSEQ. */
            d->result = (d->error == EIO || d->error == ENODATA || d->error == EILSEQ)
                        ? FAIL : UNAVAILABLE;
            d->reason = got < 0 ? "read_error" : "short_read";
            if (d->result == FAIL)
                event_log_add(events, EVT_SRC_STORAGE, EVT_STORAGE_READ_ERROR, 0,
                              EVT_FAIL, d->offset, (uint64_t)d->error);
            break;
        }
        d->completed++;
        if (i == 0 && pci) bus_sample_load(bus, events, pci);
        if (now >= next_ui || d->completed == d->regions) {
            ui_storage_tick(d->block, d->completed, d->regions,
                            d->rechecked ? d->after.temp : d->before.temp);
            next_ui = now + 250000;
        }
    }
    if (pci) bus_sample_load(bus, events, pci);
    d->elapsed_ms = (now_us() - start) / 1000;
    if (d->completed == d->regions && recheck(d, events)) {
        d->result = PASS;
        d->reason = "sample_complete";
    }
done:
    free(buf);
    close(fd);
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

static int health_json(const struct health *h, char *out, size_t cap)
{
    return snprintf(out, cap, "{\"status\":\"%s\",\"temp_c\":%d,\"used_pct\":%d,"
        "\"spare_pct\":%d,\"threshold_pct\":%d,\"critical\":%d,"
        "\"warning_minutes\":%" PRId64 ",\"critical_minutes\":%" PRId64 ","
        "\"power_on_hours\":%" PRId64 ",\"cycles\":%" PRId64 ",\"unsafe_shutdowns\":%" PRId64
        ",\"error_entries\":%" PRId64 ",\"media_errors\":%" PRId64 ",\"reallocated\":%" PRId64
        ",\"pending\":%" PRId64 ",\"uncorrectable\":%" PRId64 ",\"udma_crc\":%" PRId64 "}",
        status_name(h->status), h->temp, h->used, h->spare, h->threshold, h->critical,
        h->warning_minutes, h->critical_minutes, h->hours, h->cycles, h->unsafe, h->errors, h->media, h->reallocated, h->pending, h->uncorrectable, h->udma_crc);
}

bool storage_json(const struct storage_report *r, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!r->count && !r->overflow) return true;
    ADD("  \"storage_integrity\":{\"mode\":\"%s\",\"overflow\":%s,\"devices\":[",
        r->mode == SAFE ? "safe" : r->mode == EXTENDED ? "extended" : "passive",
        r->overflow ? "true" : "false");
    for (unsigned i = 0; i < r->count; ++i) {
        const struct drive *d = &r->rows[i];
        char before[640], after[640] = "null";
        int a = health_json(&d->before, before, sizeof before);
        int b = d->rechecked ? health_json(&d->after, after, sizeof after) : 0;
        if (a < 0 || a >= (int)sizeof before || b < 0 || b >= (int)sizeof after) return false;
        ADD("%s{\"device\":\"%s\",\"block\":\"%s\",\"status\":\"%s\",\"reason\":\"%s\","
            "\"before\":%s,\"after\":%s,\"capacity_bytes\":%" PRIu64 ",\"target_bytes\":%" PRIu64
            ",\"read_bytes\":%" PRIu64 ",\"regions\":%u,\"completed\":%u,\"elapsed_ms\":%" PRIu64
            ",\"max_read_us\":%" PRIu64 ",\"last_offset\":%" PRIu64 ",\"errno\":%d,\"peak_c\":%d}",
            i ? "," : "", d->name, d->block, status_name(d->result), d->reason,
            before, after, d->capacity, d->target, d->bytes, d->regions, d->completed,
            d->elapsed_ms, d->max_us, d->offset, d->error, d->peak);
    }
    ADD("]},\n");
    return true;
}
