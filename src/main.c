#include "ui.h"
#include <inttypes.h>
#include "audit.h"
#include "engine.h"
#include "export.h"
#include "output.h"
#include "ram.h"
#include <dirent.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

static unsigned parse_load_secs(const char *s)
{
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != 0 || v < 6 || v > 300) return 0;
    return (unsigned)v;
}

static unsigned cmdline_load_secs(void)
{
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return 6;
    char buf[4096];
    unsigned secs = 6;
    if (fgets(buf, sizeof buf, f)) {
        for (const char *p = buf; *p; ) {
            p += strspn(p, " \t\r\n");
            size_t tok = strcspn(p, " \t\r\n");
            if (tok > 10 && !strncmp(p, "diag.load=", 10)) {
                char val[32];
                if (tok - 10 < sizeof val) {
                    memcpy(val, p + 10, tok - 10);
                    val[tok - 10] = 0;
                    unsigned v = parse_load_secs(val);
                    if (v) secs = v;
                }
            }
            p += tok;
        }
    }
    fclose(f);
    return secs;
}

static void field(const char *file, const char *key, const char *label)
{
    FILE *f = fopen(file, "r");
    char line[512];
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (strncmp(line, key, strlen(key))) continue;
            char *v = strchr(line, ':');
            if (!v) continue;
            v++;
            v += strspn(v, " \t");
            v[strcspn(v, "\n")] = 0;
            report("%s: %s\n", label, v);
            fclose(f);
            return;
        }
        fclose(f);
    }
    report("%s: N/A\n", label);
}

static void dmi(const char *name, const char *label)
{
    char path[128], value[256];
    snprintf(path, sizeof path, "/sys/class/dmi/id/%s", name);
    FILE *f = fopen(path, "r");
    if (f && fgets(value, sizeof value, f)) {
        value[strcspn(value, "\r\n")] = 0;
        report("%s: %s\n", label, *value ? value : "N/A");
    } else {
        report("%s: N/A\n", label);
    }
    if (f) fclose(f);
}

static void inventory(void)
{
    struct utsname kernel;
    if (uname(&kernel) == 0) report("Kernel: %s\n", kernel.release);
    dmi("sys_vendor", "Vendor");
    dmi("board_name", "Board");
    dmi("bios_version", "BIOS");
    field("/proc/cpuinfo", "model name", "CPU");
    field("/proc/meminfo", "MemTotal:", "Visible RAM");
    field("/proc/meminfo", "MemAvailable:", "Available RAM");
    DIR *d = opendir("/sys/block");
    if (!d) {
        report("Storage: N/A\n");
        return;
    }
    struct dirent *e;
    int found = 0;
    while ((e = readdir(d))) {
        const char *name = e->d_name;
        if (*name == '.' || !strncmp(name,"loop",4) || !strncmp(name,"ram",3) ||
            is_diag_usb_disk(name))
            continue;
        report("Block device: %s\n", name);
        found++;
    }
    if (!found) report("No block devices detected\n");
    closedir(d);
}

static void boot(void)
{
    if (!mount("devtmpfs", "/dev", "devtmpfs", 0, NULL)) {
        int fd = open("/dev/console", O_RDWR);
        if (fd >= 0) {
            for (int i = 0; i < 3; i++) dup2(fd, i);
            if (fd > 2) close(fd);
        }
    }
    if (mount("proc", "/proc", "proc", 0, NULL)) perror("proc");
    if (mount("sysfs", "/sys", "sysfs", 0, NULL)) perror("sysfs");
    /* Best-effort read-only mount for UEFI variables (SecureBoot / SetupMode). */
    mount("efivarfs", "/sys/firmware/efi/efivars", "efivarfs", MS_RDONLY, NULL);
    enable_serial();
}


int main(int argc, char **argv)
{
    int init = getpid() == 1 && !strcmp(argv[0], "/init");
    if (init) boot();
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *mode = NULL;
    const char *profile_path = init ? "/etc/profiles.tsv" : "profiles/reference.tsv";
    const char *export_path = NULL;
    const char *json_path = NULL;
    unsigned load_secs = init ? cmdline_load_secs() : 6;
    if (!init) {
        for (int i = 1; i < argc; ++i) {
            if (!strncmp(argv[i], "--profiles=", 11)) {
                profile_path = argv[i] + 11;
            } else if (!strncmp(argv[i], "--export=", 9)) {
                export_path = argv[i] + 9;
            } else if (!strncmp(argv[i], "--json=", 7)) {
                json_path = argv[i] + 7;
            } else if (!strncmp(argv[i], "--load=", 7)) {
                load_secs = parse_load_secs(argv[i] + 7);
                if (!load_secs) {
                    fprintf(stderr, "Invalid --load value (expected 6..300 seconds)\n");
                    return 2;
                }
            } else if (!mode && (!strcmp(argv[i], "--ram") ||
                                 !strcmp(argv[i], "--cpu") ||
                                 !strcmp(argv[i], "--storage") ||
                                 !strcmp(argv[i], "--pcie") ||
                                 !strcmp(argv[i], "--periph") ||
                                 !strcmp(argv[i], "--interactive") ||
                                 !strcmp(argv[i], "--express") ||
                                 !strcmp(argv[i], "--audit") ||
                                 !strcmp(argv[i], "--thermal"))) {
                mode = argv[i];
            } else {
                fprintf(stderr, "Usage: %s [--cpu|--ram|--storage|--pcie|--periph|--interactive|--express|--audit|--thermal] "
                                "[--load=6..300] [--profiles=FILE] [--export=FILE] [--json=FILE]\n",
                        argv[0]);
                return 2;
            }
        }
    }
    if (json_path && !mode) {
        fprintf(stderr, "--json requires a diagnostic mode\n");
        return 2;
    }
    bool ui = init && ui_open();
    bool automatic = true;
    if (ui) ui_progress("Initializing devices");
    if (init) sleep(2); /* Allow asynchronous storage enumeration. */
    struct boot_session boot_session = {0};
    if (init) session_load(&boot_session);
again:
    if (init) {
        mode = ui ? ui_choose(&automatic, &load_secs) : "--express";
        report_reset();
        ui_progress("Identifying hardware");
    }
    session_clock_reset();
    unsigned cool_secs = load_secs >= 30 ? 30 : 5;

    report("DiagnosticsOS " DIAG_VERSION " | Linux x86_64\n");
    inventory();
    int rc = 0;
    struct assessment a;
    assessment_init(&a);
    a.boot = boot_session;
    if (init) {
        merge_memory(&a, UNAVAILABLE);
        report("Session: %s\n", *a.boot.id ? a.boot.id : "unknown");
        report("UEFI memory: %s | Evidence: %s | Tested: %" PRIu64 "/%" PRIu64
               " bytes | Errors: %" PRIu64 " | Passes: %u\n", a.boot.verdict,
               session_evidence(&a.boot), a.boot.tested, a.boot.eligible,
               a.boot.errors, a.boot.passes);
        if (a.boot.slot) report("UEFI report: memtest-%03u.json\n", a.boot.slot);
    }
    bool have_assessment = false;
    if (mode && !strcmp(mode, "--express")) {
        struct summary s = {0};
        ui_progress("Peripherals and network");
        periph_run(&a.periph, &a.events);
        bus_discover(&a.bus, &a.events);
        ui_progress("Checking CPU, memory and storage");
        rc = express_run(&s, &a);
        ui_progress("System audit");
        audit_run(&a);
        if (a.integrity.hot) a.thermal = FAIL;
        else if (a.cpu != FAIL) {
            ui_progress("Power and thermal  /  Press Q or Esc to stop");
            thermal_run(load_secs, cool_secs, profile_path, &a);
        }
        a.pcie = bus_finalize(&a.bus, &a.events);
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
        const char *integrity = (a.cpu == FAIL || a.memory == FAIL || a.storage == FAIL) ? "FAIL" :
                                (a.cpu == UNAVAILABLE || a.memory == UNAVAILABLE || a.storage != PASS) ? "INCOMPLETE" : "PASS";
        bool wear_fail = a.battery == FAIL;
        bool wear_unknown = !a.drives.count || a.drives.overflow || a.battery == UNAVAILABLE;
        bool wear_warn = a.battery == WARN;
        for (unsigned i = 0; i < a.drives.count; i++) {
            const struct drive *d = &a.drives.rows[i];
            if (d->nvme) {
                if (d->before.used < 0) wear_unknown = true;
                if (d->before.used >= 80 || (d->rechecked && d->after.used >= 80)) wear_warn = true;
                if ((d->before.spare >= 0 && d->before.threshold >= 0 && d->before.spare < d->before.threshold) ||
                    (d->rechecked && d->after.spare >= 0 && d->after.threshold >= 0 && d->after.spare < d->after.threshold))
                    wear_fail = true;
            } else {
                if (d->before.status == UNAVAILABLE) wear_unknown = true;
                if (d->before.reallocated > 0 || (d->rechecked && d->after.reallocated > 0)) wear_warn = true;
                if (d->before.status == FAIL || (d->rechecked && d->after.status == FAIL)) wear_fail = true;
            }
        }
        const char *wear = wear_fail ? "FAIL" : wear_warn ? "WARN" :
                           wear_unknown ? "INCOMPLETE" : "PASS";
        const char *disposition = classify_disposition(&a);
        struct summary cov = coverage(&a);
        if (init) report("Linux RAM: %s | Combined RAM: %s\n",
                         status_name(a.linux_memory), memory_result(&a));
        report("--- Assessment dimensions ---\n");
        report("Integrity: %s | Wear: %s | Relative performance: %s | Coverage: run=%u unavailable=%u\n",
               integrity, wear, status_name(a.performance),
               cov.passes + cov.warnings + cov.failures, cov.missing);
        report("Disposition: %s\n", disposition);
    } else if (mode && !strcmp(mode, "--audit")) {
        ui_progress("System audit");
        audit_run(&a);
        periph_run(&a.periph, &a.events);
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--periph")) {
        ui_progress("Peripherals and network");
        periph_run(&a.periph, &a.events);
        bus_discover(&a.bus, &a.events);
        a.pcie = bus_finalize(&a.bus, &a.events);
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--interactive")) {
        enum status ist = interactive_run(&a.interactive, &a.events);
        if (ist == FAIL) rc = 1;
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--thermal")) {
        ui_progress("Power and thermal  /  Press Q or Esc to stop");
        thermal_run(load_secs, cool_secs, profile_path, &a);
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--cpu")) {
        ui_progress("CPU integrity  /  Press Q or Esc to stop");
        a.cpu = cpu_integrity(&a.integrity, load_secs);
        if (a.integrity.hot) a.thermal = FAIL;
        if (a.cpu == UNAVAILABLE) rc = 2;
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    } else if (mode && (!strcmp(mode, "--storage") || !strcmp(mode, "--extended"))) {
        ui_progress("Storage health and reads  /  Q or Esc to stop");
        bus_discover(&a.bus, &a.events);
        struct summary disks = {0};
        enum read_mode read_mode = !strcmp(mode, "--extended") ? EXTENDED : SAFE;
        if (!strcmp(a.boot.verdict, "FAIL")) read_mode = PASSIVE;
        a.storage = assess_storage(&disks, &a.drives, read_mode, &a.bus, &a.events);
        a.pcie = bus_finalize(&a.bus, &a.events);
        correlate_run(&a);
        decision_run(&a);
        if (a.storage == UNAVAILABLE) rc = 2;
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--pcie")) {
        ui_progress("PCIe and bus integrity  /  Q or Esc to stop");
        bus_discover(&a.bus, &a.events);
        struct summary disks = {0};
        enum read_mode read_mode = !strcmp(a.boot.verdict, "FAIL") ? PASSIVE : SAFE;
        a.storage = assess_storage(&disks, &a.drives, read_mode, &a.bus, &a.events);
        a.pcie = bus_finalize(&a.bus, &a.events);
        correlate_run(&a);
        decision_run(&a);
        if (a.pcie == UNAVAILABLE) rc = 2;
        have_assessment = true;
    } else if (mode && !strcmp(mode, "--ram")) {
        ui_progress("Checking memory");
        rc = test_ram(8);
        merge_memory(&a, rc == 0 ? PASS : rc == 1 ? FAIL : UNAVAILABLE);
        correlate_run(&a);
        decision_run(&a);
        have_assessment = true;
    }
    if (init && (!mode || strcmp(mode, "--express")))
        report("Linux RAM: %s | Combined RAM: %s\n", status_name(a.linux_memory), memory_result(&a));
    if (have_assessment) {
        struct summary result = coverage(&a);
        if (result.failures || a.interactive.status == FAIL) rc = 1;
        else if (!rc && mode && (!strcmp(mode, "--express") || !strcmp(mode, "--thermal"))
                 && (!a.bench_complete || a.thermal == UNAVAILABLE)) rc = 2;
        else if (!rc && (a.bus.aer_lost_devices > 0 || a.bus.overflow)) rc = 2;
        else if (!rc && (result.warnings || trace_warning(&a.trace) || a.periph.status == WARN)) rc = 3;
    }
    if (!init && export_path) {
        const char *data = NULL;
        size_t len = 0;
        if (report_buffer_complete(&data, &len) &&
            export_write_and_verify(export_path, data, len)) {
            report("File export: VERIFIED (%s)\n", export_path);
        } else {
            report("File export: FAILED (%s)\n", export_path);
            if (rc != 1) rc = 2;
        }
    }
    if (!init && json_path && have_assessment) {
        if (export_assessment_json_file(&a, json_path)) {
            report("JSON export: VERIFIED (%s)\n", json_path);
        } else {
            report("JSON export: FAILED (%s)\n", json_path);
            if (rc != 1) rc = 2;
        }
    }
    if (ui) {
        ui_results(&a,mode,automatic);
        automatic = false;
        goto again;
    }
    if (init) {
        char exported[96] = "";
        if (export_report_to_usb(&a, exported, sizeof exported)) {
            report("Diagnostics complete. Automatic power off in 15s...\n");
            sleep(15);
            reboot(RB_POWER_OFF);
            perror("reboot");
        }
        report("Diagnostics complete. P + Enter: power off. R + Enter: reboot.\n");
        for (;;) {
            char command[32];
            if (!fgets(command, sizeof command, stdin)) {
                clearerr(stdin);
                sleep(1);
                continue;
            }
            command[strcspn(command, "\r\n")] = 0;
            if (!strcmp(command, "p") || !strcmp(command, "P"))
                reboot(RB_POWER_OFF);
            else if (!strcmp(command, "r") || !strcmp(command, "R"))
                reboot(RB_AUTOBOOT);
            else continue;
            perror("reboot");
        }
    }
    return rc;
}
