/* QEMU-only initramfs for Cross-component Correlation Engine validation. */
#include "engine.h"
#include "export.h"
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

static void emit(const struct assessment *a)
{
    static char buf[CORR_JSON_SIZE + PCIE_JSON_SIZE + EVENT_JSON_SIZE + 8192];
    if (format_assessment_json(a, DIAG_VERSION, "fixture", "Lab", "Test", "Board", "1.0", "SN1", "CPU", buf, sizeof buf))
        printf("BEGIN-CORR\n%sEND-CORR\n", buf);
}

int main(void)
{
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Scenario 0: Healthy NVMe + degraded PCIe bus -> PCIE_BUS_INSTABILITY_HEALTHY_SSD */
    struct assessment a;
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
    strcpy(a.bus.rows[0].addr, "0000:01:00.0");
    strcpy(a.bus.rows[0].class_name, "NVMe");
    a.bus.rows[0].is_storage = true;
    a.bus.rows[0].cor_delta = 184;
    a.bus.rows[0].width_changes = 1;
    a.bus.rows[0].result = WARN;
    a.bus.rows[0].reason = "link_width_changed";
    event_log_add(&a.events, EVT_SRC_PCIE, EVT_PCIE_AER_COR, 1, EVT_WARN, 0, 184);
    correlate_run(&a);
    emit(&a);

    /* Scenario 1: Drive read failure + clean PCIe bus with AER -> STORAGE_MEDIA_FAULT_CLEAN_BUS */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.thermal = a.corporate = a.pcie = PASS;
    a.storage = FAIL;
    a.drives.count = 1;
    strcpy(a.drives.rows[0].name, "nvme0");
    strcpy(a.drives.rows[0].block, "nvme0n1");
    strcpy(a.drives.rows[0].pci_addr, "0000:01:00.0");
    a.drives.rows[0].nvme = true;
    a.drives.rows[0].before.status = PASS;
    a.drives.rows[0].result = FAIL;
    a.drives.rows[0].reason = "read_error";
    a.bus.count = 1;
    a.bus.status = PASS;
    strcpy(a.bus.rows[0].addr, "0000:01:00.0");
    strcpy(a.bus.rows[0].class_name, "NVMe");
    a.bus.rows[0].is_storage = true;
    a.bus.rows[0].aer_available = true;
    a.bus.rows[0].result = PASS;
    a.bus.rows[0].reason = "link_and_aer_ok";
    event_log_add(&a.events, EVT_SRC_STORAGE, EVT_STORAGE_READ_ERROR, 0, EVT_FAIL, 16777216, 5);
    correlate_run(&a);
    emit(&a);

    /* Scenario 2: Power discharge on AC + throttling -> POWER_DELIVERY_UNDER_LOAD */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.corporate = PASS;
    a.thermal = WARN;
    a.trace.count = 10;
    a.trace.longest_run = 4;
    a.trace.package_intervals = 2;
    a.bench_has_retention = true;
    a.bench_retention_pct = 72;
    event_log_add(&a.events, EVT_SRC_POWER, EVT_POWER_AC_DISCHARGE, 0, EVT_WARN, 0, 6500);
    correlate_run(&a);
    emit(&a);

    /* Scenario 3: Confirmed UEFI RAM FAIL + passive storage -> MEMORY_FAULT_SYSTEMIC_RISK */
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.corporate = PASS;
    a.memory = FAIL;
    a.drives.mode = PASSIVE;
    strcpy(a.boot.verdict, "FAIL");
    correlate_run(&a);
    emit(&a);

    reboot(RB_POWER_OFF);
    for (;;) pause();
}
