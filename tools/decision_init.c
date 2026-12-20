/* QEMU-only initramfs for Diagnostic Decision Engine validation. */
#include "engine.h"
#include "export.h"
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

static void emit(const struct assessment *a)
{
    static char buf[DECISION_JSON_SIZE + CORR_JSON_SIZE + PCIE_JSON_SIZE + EVENT_JSON_SIZE + 8192];
    if (format_assessment_json(a, DIAG_VERSION, "fixture", "Lab", "Test", "Board", "1.0", "SN1", "CPU", buf, sizeof buf))
        printf("BEGIN-DEC\n%sEND-DEC\n", buf);
}

int main(void)
{
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Scenario 0: Full healthy run -> REUSE_READY, HIGH confidence, calibration_eligible */
    struct assessment a;
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = PASS;
    a.battery = a.performance = a.pcie = a.corporate = PASS;
    a.boot.verified = true;
    strcpy(a.boot.verdict, "PASS");
    a.bus.count = 1;
    a.bus.aer_supported_any = true;
    a.has_temp_sensor = true;
    a.peak_temp_mc = 72000;
    a.bench_complete = true;
    a.bench_ac_state = 1;
    a.bench_sustained_rate = 5000;
    a.bench_has_retention = true;
    a.bench_retention_pct = 96;
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 1: Healthy run without pre-OS RAM or PCIe AER -> REUSE_READY, MEDIUM confidence */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = PASS;
    a.battery = a.performance = a.pcie = a.corporate = PASS;
    strcpy(a.boot.verdict, "SKIPPED");
    a.bus.count = 1;
    a.bus.aer_supported_any = false;
    a.has_temp_sensor = true;
    a.peak_temp_mc = 74000;
    a.bench_complete = true;
    a.bench_ac_state = 1;
    a.bench_sustained_rate = 5000;
    a.bench_has_retention = true;
    a.bench_retention_pct = 94;
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 2: Healthy NVMe + degraded PCIe bus -> MANUAL_REVIEW, HIGH confidence,
     * correlation root-cause action prioritized first. */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
    a.pcie = WARN;
    a.drives.count = 1;
    strcpy(a.drives.rows[0].name, "nvme0");
    strcpy(a.drives.rows[0].block, "nvme0n1");
    strcpy(a.drives.rows[0].pci_addr, "0000:01:00.0");
    a.drives.rows[0].nvme = true;
    a.drives.rows[0].before.status = PASS;
    a.drives.rows[0].result = PASS;
    a.drives.rows[0].reason = "sample_complete";
    a.bus.count = 1;
    a.bus.status = WARN;
    a.bus.aer_supported_any = true;
    strcpy(a.bus.rows[0].addr, "0000:01:00.0");
    strcpy(a.bus.rows[0].class_name, "NVMe");
    a.bus.rows[0].is_storage = true;
    a.bus.rows[0].aer_available = true;
    a.bus.rows[0].cor_delta = 184;
    a.bus.rows[0].width_changes = 1;
    a.bus.rows[0].result = WARN;
    a.bus.rows[0].reason = "link_width_changed";
    event_log_add(&a.events, EVT_SRC_PCIE, EVT_PCIE_AER_COR, 1, EVT_WARN, 0, 184);
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 3: Confirmed UEFI RAM FAIL -> NEEDS_SERVICE, HIGH confidence */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.corporate = PASS;
    a.memory = FAIL;
    a.drives.mode = PASSIVE;
    strcpy(a.boot.verdict, "FAIL");
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    reboot(RB_POWER_OFF);
    for (;;) pause();
}
