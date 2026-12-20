#include "src/audit.h"
#include "src/engine.h"
#include "src/export.h"
#include "src/memcore.h"
#include "src/profile.h"
#include "src/ram.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void ram_tests(void)
{
    assert(ram_word(WALK_ONE, 63, 0) == UINT64_C(1) << 63);
    assert(ram_word(WALK_ZERO, 64, 0) == UINT64_MAX - 1);
    assert(ram_word(HASH, 1, 0) == UINT64_C(0x9e3779b97f4a7c15));
    uint64_t words[65];
    for (enum pattern p = ZERO; p < PATTERNS; ++p) {
        for (size_t i = 0; i < 65; ++i)
            words[i] = ram_word(p, i, (uintptr_t)&words[i]);
        struct mismatch first;
        assert(verify_words(words, 65, p, &first) == 0);
        words[1] ^= 4;
        words[64] ^= 1;
        assert(verify_words(words, 65, p, &first) == 2);
        assert(first.index == 1 && (first.expected ^ first.actual) == 4);
    }
    assert(test_ram(0) == 2 && test_ram(33) == 2);
    assert(test_ram(1) == 0);
}

static void fix_ata_checksum(uint8_t data[512])
{
    uint8_t sum = 0;
    for (size_t i = 0; i < 511; ++i) sum = (uint8_t)(sum + data[i]);
    data[511] = (uint8_t)(0u - sum);
}

static void storage_tests(void)
{
    const uint64_t size = (1ULL << 40) + 512, chunk = 4ULL << 20;
    for (unsigned n = 64; n <= 256; n *= 4) {
        assert(sample_offset(size, n, 0) == 0);
        assert(sample_offset(size, n, n-1) + chunk == size - 512);
        for (unsigned i = 1; i < n; i++) {
            uint64_t offset = sample_offset(size, n, i);
            assert(!(offset % 4096) && offset >= sample_offset(size, n, i-1) + chunk);
        }
    }
    struct storage_report drives = {.count=STORAGE_LIMIT, .mode=SAFE};
    for (unsigned i = 0; i < drives.count; i++) drives.rows[i].reason = "sample_complete";
    char json[STORAGE_JSON_SIZE];
    assert(storage_json(&drives, json, sizeof json));
    assert(!storage_json(&drives, json, 32));
    uint8_t log[512] = {0};
    assert(nvme_health(log, sizeof log) == UNAVAILABLE);
    log[5] = 79;
    assert(nvme_health(log, 511) == UNAVAILABLE);
    assert(nvme_health(log, sizeof log) == PASS);
    log[5] = 80;
    assert(nvme_health(log, sizeof log) == WARN);
    log[5] = 89;
    assert(nvme_health(log, sizeof log) == WARN);
    log[5] = 90;
    assert(nvme_health(log, sizeof log) == WARN);
    log[5] = 100;
    assert(nvme_health(log, sizeof log) == WARN);
    log[5] = 0;
    log[3] = 2;
    log[4] = 10;
    assert(nvme_health(log, sizeof log) == FAIL);
    log[3] = 101;
    assert(nvme_health(log, sizeof log) == UNAVAILABLE);
    log[3] = 100;
    log[1] = 87; log[2] = 1; /* 343 K */
    assert(nvme_health(log, sizeof log) == WARN);
    memset(log, 0, sizeof log);
    log[0] = 1;
    assert(nvme_health(log, sizeof log) == FAIL);
    log[0] = 0;
    log[175] = 1;
    assert(nvme_health(log, sizeof log) == FAIL);

    uint8_t ata[512] = {0};
    assert(ata_health(ata, sizeof ata, false) == UNAVAILABLE);
    assert(ata_health(ata, sizeof ata, true) == FAIL);
    /* Non-zero header with valid checksum but zero attributes -> UNAVAILABLE. */
    ata[0] = 1;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == UNAVAILABLE);
    /* Valid attribute ID 5 = 0, but broken checksum -> UNAVAILABLE (unless exceeded). */
    ata[2] = 5;
    ata[511] ^= 0x55;
    assert(ata_health(ata, sizeof ata, false) == UNAVAILABLE);
    assert(ata_health(ata, sizeof ata, true) == FAIL);
    /* Valid checksum, ID 5 = 0 -> PASS. */
    fix_ata_checksum(ata);
    assert(ata_health(ata, 511, false) == UNAVAILABLE);
    assert(ata_health(ata, sizeof ata, false) == PASS);
    ata[2 + 5] = 1;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == WARN);
    ata[2 + 5] = 9;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == WARN);
    ata[2 + 5] = 10;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == WARN);
    ata[2 + 5] = 0;
    ata[2 + 12] = 197; /* Current Pending Sector Count */
    ata[2 + 12 + 5] = 1;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == FAIL);
    ata[2 + 12 + 5] = 0;
    ata[2 + 24] = 198; /* Offline Uncorrectable Sector Count */
    ata[2 + 24 + 5] = 1;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == FAIL);
    ata[2 + 24 + 5] = 0;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == PASS);
    assert(ata_health(ata, sizeof ata, true) == FAIL);
    /* ATA thermal cutoff: attr 194 at 59 C -> PASS, 60 C -> WARN; attr 190 fallback at 60 C -> WARN. */
    ata[2 + 36] = 194;
    ata[2 + 36 + 5] = 59;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == PASS);
    ata[2 + 36 + 5] = 60;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == WARN);
    ata[2 + 36] = 190;
    ata[2 + 36 + 5] = 60;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == WARN);
    ata[2 + 36] = 0;
    ata[2 + 36 + 5] = 0;
    /* Valid checksum with only non-critical attribute (ID 9) -> UNAVAILABLE. */
    memset(ata, 0, sizeof ata);
    ata[2] = 9;
    ata[2 + 5] = 100;
    fix_ata_checksum(ata);
    assert(ata_health(ata, sizeof ata, false) == UNAVAILABLE);
}

static void audit_tests(void)
{
    uint8_t dmi[192] = {0};
    size_t off = 0;
    /* Type 16 #1: system board / system memory, handle 0x0010, 3 slots. */
    dmi[off + 0] = 16; dmi[off + 1] = 15; dmi[off + 2] = 0x10;
    dmi[off + 4] = 0x03; dmi[off + 5] = 0x03; dmi[off + 13] = 3;
    off += 15 + 2;
    /* Type 16 #2: ROM/Flash array (Use=0x04), handle 0x0020, must be ignored. */
    dmi[off + 0] = 16; dmi[off + 1] = 15; dmi[off + 2] = 0x20;
    dmi[off + 4] = 0x03; dmi[off + 5] = 0x04; dmi[off + 13] = 1;
    off += 15 + 2;
    /* Type 17 #0: belongs to ROM/Flash handle 0x0020 -> must be ignored. */
    dmi[off + 0] = 17; dmi[off + 1] = 15; dmi[off + 4] = 0x20;
    dmi[off + 12] = 0x00; dmi[off + 13] = 0x04; dmi[off + 14] = 0x0C;
    off += 15 + 2;
    /* Type 17 #1: 8192 MiB SODIMM DDR5 @ 4800 MT/s (handle 0x0010). */
    dmi[off + 0] = 17; dmi[off + 1] = 34; dmi[off + 4] = 0x10;
    dmi[off + 12] = 0x00; dmi[off + 13] = 0x20;
    dmi[off + 14] = 0x0D; dmi[off + 18] = 0x22;
    dmi[off + 32] = 0xC0; dmi[off + 33] = 0x12;
    off += 34 + 2;
    /* Type 17 #2: empty SODIMM slot (handle 0x0010). */
    dmi[off + 0] = 17; dmi[off + 1] = 15; dmi[off + 4] = 0x10; dmi[off + 14] = 0x0D;
    off += 15 + 2;
    /* Type 17 #3: 4096 MiB soldered Row of chips (handle 0x0010). */
    dmi[off + 0] = 17; dmi[off + 1] = 15; dmi[off + 4] = 0x10;
    dmi[off + 12] = 0x00; dmi[off + 13] = 0x10; dmi[off + 14] = 0x0B;
    off += 15 + 2;
    /* Type 127: End-of-Table. */
    dmi[off + 0] = 127; dmi[off + 1] = 4;
    off += 4 + 2;

    struct mem_layout m;
    assert(!smbios_parse_memory(dmi, 3, &m));
    assert(smbios_parse_memory(dmi, off, &m));
    assert(m.arrays == 1 && m.slots_reported == 3 && m.devices_seen == 3);
    assert(!m.layout_inconsistent && m.unknown_size_modules == 0);
    assert(m.populated == 2 && m.empty_slots == 1);
    assert(m.replaceable_populated == 1 && m.replaceable_empty == 1);
    assert(m.soldered_populated == 1 && m.unknown_form == 0);
    assert(m.total_mib == 12288 && m.speed_mts == 4800 && m.mem_type == 0x22);

    /* Contradictory SMBIOS: Type 16 reports 4 slots, only 1 soldered Type 17 seen. */
    uint8_t bad_dmi[64] = {0};
    size_t boff = 0;
    bad_dmi[boff + 0] = 16; bad_dmi[boff + 1] = 15; bad_dmi[boff + 2] = 0x01;
    bad_dmi[boff + 4] = 0x03; bad_dmi[boff + 5] = 0x03; bad_dmi[boff + 13] = 4;
    boff += 17;
    bad_dmi[boff + 0] = 17; bad_dmi[boff + 1] = 15; bad_dmi[boff + 4] = 0x01;
    bad_dmi[boff + 12] = 0xFF; bad_dmi[boff + 13] = 0xFF; /* unknown size */
    bad_dmi[boff + 14] = 0x0B;
    boff += 17;
    assert(smbios_parse_memory(bad_dmi, boff, &m));
    assert(m.layout_inconsistent && m.unknown_size_modules == 1);
    bad_dmi[17+14] = 0x0C;
    assert(smbios_parse_memory(bad_dmi, boff, &m) && m.replaceable_populated == 1);
    bad_dmi[17+14] = 0x05;
    assert(smbios_parse_memory(bad_dmi, boff, &m) && m.soldered_populated == 1);
    assert(hwmon_cpu_priority("acpitz") < 0);
    assert(strstr(upgrade_ram_summary(&m), "uncertain") != NULL);

    /* RIMM (0x0E) and FB-DIMM (0x0F) must be replaceable, never soldered. */
    uint8_t rimm_dmi[64] = {0};
    size_t roff = 0;
    rimm_dmi[roff + 0] = 16; rimm_dmi[roff + 1] = 15; rimm_dmi[roff + 2] = 0x05;
    rimm_dmi[roff + 4] = 0x03; rimm_dmi[roff + 5] = 0x03; rimm_dmi[roff + 13] = 2;
    roff += 17;
    rimm_dmi[roff + 0] = 17; rimm_dmi[roff + 1] = 15; rimm_dmi[roff + 4] = 0x05;
    rimm_dmi[roff + 12] = 0x00; rimm_dmi[roff + 13] = 0x08; rimm_dmi[roff + 14] = 0x0E;
    roff += 17;
    rimm_dmi[roff + 0] = 17; rimm_dmi[roff + 1] = 15; rimm_dmi[roff + 4] = 0x05;
    rimm_dmi[roff + 12] = 0x00; rimm_dmi[roff + 13] = 0x08; rimm_dmi[roff + 14] = 0x0F;
    roff += 17;
    assert(smbios_parse_memory(rimm_dmi, roff, &m));
    assert(!m.layout_inconsistent && m.replaceable_populated == 2 && m.soldered_populated == 0);

    assert(pcie_parse_speed_gts("2.5 GT/s PCIe") == 25);
    assert(pcie_parse_speed_gts("8.0 GT/s PCIe") == 80);
    assert(pcie_parse_speed_gts("16.0 GT/s PCIe") == 160);
    assert(pcie_parse_speed_gts("Unknown") == 0);
    assert(pcie_eval_link(80, 4, 160, 4, 80, 4) == PASS);
    assert(pcie_eval_link(50, 4, 160, 4, 80, 4) == WARN);
    assert(pcie_eval_link(80, 2, 80, 4, 80, 4) == WARN);
    assert(pcie_eval_link(0, 4, 80, 4, 80, 4) == UNAVAILABLE);

    /* PCIe AER sysfs parsing, dynamic link/bus evaluation, and discrete event log. */
    struct pcie_aer_counts aer;
    const char *aer_cor_txt =
        "RxErr 120\nBadTLP 40\nBadDLLP 24\nRollover 0\nTimeout 3\nNonFatalErr 0\nTOTAL_ERR_COR 187\n";
    assert(pcie_parse_aer_text(aer_cor_txt, "TOTAL_ERR_COR", &aer));
    assert(aer.available && aer.total == 187 && aer.rx_err == 120 &&
           aer.bad_tlp == 40 && aer.bad_dllp == 24 && aer.replay_timeout == 3);
    assert(!pcie_parse_aer_text("RxErr 5\n", "TOTAL_ERR_COR", &aer) && !aer.available);

    const char *aer_fat_txt = "DLP 1\nSDES 2\nCmpltTO 1\nTOTAL_ERR_FATAL 4\n";
    assert(pcie_parse_aer_text(aer_fat_txt, "TOTAL_ERR_FATAL", &aer));
    assert(aer.total == 4 && aer.dlp == 1 && aer.surprise_down == 2 && aer.cmplt_timeout == 1);

    /* Healthy ASPM downshift: Gen1 idle -> Gen4 load -> Gen1 final, x4 steady, 0 AER -> PASS. */
    struct pcie_device pd = {
        .id = 1, .has_upstream_caps = true, .aer_available = true, .loaded_observed = true,
        .dev_max = {160, 4}, .up_max = {160, 4}, .eff_max = {160, 4},
        .initial = {25, 4}, .loaded_best = {160, 4}, .loaded_worst = {160, 4}, .final_state = {25, 4},
        .cor_before = {.available = true, .total = 0}, .cor_after = {.available = true, .total = 0},
        .nonfatal_before = {.available = true}, .nonfatal_after = {.available = true},
        .fatal_before = {.available = true}, .fatal_after = {.available = true}
    };
    strcpy(pd.addr, "0000:01:00.0");
    strcpy(pd.upstream, "0000:00:1d.0");
    strcpy(pd.class_name, "NVMe");
    assert(pcie_eval_device(&pd) == PASS);

    /* AER counter disappearing or regressing between reads must NEVER return PASS or REUSE_READY. */
    struct pcie_device pd_lost_aer = pd;
    pd_lost_aer.cor_after.available = false;
    assert(pcie_eval_device(&pd_lost_aer) == UNAVAILABLE && pd_lost_aer.aer_lost &&
           !strcmp(pd_lost_aer.reason, "aer_telemetry_lost"));
    pd_lost_aer = pd;
    pd_lost_aer.cor_before.total = 5;
    pd_lost_aer.cor_after.total = 2;
    assert(pcie_eval_device(&pd_lost_aer) == UNAVAILABLE && pd_lost_aer.aer_lost);
    struct assessment a_lost_aer;
    assessment_init(&a_lost_aer);
    a_lost_aer.cpu = a_lost_aer.memory = a_lost_aer.storage = a_lost_aer.thermal = a_lost_aer.corporate = PASS;
    a_lost_aer.bus.aer_lost_devices = 1;
    assert(!strcmp(classify_disposition(&a_lost_aer), "MANUAL_REVIEW"));

    /* Root Port-only AER error (endpoint counters unchanged) must be detected. */
    struct pcie_device pd_rp = pd;
    pd_rp.up_aer_available = true;
    pd_rp.rp_cor_before_ok = pd_rp.rp_cor_after_ok = true;
    pd_rp.rp_cor_before = 0; pd_rp.rp_cor_after = 3;
    assert(pcie_eval_device(&pd_rp) == WARN && pd_rp.up_cor_delta == 3 &&
           !strcmp(pd_rp.reason, "rootport_aer_correctable"));
    pd_rp.rp_fat_before_ok = pd_rp.rp_fat_after_ok = true;
    pd_rp.rp_fat_before = 0; pd_rp.rp_fat_after = 1;
    assert(pcie_eval_device(&pd_rp) == FAIL && pd_rp.up_fatal_delta == 1 &&
           !strcmp(pd_rp.reason, "rootport_aer_fatal"));

    /* Unmapped drive (NULL / empty pci_addr) must NOT mark idle storage devices as loaded. */
    struct pcie_report pr_idle = {.count = 1, .discovered = true};
    pr_idle.rows[0] = pd;
    pr_idle.rows[0].is_storage = true;
    pr_idle.rows[0].loaded_observed = false;
    bus_sample_load(&pr_idle, NULL, NULL);
    bus_sample_load(&pr_idle, NULL, "");
    assert(!pr_idle.monitored_load && !pr_idle.rows[0].loaded_observed);

    /* Degraded speed under load -> WARN. */
    pd.loaded_best.speed = 80;
    assert(pcie_eval_device(&pd) == WARN && !strcmp(pd.reason, "speed_degraded_under_load"));
    pd.loaded_best.speed = 160;

    /* Correctable AER delta -> WARN. */
    pd.cor_after.total = 184;
    assert(pcie_eval_device(&pd) == WARN && pd.cor_delta == 184);

    /* Non-fatal / fatal AER delta -> FAIL. */
    pd.nonfatal_after.total = 1;
    assert(pcie_eval_device(&pd) == FAIL && !strcmp(pd.reason, "aer_nonfatal"));
    pd.fatal_after.total = 1;
    assert(pcie_eval_device(&pd) == FAIL && !strcmp(pd.reason, "aer_fatal"));

    /* Device lost -> FAIL takes precedence. */
    pd.lost = true;
    assert(pcie_eval_device(&pd) == FAIL && !strcmp(pd.reason, "device_lost"));

    /* Missing upstream caps with no errors must NOT produce a false-positive WARN. */
    struct pcie_device pd_noup = {
        .id = 2, .has_upstream_caps = false, .aer_available = false,
        .dev_max = {160, 4}, .eff_max = {160, 4}, .initial = {80, 2}, .final_state = {80, 2}
    };
    assert(pcie_eval_device(&pd_noup) == UNAVAILABLE);
    pd_noup.aer_available = true;
    assert(pcie_eval_device(&pd_noup) == PASS);

    /* Discrete event log + overflow guard + JSON output. */
    session_clock_reset();
    struct event_log elog;
    event_log_init(&elog);
    event_log_add(&elog, EVT_SRC_PCIE, EVT_PCIE_AER_COR, 1, EVT_WARN, 0, 184);
    event_log_add(&elog, EVT_SRC_SATA, EVT_SATA_CRC_DELTA, 0, EVT_WARN, 125, 138);
    assert(elog.count == 2 && !elog.overflow);
    char ebuf[1024];
    assert(event_log_json(&elog, ebuf, sizeof ebuf));
    assert(strstr(ebuf, "\"pcie_aer_correctable\"") && strstr(ebuf, "\"sata_crc_delta\""));
    for (unsigned i = 0; i < EVENT_CAP; ++i)
        event_log_add(&elog, EVT_SRC_PCIE, EVT_PCIE_SPEED_CHANGE, 1, EVT_INFO, 25, 160);
    assert(elog.count == EVENT_CAP && elog.overflow);

    struct pcie_report pr = {.count = 1, .discovered = true, .aer_supported_any = true,
                             .monitored_load = true, .status = PASS};
    pr.rows[0] = pd;
    char pbuf[2048];
    assert(bus_json(&pr, pbuf, sizeof pbuf) && strstr(pbuf, "\"bus_integrity\""));
    assert(!bus_json(&pr, pbuf, 16));

    /* Cross-component correlation engine unit tests (1.8.0). */
    struct assessment ca;
    assessment_init(&ca);
    ca.cpu = ca.memory = ca.storage = ca.thermal = ca.corporate = PASS;
    ca.pcie = WARN;
    ca.drives.count = 1;
    strcpy(ca.drives.rows[0].name, "nvme0");
    strcpy(ca.drives.rows[0].block, "nvme0n1");
    strcpy(ca.drives.rows[0].pci_addr, "0000:01:00.0");
    ca.drives.rows[0].nvme = true;
    ca.drives.rows[0].before.status = PASS;
    ca.drives.rows[0].result = PASS;
    ca.drives.rows[0].reason = "sample_complete";
    ca.bus.count = 1;
    ca.bus.status = WARN;
    strcpy(ca.bus.rows[0].addr, "0000:01:00.0");
    ca.bus.rows[0].is_storage = true;
    ca.bus.rows[0].cor_delta = 184;
    ca.bus.rows[0].result = WARN;
    ca.bus.rows[0].reason = "aer_correctable";
    correlate_run(&ca);
    assert(ca.corr.count == 1 && ca.corr.cross_domain_warnings == 1 &&
           !strcmp(ca.corr.items[0].code, "PCIE_BUS_INSTABILITY_HEALTHY_SSD") &&
           ca.corr.items[0].confidence == CONF_HIGH);
    char cbuf[2048];
    assert(correlate_json(&ca.corr, cbuf, sizeof cbuf) &&
           strstr(cbuf, "PCIE_BUS_INSTABILITY_HEALTHY_SSD"));
    assert(!correlate_json(&ca.corr, cbuf, 16));

    /* SATA clean media + UDMA CRC delta -> SATA_LINK_CRC_HEALTHY_MEDIA. */
    assessment_init(&ca);
    ca.drives.count = 1;
    strcpy(ca.drives.rows[0].name, "sda");
    ca.drives.rows[0].nvme = false;
    ca.drives.rows[0].before.status = PASS;
    ca.drives.rows[0].before.udma_crc = 125;
    ca.drives.rows[0].after.udma_crc = 138;
    ca.drives.rows[0].result = WARN;
    ca.drives.rows[0].reason = "sata_crc_delta";
    correlate_run(&ca);
    assert(ca.corr.count == 1 && !strcmp(ca.corr.items[0].code, "SATA_LINK_CRC_HEALTHY_MEDIA"));

    /* Thermal throttling + low retention on stable AC -> THERMAL_THROTTLING_PERF_IMPACT. */
    assessment_init(&ca);
    ca.trace.count = 10;
    ca.trace.package_intervals = 3;
    ca.trace.first_throttle_ms = 5000;
    ca.trace.cool_rate = -200;
    ca.has_temp_sensor = true;
    ca.peak_temp_mc = 92000;
    ca.bench_has_retention = true;
    ca.bench_retention_pct = 75;
    correlate_run(&ca);
    assert(ca.corr.count == 2 &&
           !strcmp(ca.corr.items[0].code, "THERMAL_THROTTLING_PERF_IMPACT") &&
           !strcmp(ca.corr.items[1].code, "THERMAL_COOLING_DEFICIT"));

    /* Diagnostic decision engine unit tests (1.9.0). */
    struct assessment da;
    assessment_init(&da);
    da.cpu = da.memory = da.storage = da.thermal = PASS;
    da.battery = da.performance = da.pcie = da.corporate = PASS;
    da.boot.verified = true;
    strcpy(da.boot.verdict, "PASS");
    da.bus.count = 1;
    da.bus.aer_supported_any = true;
    da.has_temp_sensor = true;
    da.peak_temp_mc = 70000;
    da.bench_complete = true;
    da.bench_ac_state = 1;
    da.bench_sustained_rate = 5000;
    da.bench_has_retention = true;
    da.bench_retention_pct = 95;
    correlate_run(&da);
    decision_run(&da);
    assert(da.decision.evaluated &&
           !strcmp(da.decision.disposition, "REUSE_READY") &&
           da.decision.confidence == DEC_CONF_HIGH &&
           da.decision.calibration_eligible &&
           da.decision.core_passed == 4 && da.decision.reason_count == 0);
    char dbuf[DECISION_JSON_SIZE];
    assert(decision_json(&da.decision, dbuf, sizeof dbuf) &&
           strstr(dbuf, "\"confidence\":\"HIGH\"") &&
           strstr(dbuf, "\"calibration_eligible\":true"));
    assert(!decision_json(&da.decision, dbuf, 16));

    /* Limited REUSE_READY (skipped pre-OS RAM & no AER) -> MEDIUM confidence. */
    da.boot.verified = false;
    strcpy(da.boot.verdict, "SKIPPED");
    da.bus.aer_supported_any = false;
    decision_run(&da);
    assert(!strcmp(da.decision.disposition, "REUSE_READY") &&
           da.decision.confidence == DEC_CONF_MEDIUM &&
           da.decision.action_count >= 1 &&
           strstr(da.decision.actions[0], "UEFI Deep Memory Test") != NULL);

    /* Bus-vs-SSD MANUAL_REVIEW prioritizes correlated M.2 inspection first. */
    assessment_init(&da);
    da.cpu = da.memory = da.storage = da.thermal = da.corporate = PASS;
    da.pcie = WARN;
    da.drives.count = 1;
    strcpy(da.drives.rows[0].name, "nvme0");
    strcpy(da.drives.rows[0].pci_addr, "0000:01:00.0");
    da.drives.rows[0].nvme = true;
    da.drives.rows[0].before.status = PASS;
    da.drives.rows[0].result = PASS;
    da.bus.count = 1;
    da.bus.status = WARN;
    strcpy(da.bus.rows[0].addr, "0000:01:00.0");
    da.bus.rows[0].is_storage = true;
    da.bus.rows[0].cor_delta = 184;
    da.bus.rows[0].result = WARN;
    correlate_run(&da);
    decision_run(&da);
    assert(!strcmp(da.decision.disposition, "MANUAL_REVIEW") &&
           da.decision.confidence == DEC_CONF_HIGH &&
           !da.decision.calibration_eligible &&
           da.decision.reason_count >= 1 &&
           !strcmp(da.decision.reasons[0].code, "PCIE_BUS_WARN") &&
           da.decision.action_count >= 1 &&
           strstr(da.decision.actions[0], "M.2") != NULL);

    /* Confirmed RAM FAIL -> NEEDS_SERVICE, HIGH confidence, MEMORY_FAIL first. */
    assessment_init(&da);
    da.cpu = da.corporate = PASS;
    da.memory = FAIL;
    da.drives.mode = PASSIVE;
    strcpy(da.boot.verdict, "FAIL");
    correlate_run(&da);
    decision_run(&da);
    assert(!strcmp(da.decision.disposition, "NEEDS_SERVICE") &&
           da.decision.confidence == DEC_CONF_HIGH &&
           !da.decision.calibration_eligible &&
           da.decision.reason_count >= 1 &&
           !strcmp(da.decision.reasons[0].code, "MEMORY_FAIL") &&
           da.decision.action_count >= 1 &&
           strstr(da.decision.actions[0], "RAM") != NULL);

    /* Peripheral, network & external firmware engine unit tests (1.9.5). */
    assert(!strcmp(periph_vendor_name(0x8086), "Intel"));
    assert(!strcmp(periph_vendor_name(0x10de), "NVIDIA"));
    struct pci_periph pp = {.category = "gpu", .vendor_id = 0x10de};
    assert(periph_eval_pci(&pp, false) == UNAVAILABLE && !strcmp(pp.reason, "pci_enumerated_no_kms"));
    pp = (struct pci_periph){.category = "wifi", .vendor_id = 0x8086, .driver = "iwlwifi"};
    assert(periph_eval_pci(&pp, false) == UNAVAILABLE && !strcmp(pp.reason, "firmware_not_staged"));
    assert(periph_eval_pci(&pp, true) == WARN && !strcmp(pp.reason, "wifi_init_failed_with_firmware"));
    pp = (struct pci_periph){.category = "wifi", .vendor_id = 0x8086, .driver = "iwlwifi",
                             .net_iface = "wlan0", .mac = "aa:bb:cc:dd:ee:01"};
    assert(periph_eval_pci(&pp, true) == PASS && !strcmp(pp.reason, "wifi_radio_ready"));
    pp.rfkill_hard = true;
    assert(periph_eval_pci(&pp, true) == WARN && !strcmp(pp.reason, "rfkill_hard_blocked"));
    pp = (struct pci_periph){.category = "wifi", .vendor_id = 0x14e4};
    assert(periph_eval_pci(&pp, false) == UNAVAILABLE && !strcmp(pp.reason, "proprietary_driver_required"));
    pp = (struct pci_periph){.category = "ethernet", .vendor_id = 0x8086, .driver = "e1000e",
                             .net_iface = "eth0", .mac = "52:54:00:12:34:56", .link_up = true};
    assert(periph_eval_pci(&pp, false) == PASS && !strcmp(pp.reason, "ethernet_link_up"));
    struct periph_report prp = {.scanned = true, .fw_staged = true, .fw_files = 12,
                                .fw_profile = "wide", .eth_count = 1, .eth_ready = 1,
                                .pci_count = 1, .status = PASS};
    prp.pci[0] = pp;
    strcpy(prp.pci[0].addr, "0000:00:03.0");
    strcpy(prp.pci[0].vendor_name, "Intel");
    char prbuf[2048];
    assert(periph_json(&prp, prbuf, sizeof prbuf) &&
           strstr(prbuf, "\"peripherals\"") && strstr(prbuf, "\"ethernet_link_up\""));
    assert(!periph_json(&prp, prbuf, 16));

    /* Interactive hardware checks unit tests (1.9.6). */
    assert(interactive_yuyv_to_rgb32(235, 128, 128, 16, 8, 0) == 0x00ffffffu);
    assert(interactive_yuyv_to_rgb32(16, 128, 128, 16, 8, 0) == 0x00000000u);
    uint8_t dark_frame[64] = {0};
    assert(!interactive_frame_luma_ok(dark_frame, sizeof dark_frame));
    uint8_t live_frame[64];
    for (size_t i = 0; i < sizeof live_frame; ++i) live_frame[i] = (uint8_t)(40 + (i % 60));
    assert(interactive_frame_luma_ok(live_frame, sizeof live_frame));
    struct assessment ia;
    assessment_init(&ia);
    ia.cpu = ia.memory = ia.storage = ia.thermal = ia.corporate = PASS;
    ia.interactive.ran = true;
    ia.interactive.display = PASS;
    ia.interactive.keyboard = PASS;
    ia.interactive.pointer = PASS;
    ia.interactive.ports = PASS;
    ia.interactive.camera = UNAVAILABLE;
    assert(interactive_eval(&ia.interactive) == UNAVAILABLE &&
           ia.interactive.passed_count == 4 && ia.interactive.skipped_count == 1);
    assert(!strcmp(classify_disposition(&ia), "REUSE_READY"));
    ia.interactive.keyboard = FAIL;
    ia.interactive.kbd_keys_tested = 60;
    ia.interactive.kbd_stuck_keys = 1;
    assert(interactive_eval(&ia.interactive) == FAIL && ia.interactive.failed_count == 1);
    assert(!strcmp(classify_disposition(&ia), "NEEDS_SERVICE"));
    decision_run(&ia);
    assert(!strcmp(ia.decision.disposition, "NEEDS_SERVICE") &&
           ia.decision.reason_count >= 1 &&
           !strcmp(ia.decision.reasons[0].code, "INTERACTIVE_KEYBOARD_FAIL"));
    char ibuf[INTERACTIVE_JSON_SIZE];
    assert(interactive_json(&ia.interactive, ibuf, sizeof ibuf) &&
           strstr(ibuf, "\"interactive\"") && strstr(ibuf, "\"stuck_keys\":1"));
    assert(!interactive_json(&ia.interactive, ibuf, 16));

    bool flag = false;
    uint8_t ev_off[5] = {6, 0, 0, 0, 0};
    uint8_t ev_on[5] = {6, 0, 0, 0, 1};
    assert(!efivar_parse_bool(ev_off, 4, &flag));
    assert(efivar_parse_bool(ev_off, 5, &flag) && !flag);
    assert(efivar_parse_bool(ev_on, 5, &flag) && flag);

    struct battery_info b = {0};
    unsigned health = 0;
    int64_t net_mw = 0;
    bool has_health = false, has_power = false;
    assert(battery_eval(&b, &health, &has_health, &net_mw, &has_power) == UNAVAILABLE);
    assert(!has_health && !has_power);

    b.energy_full_uwh = 44000000;
    b.energy_design_uwh = 50000000;
    b.power_now_uw = 18500000;
    b.charging = 1;
    assert(battery_eval(&b, &health, &has_health, &net_mw, &has_power) == PASS);
    assert(has_health && health == 88 && has_power && net_mw == 18500);

    b.energy_full_uwh = 35000000;
    b.charging = 0;
    b.discharging = 1;
    assert(battery_eval(&b, &health, &has_health, &net_mw, &has_power) == WARN);
    assert(health == 70 && net_mw == -18500);

    b.energy_full_uwh = 25000000;
    assert(battery_eval(&b, &health, &has_health, &net_mw, &has_power) == FAIL);
    assert(health == 50);

    /* Charge-based fallback (uAh + uA * uV). */
    struct battery_info bc = {
        .charge_full_uah = 4000000,
        .charge_design_uah = 5000000,
        .current_now_ua = 1500000,
        .voltage_now_uv = 12000000,
        .discharging = 1
    };
    assert(battery_eval(&bc, &health, &has_health, &net_mw, &has_power) == PASS);
    assert(has_health && health == 80 && has_power && net_mw == -18000);

    /* Contradictory energy (90%) vs charge (40%) -> UNAVAILABLE. */
    struct battery_info bbad = {
        .energy_full_uwh = 45000000, .energy_design_uwh = 50000000,
        .charge_full_uah = 2000000, .charge_design_uah = 5000000,
        .power_now_uw = 10000000 /* Unknown status -> do not guess sign */
    };
    assert(battery_eval(&bbad, &health, &has_health, &net_mw, &has_power) == UNAVAILABLE);
    assert(!has_health && !has_power);

    /* Implausible health (>120%, unit mismatch) -> UNAVAILABLE. */
    struct battery_info bunit = {
        .energy_full_uwh = 50000000, .energy_design_uwh = 50000, .idle = 1
    };
    assert(battery_eval(&bunit, &health, &has_health, &net_mw, &has_power) == UNAVAILABLE);
    assert(!has_health && has_power && net_mw == 0);

    /* USB-PD: offline ignores stale max capability; active contract beats max. */
    bool active_pd = false;
    assert(usb_pd_power_mw(false, 20000000, 3250000, 20000000, 3250000, &active_pd) == 0);
    assert(!active_pd);
    assert(usb_pd_power_mw(true, 0, 0, 20000000, 3250000, &active_pd) == 65000);
    assert(!active_pd);
    assert(usb_pd_power_mw(true, 15000000, 3000000, 20000000, 3250000, &active_pd) == 45000);
    assert(active_pd);

    struct mem_layout ml = {0};
    assert(strstr(upgrade_ram_summary(&ml), "unavailable") != NULL);
    ml.arrays = 1; ml.replaceable_empty = 1;
    assert(strstr(upgrade_ram_summary(&ml), "open replaceable") != NULL);
    ml.layout_inconsistent = true;
    assert(strstr(upgrade_ram_summary(&ml), "conflict") != NULL);
    ml.layout_inconsistent = false;
    ml.replaceable_empty = 0; ml.replaceable_populated = 2;
    assert(strstr(upgrade_ram_summary(&ml), "replaceable modules only") != NULL);
    ml.replaceable_populated = 0; ml.soldered_populated = 2;
    assert(strstr(upgrade_ram_summary(&ml), "soldered only") != NULL);
    ml.layout_inconsistent = true;
    assert(strstr(upgrade_ram_summary(&ml), "uncertain") != NULL);
    ml.layout_inconsistent = false;
    ml.replaceable_populated = 1;
    assert(strstr(upgrade_ram_summary(&ml), "hybrid") != NULL);

    /* Thermal, sensor filtering, retention, and RAPL math tests. */
    assert(hwmon_cpu_priority("coretemp") == 0);
    assert(hwmon_cpu_priority("k10temp") == 1);
    assert(hwmon_cpu_priority("nvme") == -1);
    assert(hwmon_cpu_priority("amdgpu") == -1);
    assert(!temp_mc_plausible(0));
    assert(!temp_mc_plausible(-5000));
    assert(!temp_mc_plausible(135000));
    assert(temp_mc_plausible(42000));

    bool valid = false;
    assert(throughput_retention_pct(0, 100, &valid) == 0 && !valid);
    assert(throughput_retention_pct(1000, 850, &valid) == 85 && valid);
    assert(throughput_retention_pct(1000, 1050, &valid) == 105 && valid);

    uint64_t mw = 0;
    assert(!rapl_avg_power_mw(1000, 2000, 0, 0, &mw));
    assert(rapl_avg_power_mw(1000000, 16000000, 0, 1000, &mw) && mw == 15000);
    /* Counter wraparound: max=1000000, start=900000, end=200000 -> delta=300000 uJ / 100 ms = 3000 mW. */
    assert(rapl_avg_power_mw(900000, 200000, 1000000, 100, &mw) && mw == 3000);
    /* Invalid wraparound without valid max_range -> false. */
    assert(!rapl_avg_power_mw(900000, 200000, 500000, 100, &mw));

    /* Offline reference profile parsing, matching, and evaluation. */
    struct ref_profile rp[2];
    assert(!profile_parse_line("# comment line\n", &rp[0]));
    assert(!profile_parse_line("bad\tshort\n", &rp[0]));
    /* Inverted percentiles (p10 > p50) must be rejected. */
    assert(!profile_parse_line(
        "p-bad\tdiag-mc-v2\ti5-1245U\tLENOVO\t*\tac\t8\t6\t10\tlab\t500\t400\t600\t80\t90\n",
        &rp[0]));
    /* Valid under-sampled profile (n=3) parses, but must not match. */
    assert(profile_parse_line(
        "p-small\tdiag-mc-v2\ti5-1245U\tLENOVO\t*\tac\t8\t6\t3\tlab\t400\t450\t500\t80\t90\n",
        &rp[0]));
    /* Valid calibrated profile (n=12). */
    assert(profile_parse_line(
        "p-valid\tdiag-mc-v2\ti5-1245U\tLENOVO\t*\tac\t8\t6\t12\tlab\t400\t450\t500\t80\t90\n",
        &rp[1]));

    struct bench_context ctx = {
        .bench_version = BENCHMARK_VERSION,
        .cpu_model = "12th Gen Intel(R) Core(TM) i5-1245U",
        .vendor = "LENOVO",
        .board = "21AH",
        .ac_state = 1,
        .workers = 8,
        .duration_s = 6,
        .sustained_rate = 440,
        .retention_pct = 88,
        .has_retention = true
    };
    const struct ref_profile *hit = profile_match(rp, 2, &ctx);
    assert(hit == &rp[1]);
    assert(profile_eval_perf(hit, 440, 88, true) == PASS);
    assert(profile_eval_perf(hit, 390, 88, true) == WARN);
    assert(profile_eval_perf(hit, 440, 75, true) == WARN);

    /* Different worker count (12 vs 8) must NOT match. */
    ctx.workers = 12;
    assert(profile_match(rp, 2, &ctx) == NULL);
    ctx.workers = 8;

    /* Battery or unknown AC state must not match an "ac" profile. */
    ctx.ac_state = 0;
    assert(profile_match(rp, 2, &ctx) == NULL);
    ctx.ac_state = -1;
    assert(profile_match(rp, 2, &ctx) == NULL);
    /* Wrong duration must not match. */
    ctx.ac_state = 1;
    ctx.duration_s = 10;
    assert(profile_match(rp, 2, &ctx) == NULL);
}

struct mock_mem_ctx {
    uint64_t order[8];
    size_t order_len;
    uint64_t tick;
    int fail_claim_at;
    int claim_count;
    int cancel_after;
    int poll_count;
    bool inject_high;
    bool inject_many;
    bool inject_movinv;
    bool inject_multi_range;
};

static bool mock_claim(void *vctx, uint64_t phys_base, uint64_t bytes,
                       volatile uint64_t **ptr_out)
{
    struct mock_mem_ctx *c = vctx;
    ++c->claim_count;
    if (c->fail_claim_at && c->claim_count == c->fail_claim_at) return false;
    if (c->order_len < 8) c->order[c->order_len++] = phys_base;
    *ptr_out = calloc(1, (size_t)bytes);
    return *ptr_out != NULL;
}

static void mock_release(void *vctx, uint64_t phys_base, uint64_t bytes,
                         volatile uint64_t *ptr)
{
    (void)vctx; (void)phys_base; (void)bytes;
    free((void *)ptr);
}

static uint64_t mock_now_ms(void *vctx)
{
    struct mock_mem_ctx *c = vctx;
    return c->tick += 5;
}

static bool mock_poll(void *vctx)
{
    struct mock_mem_ctx *c = vctx;
    ++c->poll_count;
    return c->cancel_after && c->poll_count >= c->cancel_after;
}

static void mock_before_verify(void *vctx, uint64_t phys_base, uint64_t bytes,
                               volatile uint64_t *ptr, enum mem_pattern pat, uint32_t pass)
{
    (void)bytes; (void)pass;
    struct mock_mem_ctx *c = vctx;
    if (c->inject_high && phys_base >= UINT64_C(0x100000000) && pat == MEM_PAT_ADDR_OWN) {
        ptr[8] ^= UINT64_C(0x0000000000000040);
        c->inject_high = false;
    }
    if (c->inject_many && pat == MEM_PAT_PRNG) {
        for (size_t i = 0; i < 80; ++i) ptr[i] ^= 1u;
        c->inject_many = false;
    }
    if (c->inject_movinv && pat == MEM_PAT_MOVINV_SEED) {
        ptr[3] ^= UINT64_C(0x0000000000000080);
        c->inject_movinv = false;
    }
    if (c->inject_multi_range && pat == MEM_PAT_ADDR_OWN) {
        ptr[1] ^= UINT64_C(0x0000000000000002);
    }
}

static void memcore_tests(void)
{
    /* Alternating low/high schedule order. */
    assert(mem_alternating_index(0, 4) == 0);
    assert(mem_alternating_index(1, 4) == 3);
    assert(mem_alternating_index(2, 4) == 1);
    assert(mem_alternating_index(3, 4) == 2);

    /* 3-metric coverage percentage math (hundredths of a percent). */
    assert(mem_pct_x100(16u * 1024ULL * 1024ULL, 15872u * 1024ULL * 1024ULL) == 10u); /* 0.10% */
    assert(mem_pct_x100(16u * 1024ULL * 1024ULL, 16384u * 1024ULL * 1024ULL) == 9u);  /* 0.09% */
    assert(mem_pct_x100(4096, 4096) == 10000u);                               /* 100.00% */

    /* 1. Clean 2-pass run (with cache flush + real Moving Inversions): unique coverage counts once. */
    struct mem_engine_report rep;
    mem_report_init(&rep);
    assert(mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096));
    assert(mem_report_add_eligible(&rep, UINT64_C(0x100000000), 4096));
    assert(mem_report_add_eligible(&rep, UINT64_C(0x200000), 4096));
    assert(mem_report_add_eligible(&rep, UINT64_C(0x200000000), 4096));
    struct mock_mem_ctx ctx = {0};
    struct mem_ops ops = {
        .ctx = &ctx, .claim_range = mock_claim, .release_range = mock_release,
        .now_ms = mock_now_ms, .poll_cancel = mock_poll
    };
    struct mem_run_config cfg_fast = {
        .passes = 2, .policy = MEM_POLICY_FAIL_FAST, .error_limit = MEM_MAX_ERRORS, .flush_cache = true
    };
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_PASS);
    assert(rep.unique_tested_bytes == rep.initial_eligible_bytes && rep.initial_eligible_bytes == 16384);
    assert(rep.completed_passes == 2 && rep.total_errors == 0);
    assert(ctx.order[0] == UINT64_C(0x100000));
    assert(ctx.order[1] == UINT64_C(0x200000000));
    assert(ctx.order[2] == UINT64_C(0x200000));
    assert(ctx.order[3] == UINT64_C(0x100000000));

    /* 2. Mismatch above 4 GiB: exact phys_addr & mask, FAIL even when stopped early. */
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    mem_report_add_eligible(&rep, UINT64_C(0x100000000), 4096);
    ctx = (struct mock_mem_ctx){.inject_high = true};
    ops.before_verify = mock_before_verify;
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_FAIL);
    assert(rep.total_errors == 1 && rep.sample_count == 1);
    assert(rep.samples[0].phys_addr == UINT64_C(0x100000040));
    assert(rep.samples[0].xor_mask == UINT64_C(0x40));
    assert(rep.samples[0].pattern == MEM_PAT_ADDR_OWN);

    /* 3. Seeded Moving Inversions mismatch detection & seed uniqueness across passes. */
    assert(mem_pass_seed(0) != mem_pass_seed(1));
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    ctx = (struct mock_mem_ctx){.inject_movinv = true};
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_FAIL);
    assert(rep.total_errors == 1 && rep.samples[0].pattern == MEM_PAT_MOVINV_SEED);
    assert(rep.samples[0].phys_addr == UINT64_C(0x100018));
    assert(rep.samples[0].xor_mask == UINT64_C(0x80));
    assert(rep.samples[0].seed == mem_pass_seed(0));

    /* 4. Collect Evidence policy captures errors across multiple ranges & saturates log safely. */
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    mem_report_add_eligible(&rep, UINT64_C(0x100000000), 4096);
    ctx = (struct mock_mem_ctx){.inject_multi_range = true};
    struct mem_run_config cfg_collect = {
        .passes = 1, .policy = MEM_POLICY_COLLECT_EVIDENCE, .error_limit = 64, .flush_cache = false
    };
    assert(mem_engine_run(&rep, &ops, &cfg_collect) == MEM_FAIL);
    assert(rep.total_errors == 2 && rep.sample_count == 2);
    assert(rep.samples[0].phys_addr == UINT64_C(0x100008));
    assert(rep.samples[1].phys_addr == UINT64_C(0x100000008));

    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    ctx = (struct mock_mem_ctx){.inject_many = true};
    assert(mem_engine_run(&rep, &ops, &cfg_collect) == MEM_FAIL);
    assert(rep.total_errors == 64 && rep.sample_count == MEM_MAX_ERRORS);
    assert(rep.unique_tested_bytes == 0 && rep.completed_passes == 0);

    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    ctx = (struct mock_mem_ctx){.inject_many = true};
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_FAIL);
    assert(rep.total_errors == 1 && rep.sample_count == 1);
    assert(rep.unique_tested_bytes == 0);

    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    ctx = (struct mock_mem_ctx){.inject_many = true};
    cfg_collect.error_limit = 0;
    assert(mem_engine_run(&rep, &ops, &cfg_collect) == MEM_FAIL);
    assert(rep.total_errors == 80 && rep.sample_count == MEM_MAX_ERRORS);

    /* 5. Untested eligible memory (capped/excluded) must NEVER yield PASS. */
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    mem_report_account_untested_eligible(&rep, UINT64_C(0x200000), 4096 * 99u, 7, "untested");
    ctx = (struct mock_mem_ctx){0};
    ops.before_verify = NULL;
    cfg_fast.passes = 1;
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_INCOMPLETE);
    assert(mem_pct_x100(rep.unique_tested_bytes, rep.initial_eligible_bytes) == 100u); /* 1.00% */

    /* 6. Failed allocation -> INCOMPLETE. */
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    mem_report_add_eligible(&rep, UINT64_C(0x200000), 4096);
    ctx = (struct mock_mem_ctx){.fail_claim_at = 2};
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_INCOMPLETE);
    assert(rep.alloc_failures == 1 && rep.unique_tested_bytes == 4096);

    /* 7. Interrupted run -> INCOMPLETE. */
    mem_report_init(&rep);
    mem_report_add_eligible(&rep, UINT64_C(0x100000), 4096);
    ctx = (struct mock_mem_ctx){.cancel_after = 2};
    assert(mem_engine_run(&rep, &ops, &cfg_fast) == MEM_INCOMPLETE);
    assert(rep.interrupted);

    /* 8. Unaligned and zero-length cache flush must remain safe. */
    uint8_t flush_buf[128] = {0};
    mem_flush_cache(flush_buf + 3, 70);
    mem_flush_cache(flush_buf, 0);
    mem_flush_cache(NULL, 64);
}

static void session_tests(void)
{
    struct assessment a;
    assessment_init(&a);
    a.cpu = a.storage = a.thermal = a.corporate = PASS;
    struct boot_session *s = &a.boot;
#define SID "0123456789abcdef0123456789abcdef"
#define TOKEN SESSION_ARG SID ":"
    assert(!session_parse(s, "quiet"));
    assert(!session_parse(s, TOKEN "PASS:2:00000000:0:4096:0:1"));
    assert(!session_parse(s, TOKEN "PASS:1000:00000000:4096:4096:0:1"));
    assert(!session_parse(s, TOKEN "PASS:1:00000000:4096:4096:0:1 " TOKEN "FAIL"));
    assert(!session_parse(s, TOKEN "FAIL:1:00000000:0:4096:0:0"));
    assert(!session_parse(s, TOKEN "INCOMPLETE:0:00000000:0:18446744073709551616:0:0"));
    merge_memory(&a, PASS);
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    assert(session_parse(s, TOKEN "SKIPPED:0:00000000:0:0:0:0"));
    merge_memory(&a, PASS);
    assert(!strcmp(memory_result(&a), "PASS_LIMITED"));
    assert(session_parse(s, "quiet " TOKEN "PASS:2:00000000:4096:4096:0:2 rdinit=/init"));
    merge_memory(&a, PASS);
    assert(a.memory == UNAVAILABLE);
    const char json[] = SESSION_JSON_START SID SESSION_VERDICT "PASS\",\n  \"example\": 1\n}\n";
    s->crc = session_crc(json, strlen(json));
    assert(SESSION_MAX_JSON == 512u * 1024u);
    assert(session_matches(s, json, strlen(json)));
    assert(!session_matches(s, json, strlen(json)-1));
    s->id[0] = 'f';
    assert(!session_matches(s, json, strlen(json)));
    s->id[0] = '0';
    s->verified = true;
    merge_memory(&a, PASS);
    assert(!strcmp(classify_disposition(&a), "REUSE_READY"));
    merge_memory(&a, FAIL);
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
    assert(session_parse(s, TOKEN "INCOMPLETE:2:00000000:0:4096:0:0"));
    s->verified = true;
    merge_memory(&a, PASS);
    assert(!strcmp(memory_result(&a), "INCOMPLETE"));
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    assert(session_parse(s, TOKEN "FAIL:0:00000000:0:4096:1:0"));
    merge_memory(&a, PASS);
    assert(a.linux_memory == PASS && a.memory == FAIL);
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
#undef SID
#undef TOKEN
}

#ifdef CPU_TEST_HARNESS
static void integrity_tests(void)
{
    struct assessment a;
    assessment_init(&a);
    struct cpu_report *r = &a.integrity;
    enum status normal = cpu_integrity(r, 0);
    assert(r->count > 0 && r->completed == r->count);
    assert(normal == (r->eligible <= CPU_LIMIT ? PASS : UNAVAILABLE));
    for (unsigned i = 0; i < r->count; ++i) {
        assert(r->rows[i].rounds == 1);
        if (i) assert(r->rows[i].id > r->rows[i-1].id);
    }
    cpu_test_fault = r->rows[0].id;
    a.cpu = cpu_integrity(r, 0);
    assert(a.cpu == FAIL && r->rows[0].mismatch);
    assert(!strcmp(r->rows[0].issue, "integer"));
    assert((r->rows[0].expected ^ r->rows[0].actual) == 1);
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
    char buf[INTEGRITY_JSON_SIZE];
    assert(cpu_json(r, buf, sizeof buf) && strstr(buf, "\"issue\":\"integer\""));
    assert(!cpu_json(r, buf, 10));
    cpu_test_fault = -1;
    cpu_test_hot = true;
    assert(cpu_integrity(r, 0) == UNAVAILABLE && r->hot && r->has_peak && !r->count);
    cpu_test_hot = false;
}
#endif

static void telemetry_tests(void)
{
    struct assessment a;
    assessment_init(&a);
    struct telemetry *t = &a.trace;
    struct telemetry_sample s = empty_sample(LOAD, 0);
    s.ac = 1;
    s.battery_mw = -1500;
    s.temp = 60000;
    for (unsigned i=0; i<TRACE_CAP; ++i) {
        s.ms = i*1000;
        trace_add(t,s);
        if (i==1) assert(!trace_warning(t));
        if (i==2) assert(trace_warning(t));
    }
    assert(t->count==TRACE_CAP && !t->incomplete);
    char *json = malloc(TRACE_JSON_SIZE);
    assert(json && trace_json(t,json,TRACE_JSON_SIZE));
    assert(!trace_json(t,json,100));
    free(json);
    trace_add(t,s);
    assert(t->incomplete && t->count==TRACE_CAP);
    a.cpu=a.memory=a.storage=a.thermal=PASS;
    assert(!strcmp(classify_disposition(&a),"MANUAL_REVIEW"));
    a.storage=FAIL;
    assert(!strcmp(classify_disposition(&a),"NEEDS_SERVICE"));
}

int main(void)
{
    telemetry_tests();
    session_tests();
    ram_tests();
    storage_tests();
    audit_tests();
    assert(cpu_check() == PASS);
#ifdef CPU_TEST_HARNESS
    integrity_tests();
#endif
    struct summary s = {0};
    assert(!strcmp(verdict(&s), "INCOMPLETE"));
    record(&s, PASS);
    assert(!strcmp(verdict(&s), "PASS") && score(&s) == 100);
    record(&s, WARN);
    assert(!strcmp(verdict(&s), "READY WITH WARNINGS") && score(&s) == 93);
    record(&s, UNAVAILABLE);
    assert(!strcmp(verdict(&s), "INCOMPLETE"));
    record(&s, FAIL);
    assert(!strcmp(verdict(&s), "NEEDS REPAIR") && score(&s) == 68);
    for (int i = 0; i < 4; ++i) record(&s, FAIL);
    assert(score(&s) == 0);
    /* Confirmed RAM error must override an otherwise high aggregate score. */
    struct summary mem_bad = {.passes = 3, .failures = 1, .memory_failed = true};
    assert(score(&mem_bad) == 0 && !strcmp(verdict(&mem_bad), "NEEDS REPAIR"));

    /* Finding classification across all dimensions, GPT GUID lookup, and export. */
    struct assessment a;
    assessment_init(&a);
    a.cpu = PASS; a.memory = PASS; a.storage = PASS;
    assert(coverage(&a).missing == 5);
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    a.thermal = PASS; a.corporate = PASS;
    assert(!strcmp(classify_disposition(&a), "REUSE_READY"));
    a.battery = FAIL;
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
    a.battery = WARN;
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    a.battery = PASS; a.performance = FAIL;
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
    a.performance = WARN;
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    a.performance = PASS; a.thermal = FAIL;
    assert(!strcmp(classify_disposition(&a), "NEEDS_SERVICE"));
    a.thermal = PASS; a.corporate = WARN;
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));
    a.corporate = PASS; a.storage = UNAVAILABLE;
    assert(!strcmp(classify_disposition(&a), "MANUAL_REVIEW"));

    /* Synthetic GPT head: LBA 1 header + LBA 2 with partition 2 = DIAG_REPORTS_GPT_GUID. */
    uint8_t gpt[4 * 512] = {0};
    memcpy(gpt + 512, "EFI PART", 8);
    gpt[512 + 72] = 2;    /* part_lba = 2 */
    gpt[512 + 80] = 4;    /* num_entries = 4 */
    gpt[512 + 84] = 128;  /* entry_size = 128 */
    gpt[1024 + 0] = 0x28; /* non-zero type GUID for part 1 */
    gpt[1024 + 128 + 0] = 0xA2; /* non-zero type GUID for part 2 */
    memcpy(gpt + 1024 + 128 + 16, DIAG_REPORTS_GPT_GUID, 16);
    assert(gpt_find_part_num(gpt, sizeof gpt, DIAG_REPORTS_GPT_GUID) == 2);
    gpt[1024 + 128 + 31] ^= 1;
    assert(gpt_find_part_num(gpt, sizeof gpt, DIAG_REPORTS_GPT_GUID) == 0);

    char fname[32];
    sanitize_filename("PF-123 / ABC!", fname, sizeof fname);
    assert(!strcmp(fname, "PF-123_ABC"));
    sanitize_filename("///", fname, sizeof fname);
    assert(!strcmp(fname, "unknown"));

    const char *tmp_export = "build/test-export.txt";
    unlink(tmp_export);
    const char *sample_txt = "DiagnosticsOS 0.8 test report\nDisposition: REUSE_READY\n";
    assert(export_write_and_verify(tmp_export, sample_txt, strlen(sample_txt)));
    /* Must refuse overwriting an existing report file (O_EXCL). */
    assert(!export_write_and_verify(tmp_export, sample_txt, strlen(sample_txt)));
    unlink(tmp_export);

    /* JSON escaping and structured report formatting. */
    char esc[64];
    json_escape("ACME \"Pro\" \\X\n", esc, sizeof esc);
    assert(!strcmp(esc, "ACME \\\"Pro\\\" \\\\X "));

    char jout[2048];
    a.cpu = PASS; a.memory = PASS; a.storage = PASS;
    a.battery = PASS; a.thermal = PASS; a.performance = UNAVAILABLE;
    a.pcie = PASS; a.corporate = PASS;
    a.bench_workers = 8; a.bench_duration_s = 6;
    a.bench_sustained_rate = 45000; a.bench_retention_pct = 92;
    a.bench_has_retention = true; a.bench_ac_state = 1;
    size_t jlen = format_assessment_json(&a, DIAG_VERSION, "6.12.123", "LENOVO",
                                         "ThinkPad T14", "21AH", "1.20",
                                         "PF123", "i5-1245U", jout, sizeof jout);
    assert(jlen > 0);
    assert(strstr(jout, "\"disposition\": \"REUSE_READY\"") != NULL);
    assert(strstr(jout, "\"sustained_rate\": 45000") != NULL);
    assert(strstr(jout, "\"ac_state\": \"ac\"") != NULL);
    memcore_tests();
}
