#include "audit.h"
#include "output.h"
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *mem_type_name(uint8_t type)
{
    switch (type) {
    case 0x18: return "DDR3";
    case 0x1A: return "DDR4";
    case 0x1B: return "LPDDR";
    case 0x1C: return "LPDDR2";
    case 0x1D: return "LPDDR3";
    case 0x1E: return "LPDDR4";
    case 0x22: return "DDR5";
    case 0x23: return "LPDDR5";
    default: return "unknown";
    }
}

static bool is_replaceable_form(uint8_t ff)
{
    return ff == 0x09 || ff == 0x0C || ff == 0x0D || ff == 0x0E || ff == 0x0F; /* DIMM, RIMM, SODIMM, SRIMM, FB-DIMM */
}

static bool is_soldered_form(uint8_t ff)
{
    return ff == 0x0B || ff == 0x05 || ff == 0x10; /* Row of chips, Chip, Die */
}

static size_t next_record(const uint8_t *buf, size_t len, size_t off, uint8_t slen)
{
    size_t pos = off + slen;
    while (pos + 1 < len && !(buf[pos] == 0 && buf[pos + 1] == 0))
        ++pos;
    return (pos + 1 < len) ? (pos + 2) : len;
}

static bool has_handle(const uint16_t *handles, size_t count, uint16_t h)
{
    for (size_t i = 0; i < count; ++i)
        if (handles[i] == h) return true;
    return false;
}

bool smbios_parse_memory(const uint8_t *buf, size_t len, struct mem_layout *out)
{
    if (!buf || !out || len < 4) return false;
    memset(out, 0, sizeof *out);

    uint16_t sys_handles[16];
    size_t handle_count = 0;

    /* Pass 1: collect valid Type 16 system-board / system-memory array handles. */
    for (size_t off = 0; off + 4 <= len; ) {
        uint8_t type = buf[off];
        uint8_t slen = buf[off + 1];
        if (slen < 4 || off + slen > len || type == 127) break;
        if (type == 16 && slen >= 15 && buf[off + 4] == 0x03 && buf[off + 5] == 0x03) {
            ++out->arrays;
            out->slots_reported += read_le16(buf + off + 13);
            if (handle_count < sizeof sys_handles / sizeof sys_handles[0])
                sys_handles[handle_count++] = read_le16(buf + off + 2);
        }
        off = next_record(buf, len, off, slen);
    }

    /* Pass 2: parse Type 17 records belonging to system-memory arrays. */
    for (size_t off = 0; off + 4 <= len; ) {
        uint8_t type = buf[off];
        uint8_t slen = buf[off + 1];
        if (slen < 4 || off + slen > len || type == 127) break;
        if (type == 17 && slen >= 15) {
            uint16_t array_handle = read_le16(buf + off + 4);
            if (handle_count > 0 && !has_handle(sys_handles, handle_count, array_handle)) {
                off = next_record(buf, len, off, slen);
                continue;
            }
            ++out->devices_seen;
            uint16_t raw_size = read_le16(buf + off + 12);
            uint64_t mib = 0;
            bool populated = false;
            if (raw_size == 0x0000) {
                ++out->empty_slots;
            } else if (raw_size == 0xFFFF) {
                populated = true;
                ++out->unknown_size_modules;
            } else if (raw_size == 0x7FFF) {
                populated = true;
                if (slen >= 32) mib = read_le32(buf + off + 28) & 0x7FFFFFFFu;
                else ++out->unknown_size_modules;
            } else if (raw_size & 0x8000u) {
                populated = true;
                mib = (raw_size & 0x7FFFu) / 1024u;
            } else {
                populated = true;
                mib = raw_size;
            }

            uint8_t ff = buf[off + 14];
            if (populated) {
                ++out->populated;
                out->total_mib += mib;
                if (is_replaceable_form(ff)) ++out->replaceable_populated;
                else if (is_soldered_form(ff)) ++out->soldered_populated;
                else ++out->unknown_form;

                if (slen >= 19 && !out->mem_type && buf[off + 18] > 0x02)
                    out->mem_type = buf[off + 18];

                unsigned speed = 0;
                if (slen >= 34) {
                    uint16_t cfg = read_le16(buf + off + 32);
                    if (cfg && cfg != 0xFFFFu) speed = cfg;
                }
                if (!speed && slen >= 23) {
                    uint16_t rated = read_le16(buf + off + 21);
                    if (rated && rated != 0xFFFFu) speed = rated;
                }
                if (speed && !out->speed_mts) out->speed_mts = speed;
            } else {
                if (is_replaceable_form(ff)) ++out->replaceable_empty;
                else if (!is_soldered_form(ff)) ++out->unknown_form;
            }
        }
        off = next_record(buf, len, off, slen);
    }

    out->layout_inconsistent = (out->arrays == 0) ||
                               (out->slots_reported != out->devices_seen) ||
                               (out->unknown_size_modules > 0);
    return out->arrays > 0 || out->devices_seen > 0;
}

bool smbios_read_memory(struct mem_layout *out)
{
    if (!out) return false;
    int fd = open("/sys/firmware/dmi/tables/DMI", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t cap = 65536;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t len = 0;
    for (;;) {
        if (len == cap) {
            if (cap >= 1024 * 1024) break;
            size_t next = cap * 2;
            uint8_t *tmp = realloc(buf, next);
            if (!tmp) break;
            buf = tmp;
            cap = next;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(fd);

    bool ok = smbios_parse_memory(buf, len, out);
    free(buf);
    return ok;
}

void smbios_report(void)
{
    struct mem_layout m;
    if (!smbios_read_memory(&m)) {
        report("SMBIOS RAM: N/A (table unavailable or no Type 16/17 records)\n");
        return;
    }

    unsigned slots = m.slots_reported ? m.slots_reported : m.devices_seen;
    report("SMBIOS RAM: %" PRIu64 " MiB%s | populated=%u/%u type=%s speed=%u MT/s | "
           "replaceable=%u empty_replaceable=%u soldered=%u unknown_form=%u%s\n",
           m.total_mib, m.unknown_size_modules ? " (partial)" : "",
           m.populated, slots, mem_type_name(m.mem_type), m.speed_mts,
           m.replaceable_populated, m.replaceable_empty, m.soldered_populated,
           m.unknown_form, m.layout_inconsistent ? " | layout=inconsistent" : "");
}
