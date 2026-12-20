#include "export.h"
#include "output.h"
#include "profile.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* Mixed-endian GPT GUID for d1a60500-0000-4000-8000-000000000001. */
const uint8_t DIAG_REPORTS_GPT_GUID[16] = {
    0x00, 0x05, 0xa6, 0xd1, 0x00, 0x00, 0x00, 0x40,
    0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};

const char *classify_disposition(const struct assessment *a)
{
    if (!a) return "MANUAL_REVIEW";
    if (a->cpu == FAIL || a->memory == FAIL || a->storage == FAIL ||
        a->battery == FAIL || a->thermal == FAIL || a->performance == FAIL ||
        a->pcie == FAIL || a->corporate == FAIL || a->interactive.status == FAIL)
        return "NEEDS_SERVICE";
    if (a->cpu == UNAVAILABLE || a->memory == UNAVAILABLE || a->storage == UNAVAILABLE ||
        a->thermal == UNAVAILABLE)
        return "MANUAL_REVIEW";
    if (trace_warning(&a->trace)) return "MANUAL_REVIEW";
    if (a->bus.aer_lost_devices || a->bus.overflow) return "MANUAL_REVIEW";
    if (a->periph.status == WARN) return "MANUAL_REVIEW";
    if (a->cpu == WARN || a->memory == WARN || a->storage == WARN ||
        a->battery == WARN || a->thermal == WARN || a->performance == WARN ||
        a->pcie == WARN || a->corporate == WARN)
        return "MANUAL_REVIEW";
    return "REUSE_READY";
}

void sanitize_filename(const char *src, char *dst, size_t cap)
{
    if (!dst || !cap) return;
    size_t out = 0;
    if (src) {
        for (const char *p = src; *p && out + 1 < cap; ++p) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c) || c == '-' || c == '_') dst[out++] = (char)c;
            else if (out > 0 && dst[out - 1] != '_') dst[out++] = '_';
        }
    }
    while (out > 0 && dst[out - 1] == '_') --out;
    if (out == 0) {
        snprintf(dst, cap, "unknown");
        return;
    }
    dst[out] = 0;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static bool guid_nonzero(const uint8_t g[16])
{
    for (int i = 0; i < 16; ++i)
        if (g[i]) return true;
    return false;
}

unsigned gpt_find_part_num(const uint8_t *disk_head, size_t len,
                           const uint8_t target_guid[16])
{
    if (!disk_head || !target_guid || len < 1024) return 0;
    if (memcmp(disk_head + 512, "EFI PART", 8) != 0) return 0;
    uint64_t part_lba = read_le64(disk_head + 512 + 72);
    uint32_t num_entries = read_le32(disk_head + 512 + 80);
    uint32_t entry_size = read_le32(disk_head + 512 + 84);
    if (part_lba < 2 || entry_size < 128 || entry_size > 4096) return 0;
    if (part_lba > len / 512) return 0;
    size_t table_off = (size_t)(part_lba * 512u);
    if (num_entries > 128) num_entries = 128;
    for (uint32_t i = 0; i < num_entries; ++i) {
        size_t off = table_off + (size_t)i * entry_size;
        if (off + 32 > len) break;
        if (!guid_nonzero(disk_head + off)) continue;
        if (memcmp(disk_head + off + 16, target_guid, 16) == 0)
            return i + 1u;
    }
    return 0;
}

static bool sysfs_is_usb_device(const char *sys_block_path)
{
    char resolved[PATH_MAX];
    if (!realpath(sys_block_path, resolved)) return false;
    return strstr(resolved, "/usb") != NULL;
}

static unsigned disk_diag_reports_partn(const char *block_name)
{
    char dev[128];
    if (snprintf(dev, sizeof dev, "/dev/%s", block_name) >= (int)sizeof dev)
        return 0;
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t head[34 * 512];
    size_t total = 0;
    while (total < sizeof head) {
        ssize_t n = read(fd, head + total, sizeof head - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    return gpt_find_part_num(head, total, DIAG_REPORTS_GPT_GUID);
}

bool is_diag_usb_disk(const char *block_name)
{
    if (!block_name || !*block_name) return false;
    char dir[256];
    if (snprintf(dir, sizeof dir, "/sys/block/%s", block_name) >= (int)sizeof dir)
        return false;
    if (!sysfs_is_usb_device(dir)) return false;
    return disk_diag_reports_partn(block_name) > 0;
}

bool export_write_and_verify(const char *path, const char *data, size_t len)
{
    if (!path || !data || !len) return false;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return false;

    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    if (fsync(fd) != 0) {
        close(fd);
        return false;
    }
    if (close(fd) != 0) return false;

    /* Read back and verify byte-for-byte before confirming export. */
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char *verify = malloc(len);
    if (!verify) {
        close(fd);
        return false;
    }
    off = 0;
    while (off < len) {
        ssize_t n = read(fd, verify + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(verify);
            close(fd);
            return false;
        }
        if (n == 0) break;
        off += (size_t)n;
    }
    close(fd);
    bool ok = (off == len) && (memcmp(verify, data, len) == 0);
    free(verify);
    return ok;
}

static bool find_diag_usb_partition(unsigned want_part, char *dev_out, size_t cap)
{
    DIR *d = opendir("/sys/block");
    if (!d) return false;
    bool found = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *name = e->d_name;
        if (name[0] == '.' || !strncmp(name, "loop", 4) ||
            !strncmp(name, "ram", 3) || !strncmp(name, "zram", 4) ||
            !strncmp(name, "sr", 2))
            continue;
        char dir[256];
        if (snprintf(dir, sizeof dir, "/sys/block/%s", name) >= (int)sizeof dir)
            continue;
        if (!sysfs_is_usb_device(dir)) continue;
        unsigned rep_part = disk_diag_reports_partn(name);
        if (!rep_part) continue;
        unsigned target_part = want_part ? want_part : rep_part;
        size_t nlen = strlen(name);
        const char *sep = (nlen > 0 && isdigit((unsigned char)name[nlen - 1])) ? "p" : "";
        if (found) {
            closedir(d);
            return false;
        }
        if (snprintf(dev_out, cap, "/dev/%s%s%u", name, sep, target_part) >= (int)cap ||
            access(dev_out, F_OK) != 0) {
            closedir(d);
            return false;
        }
        found = true;
    }
    closedir(d);
    return found;
}

static bool find_diag_reports_partition(char *dev_out, size_t cap)
{
    return find_diag_usb_partition(0, dev_out, cap);
}

bool find_diag_esp_partition(char *dev_out, size_t cap)
{
    return find_diag_usb_partition(1, dev_out, cap);
}

/* Read the exact UEFI artifact once, before any Linux test or writable mount. */
void session_load(struct boot_session *s)
{
    char cmdline[4096] = "", dev[128], path[96];
    FILE *f = fopen("/proc/cmdline", "r");
    if (f) {
        if (!fgets(cmdline, sizeof cmdline, f)) cmdline[0] = 0;
        fclose(f);
    }
    if (!session_parse(s, cmdline) || !s->slot ||
        !find_diag_reports_partition(dev, sizeof dev)) return;
    mkdir("/mnt", 0755);
    if (mount(dev, "/mnt", "vfat", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL))
        return;
    snprintf(path, sizeof path, "/mnt/reports/memtest-%03u.json", s->slot);
    f = fopen(path, "rb");
    if (f) {
        char *buf = malloc(SESSION_MAX_JSON + 1);
        if (buf) {
            size_t n = fread(buf, 1, SESSION_MAX_JSON + 1, f);
            s->verified = !ferror(f) && session_matches(s, buf, n);
            free(buf);
        }
        fclose(f);
    }
    if (umount("/mnt")) s->verified = false;
}

static void read_serial_tag(char *dst, size_t cap)
{
    FILE *f = fopen("/sys/class/dmi/id/product_serial", "r");
    char raw[128] = "";
    if (f) {
        if (fgets(raw, sizeof raw, f)) raw[strcspn(raw, "\r\n")] = 0;
        fclose(f);
    }
    sanitize_filename(raw, dst, cap);
}

void json_escape(const char *src, char *dst, size_t cap)
{
    if (!dst || !cap) return;
    size_t out = 0;
    if (src) {
        for (const char *p = src; *p && out + 1 < cap; ++p) {
            unsigned char c = (unsigned char)*p;
            if (c == '"' || c == '\\') {
                if (out + 2 >= cap) break;
                dst[out++] = '\\';
                dst[out++] = (char)c;
            } else if (c >= 0x20 && c < 0x7f) {
                dst[out++] = (char)c;
            } else {
                dst[out++] = ' ';
            }
        }
    }
    dst[out] = 0;
}

size_t format_assessment_json(const struct assessment *a, const char *os_version,
                              const char *kernel, const char *vendor,
                              const char *model, const char *board,
                              const char *bios, const char *serial,
                              const char *cpu_model, char *out, size_t cap)
{
    if (!a || !out || !cap) return 0;
    char ev_v[128], ev_m[128], ev_b[128], ev_bi[128], ev_s[128], ev_c[160], ev_k[128];
    json_escape(vendor ? vendor : "N/A", ev_v, sizeof ev_v);
    json_escape(model ? model : "N/A", ev_m, sizeof ev_m);
    json_escape(board ? board : "N/A", ev_b, sizeof ev_b);
    json_escape(bios ? bios : "N/A", ev_bi, sizeof ev_bi);
    json_escape(serial ? serial : "N/A", ev_s, sizeof ev_s);
    json_escape(cpu_model ? cpu_model : "N/A", ev_c, sizeof ev_c);
    json_escape(kernel ? kernel : "N/A", ev_k, sizeof ev_k);

    const char *ac_str = a->bench_ac_state == 1 ? "ac" :
                         a->bench_ac_state == 0 ? "battery" : "unknown";
    struct summary cov = coverage(a);
    const struct boot_session *s = &a->boot;
    char *drives = calloc(1, STORAGE_JSON_SIZE);
    char *cpu_data = calloc(1, INTEGRITY_JSON_SIZE);
    char *trace = calloc(1, TRACE_JSON_SIZE);
    char *bus = calloc(1, PCIE_JSON_SIZE);
    char *periph = calloc(1, PERIPH_JSON_SIZE);
    char *inter = calloc(1, INTERACTIVE_JSON_SIZE);
    char *ev_json = calloc(1, EVENT_JSON_SIZE);
    char *corr = calloc(1, CORR_JSON_SIZE);
    char *dec = calloc(1, DECISION_JSON_SIZE);
    if (!drives || !cpu_data || !trace || !bus || !periph || !inter || !ev_json || !corr || !dec ||
        !trace_json(&a->trace, trace, TRACE_JSON_SIZE) ||
        !storage_json(&a->drives, drives, STORAGE_JSON_SIZE) ||
        !bus_json(&a->bus, bus, PCIE_JSON_SIZE) ||
        !periph_json(&a->periph, periph, PERIPH_JSON_SIZE) ||
        !interactive_json(&a->interactive, inter, INTERACTIVE_JSON_SIZE) ||
        !event_log_json(&a->events, ev_json, EVENT_JSON_SIZE) ||
        !correlate_json(&a->corr, corr, CORR_JSON_SIZE) ||
        !decision_json(&a->decision, dec, DECISION_JSON_SIZE) ||
        (a->integrity.attempted && !cpu_json(&a->integrity, cpu_data, INTEGRITY_JSON_SIZE))) {
        free(dec); free(corr); free(ev_json); free(inter); free(periph); free(bus); free(trace); free(drives);
        free(cpu_data);
        return 0;
    }
    char session_json[512] = "", source[48] = "null";
    if (s->slot) snprintf(source, sizeof source, "\"memtest-%03u.json\"", s->slot);
    if (*s->verdict) {
        int m = snprintf(session_json, sizeof session_json,
            "  \"session_id\": \"%s\",\n"
            "  \"uefi_memory\": {\"verdict\": \"%s\", \"evidence\": \"%s\", "
            "\"report\": %s, \"tested_bytes\": %" PRIu64 ", \"eligible_bytes\": %" PRIu64
            ", \"errors\": %" PRIu64 ", \"passes\": %u},\n"
            "  \"combined_memory\": \"%s\",\n"
            "  \"linux_memory\": \"%s\",\n",
            s->id, s->verdict, session_evidence(s), source, s->tested, s->eligible,
            s->errors, s->passes, memory_result(a), status_name(a->linux_memory));
        if (m < 0 || (size_t)m >= sizeof session_json) {
            free(dec); free(corr); free(ev_json); free(inter); free(periph); free(bus); free(trace); free(drives);
            free(cpu_data);
            return 0;
        }
    }
    int n = snprintf(out, cap,
        "{\n%s%s%s%s%s%s%s%s%s%s"
        "  \"os_version\": \"%s\",\n"
        "  \"kernel\": \"%s\",\n"
        "  \"vendor\": \"%s\",\n"
        "  \"model\": \"%s\",\n"
        "  \"board\": \"%s\",\n"
        "  \"bios\": \"%s\",\n"
        "  \"serial\": \"%s\",\n"
        "  \"cpu_model\": \"%s\",\n"
        "  \"disposition\": \"%s\",\n"
        "  \"coverage\": {\"run\": %u, \"unavailable\": %u},\n"
        "  \"status\": {\n"
        "    \"cpu\": \"%s\",\n"
        "    \"memory\": \"%s\",\n"
        "    \"storage\": \"%s\",\n"
        "    \"battery\": \"%s\",\n"
        "    \"thermal\": \"%s\",\n"
        "    \"performance\": \"%s\",\n"
        "    \"pcie\": \"%s\",\n"
        "    \"corporate\": \"%s\"\n"
        "  },\n"
        "  \"benchmark\": {\n"
        "    \"version\": \"%s\",\n"
        "    \"ac_state\": \"%s\",\n"
        "    \"workers\": %u,\n"
        "    \"requested_s\": %u,\n"
        "    \"duration_s\": %u,\n"
        "    \"elapsed_ms\": %" PRIu64 ",\n"
        "    \"completed\": %s,\n"
        "    \"abort_reason\": %s,\n"
        "    \"sustained_rate\": %" PRIu64 ",\n"
        "    \"retention_pct\": %u,\n"
        "    \"has_retention\": %s,\n"
        "    \"has_temp_sensor\": %s,\n"
        "    \"peak_temp_mc\": %" PRId64 "\n"
        "  }\n"
        "}\n",
        session_json, cpu_data, drives, trace, bus, periph, inter, ev_json, corr, dec, os_version ? os_version : DIAG_VERSION, ev_k, ev_v, ev_m, ev_b, ev_bi, ev_s, ev_c,
        classify_disposition(a), cov.passes + cov.failures + cov.warnings, cov.missing,
        status_name(a->cpu), status_name(a->memory), status_name(a->storage),
        status_name(a->battery), status_name(a->thermal), status_name(a->performance),
        status_name(a->pcie), status_name(a->corporate),
        BENCHMARK_VERSION, ac_str, a->bench_workers, a->bench_duration_s,
        a->bench_complete ? a->bench_duration_s : (unsigned)(a->elapsed_ms / 1000),
        a->elapsed_ms, a->bench_complete ? "true" : "false",
        a->thermal_aborted ? "\"temperature_limit\"" : a->trace.cancelled ? "\"cancelled\"" :
        a->trace.incomplete ? "\"incomplete\"" : "null",
        a->bench_sustained_rate, a->bench_retention_pct,
        a->bench_has_retention ? "true" : "false",
        a->has_temp_sensor ? "true" : "false",
        a->has_temp_sensor ? a->peak_temp_mc : (int64_t)0);
    free(dec); free(corr); free(ev_json); free(inter); free(periph); free(bus); free(trace); free(drives);
    free(cpu_data);
    if (n <= 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}

static void read_sys_str(const char *path, char *dst, size_t cap)
{
    dst[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(dst, (int)cap, f)) dst[strcspn(dst, "\r\n")] = 0;
    fclose(f);
}

static void read_proc_cpu_model(char *dst, size_t cap)
{
    dst[0] = 0;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "model name", 10)) continue;
        char *v = strchr(line, ':');
        if (!v) continue;
        v++;
        v += strspn(v, " \t");
        v[strcspn(v, "\r\n")] = 0;
        snprintf(dst, cap, "%s", v);
        break;
    }
    fclose(f);
}

static size_t build_live_json(const struct assessment *a, char *out, size_t cap)
{
    struct utsname u;
    const char *kern = uname(&u) == 0 ? u.release : "N/A";
    char vendor[128], model[128], board[128], bios[128], serial[128], cpu[160];
    read_sys_str("/sys/class/dmi/id/sys_vendor", vendor, sizeof vendor);
    read_sys_str("/sys/class/dmi/id/product_name", model, sizeof model);
    read_sys_str("/sys/class/dmi/id/board_name", board, sizeof board);
    read_sys_str("/sys/class/dmi/id/bios_version", bios, sizeof bios);
    read_sys_str("/sys/class/dmi/id/product_serial", serial, sizeof serial);
    read_proc_cpu_model(cpu, sizeof cpu);
    return format_assessment_json(a, DIAG_VERSION, kern,
                                  *vendor ? vendor : "N/A",
                                  *model ? model : "N/A",
                                  *board ? board : "N/A",
                                  *bios ? bios : "N/A",
                                  *serial ? serial : "N/A",
                                  *cpu ? cpu : "N/A",
                                  out, cap);
}

bool export_assessment_json_file(const struct assessment *a, const char *path)
{
    if (!a || !path) return false;
    size_t cap = 4096 + INTEGRITY_JSON_SIZE + STORAGE_JSON_SIZE + TRACE_JSON_SIZE + PCIE_JSON_SIZE + PERIPH_JSON_SIZE + INTERACTIVE_JSON_SIZE + EVENT_JSON_SIZE + CORR_JSON_SIZE + DECISION_JSON_SIZE;
    char *json_buf = malloc(cap);
    if (!json_buf) return false;
    size_t json_len = build_live_json(a, json_buf, cap);
    bool ok = json_len && export_write_and_verify(path, json_buf, json_len);
    free(json_buf);
    return ok;
}

bool export_report_to_usb(const struct assessment *a, char *written_name, size_t cap)
{
    const char *data = NULL;
    size_t len = 0;
    if (!report_buffer_complete(&data, &len)) {
        report("USB export: FAILED (report buffer truncated; keeping results on screen)\n");
        return false;
    }
    char dev[128];
    if (!find_diag_reports_partition(dev, sizeof dev)) {
        report("USB export: FAILED (need exactly one accessible DiagnosticsOS USB; check missing or duplicate drives)\n");
        return false;
    }
    mkdir("/mnt", 0755);
    if (mount(dev, "/mnt", "vfat", MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) != 0) {
        report("USB export: FAILED (mount %s: %s; keeping results on screen)\n",
               dev, strerror(errno));
        return false;
    }
    mkdir("/mnt/reports", 0755);

    char serial[48];
    read_serial_tag(serial, sizeof serial);

    char txt_path[256], json_path[256], name[96];
    size_t json_cap = 4096 + INTEGRITY_JSON_SIZE + STORAGE_JSON_SIZE + TRACE_JSON_SIZE + PCIE_JSON_SIZE + PERIPH_JSON_SIZE + INTERACTIVE_JSON_SIZE + EVENT_JSON_SIZE + CORR_JSON_SIZE + DECISION_JSON_SIZE;
    char *json_buf = malloc(json_cap);
    size_t json_len = (a && json_buf) ? build_live_json(a, json_buf, json_cap) : 0;

    bool ok = false;
    for (unsigned seq = 1; json_len && seq <= 999; ++seq) {
        snprintf(name, sizeof name, "diag-%s-%03u.txt", serial, seq);
        snprintf(txt_path, sizeof txt_path, "/mnt/reports/%s", name);
        snprintf(json_path, sizeof json_path, "/mnt/reports/diag-%s-%03u.json", serial, seq);
        if (access(txt_path, F_OK) == 0 || access(json_path, F_OK) == 0) continue;
        bool txt_ok = export_write_and_verify(txt_path, data, len);
        bool json_ok = txt_ok && export_write_and_verify(json_path, json_buf, json_len);
        if (txt_ok && !json_ok) unlink(txt_path);
        ok = json_ok;
        break;
    }
    free(json_buf);

    sync();
    int umount_rc = umount("/mnt");
    if (!ok || umount_rc != 0) {
        report("USB export: FAILED (write/verify/umount error; keeping results on screen)\n");
        return false;
    }
    if (written_name && cap) snprintf(written_name, cap, "%s", name);
    report("USB export: VERIFIED (%s%s on %s)\n", name,
           json_len > 0 ? " + .json" : "", dev);
    return true;
}
