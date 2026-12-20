#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "status.h"
#define STORAGE_LIMIT 16
#define STORAGE_JSON_SIZE (2048 * STORAGE_LIMIT + 256)
enum read_mode { PASSIVE, SAFE, EXTENDED };
struct health {
    enum status status;
    int temp, used, spare, threshold, critical;
    int64_t warning_minutes, critical_minutes;
    int64_t hours, cycles, unsafe, errors, media, reallocated, pending, uncorrectable, udma_crc;
};
struct drive {
    char name[32], block[32], pci_addr[24];
    bool nvme, rechecked;
    struct health before, after;
    enum status result;
    const char *reason;
    uint64_t capacity, target, bytes, elapsed_ms, max_us, offset;
    unsigned regions, completed;
    int error, peak;
};
struct storage_report {
    struct drive rows[STORAGE_LIMIT];
    unsigned count;
    enum read_mode mode;
    bool overflow, cancelled;
};
struct summary;
struct pcie_report;
struct event_log;
enum status assess_storage(struct summary *s, struct storage_report *r, enum read_mode mode,
                           struct pcie_report *bus, struct event_log *events);
struct health read_health(const struct drive *d, bool quiet);
void sample_drive(struct drive *d, struct storage_report *r,
                  struct pcie_report *bus, struct event_log *events);
bool storage_json(const struct storage_report *r, char *out, size_t cap);
uint64_t sample_offset(uint64_t size, unsigned count, unsigned i);
