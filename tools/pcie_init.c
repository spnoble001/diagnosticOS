/* QEMU-only initramfs overlay for PCIe/Bus scenarios. Never linked into release /init. */
#include "engine.h"
#include "export.h"
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

static unsigned scenario;

void bus_fixture_discover(struct pcie_report *r)
{
    r->count = 1;
    r->aer_supported_any = true;
    struct pcie_device *d = &r->rows[0];
    *d = (struct pcie_device){
        .id = 1,
        .pci_class = 0x010802u,
        .vendor_id = 0x144du,
        .device_id = 0xa80au,
        .has_upstream_caps = scenario != 4,
        .is_storage = true,
        .aer_available = true,
        .dev_max = {160, 4},
        .up_max = {scenario != 4 ? 160u : 0u, scenario != 4 ? 4u : 0u},
        .eff_max = {160, 4},
        .initial = {scenario == 0 ? 25u : scenario == 4 ? 80u : 160u, scenario == 4 ? 2u : 4u},
        .cor_before = {.available = true, .total = 0},
        .nonfatal_before = {.available = true, .total = 0},
        .fatal_before = {.available = true, .total = 0}
    };
    strcpy(d->addr, "0000:01:00.0");
    strcpy(d->upstream, scenario != 4 ? "0000:00:1d.0" : "");
    strcpy(d->class_name, "NVMe");
    d->last_seen = d->initial;
    d->final_state = d->initial;
    d->cor_after = d->cor_before;
    d->nonfatal_after = d->nonfatal_before;
    d->fatal_after = d->fatal_before;
    if (scenario == 5) {
        d->up_aer_available = true;
        d->rp_fat_before_ok = d->rp_fat_after_ok = true;
        d->rp_fat_before = d->rp_fat_after = 0;
    }
}

void bus_fixture_load(struct pcie_report *r)
{
    struct pcie_device *d = &r->rows[0];
    if (scenario == 0 || scenario == 5 || scenario == 6) {
        d->final_state = (struct pcie_link_state){160, 4}; /* Gen4 x4 under load */
    } else if (scenario == 1) {
        d->final_state = (struct pcie_link_state){80, 2};  /* Gen3 x2 downgrade */
    } else if (scenario == 2) {
        d->final_state = (struct pcie_link_state){160, 4};
    } else if (scenario == 3) {
        d->lost = true;
    } else if (scenario == 4) {
        d->final_state = (struct pcie_link_state){80, 2};
    }
}

void bus_fixture_finalize(struct pcie_report *r)
{
    struct pcie_device *d = &r->rows[0];
    if (scenario == 0) {
        d->final_state = (struct pcie_link_state){25, 4};  /* Back to Gen1 x4 ASPM */
    } else if (scenario == 1) {
        d->final_state = (struct pcie_link_state){80, 2};
        d->cor_after.total = 184;
        d->cor_after.rx_err = 120;
        d->cor_after.bad_tlp = 40;
        d->cor_after.bad_dllp = 24;
    } else if (scenario == 2) {
        d->fatal_after.total = 1;
        d->fatal_after.dlp = 1;
    } else if (scenario == 5) {
        /* Root Port-only fatal AER error; endpoint counters remain 0. */
        d->rp_fat_after = 1;
    } else if (scenario == 6) {
        /* AER counter disappears between before and after reads. */
        d->cor_after.available = false;
    }
}

int main(void)
{
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);
    for (scenario = 0; scenario < 7; ++scenario) {
        session_clock_reset();
        struct assessment a;
        assessment_init(&a);
        a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
        bus_discover(&a.bus, &a.events);
        bus_sample_load(&a.bus, &a.events, "0000:01:00.0");
        a.pcie = bus_finalize(&a.bus, &a.events);
        static char buf[PCIE_JSON_SIZE + EVENT_JSON_SIZE + 8192];
        if (!format_assessment_json(&a, DIAG_VERSION, "fixture", "", "", "", "", "", "", buf, sizeof buf))
            break;
        printf("BEGIN-BUS\n%sEND-BUS\n", buf);
    }
    reboot(RB_POWER_OFF);
    for (;;) pause();
}
