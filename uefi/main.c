#include "efi.h"
#include "../src/memcore.h"

static uint64_t rdtsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

struct boot_session session;

/* Prefer firmware entropy. The fallback is a correlation ID, not a secret. */
struct rng_protocol {
    void *get_info;
    EFI_STATUS (EFIAPI *get_rng)(void *, const EFI_GUID *, uint64_t, uint8_t *);
};

static void start_session(EFI_SYSTEM_TABLE *st)
{
    static const EFI_GUID rng_guid = {
        0x3152bca5, 0xeade, 0x433d, {0x86,0x2e,0xc0,0x1c,0xdc,0x29,0x1f,0x44}
    };
    uint64_t id[2];
    void *iface = NULL;
    EFI_BOOT_SERVICES *bs = st->BootServices;
    if (EFI_ERROR(bs->LocateProtocol(&rng_guid, NULL, &iface)) || !iface ||
        EFI_ERROR(((struct rng_protocol *)iface)->get_rng(iface, NULL, sizeof id, (uint8_t *)id))) {
        id[0] = rdtsc_now();
        bs->Stall(1000);
        id[1] = rdtsc_now() ^ (uintptr_t)st;
    }
    struct strbuf b;
    sb_init(&b, session.id, sizeof session.id);
    sb_put_hex64(&b, id[0], 16);
    sb_put_hex64(&b, id[1], 16);
    sb_init(&b, session.verdict, sizeof session.verdict);
    sb_puts(&b, "SKIPPED");
    con_puts(st, "UEFI session: ");
    con_puts(st, session.id);
    con_puts(st, "\n");
}

static uint64_t calibrate_tsc_per_ms(EFI_BOOT_SERVICES *bs)
{
    uint64_t t0 = rdtsc_now();
    bs->Stall(50000); /* 50 ms */
    uint64_t t1 = rdtsc_now();
    uint64_t diff = t1 > t0 ? (t1 - t0) : 50000000u;
    uint64_t per_ms = diff / 50u;
    return per_ms ? per_ms : 1000000u;
}

static void sb_put_pct_x100(struct strbuf *sb, uint64_t x100)
{
    sb_put_u64(sb, x100 / 100u);
    sb_putc(sb, '.');
    uint64_t frac = x100 % 100u;
    sb_putc(sb, (char)('0' + (frac / 10u)));
    sb_putc(sb, (char)('0' + (frac % 10u)));
    sb_putc(sb, '%');
}

static const char *efi_mem_reason(uint32_t type)
{
    switch (type) {
    case EfiReservedMemoryType: return "firmware_reserved";
    case EfiLoaderCode: return "loader_code";
    case EfiLoaderData: return "loader_data";
    case EfiBootServicesCode: return "boot_services_code";
    case EfiBootServicesData: return "boot_services_data";
    case EfiRuntimeServicesCode: return "runtime_services_code";
    case EfiRuntimeServicesData: return "runtime_services_data";
    case EfiUnusableMemory: return "unusable_memory";
    case EfiACPIReclaimMemory: return "acpi_reclaim";
    case EfiACPIMemoryNVS: return "acpi_nvs";
    case EfiMemoryMappedIO: return "mmio";
    case EfiMemoryMappedIOPortSpace: return "mmio_port_space";
    case EfiPalCode: return "pal_code";
    case EfiPersistentMemory: return "persistent_memory";
    default: return "firmware_other";
    }
}

static bool efi_type_is_ram(uint32_t type)
{
    return type == EfiConventionalMemory || type == EfiLoaderCode ||
           type == EfiLoaderData || type == EfiBootServicesCode ||
           type == EfiBootServicesData || type == EfiRuntimeServicesCode ||
           type == EfiRuntimeServicesData || type == EfiACPIReclaimMemory ||
           type == EfiACPIMemoryNVS || type == EfiPersistentMemory;
}

#ifdef UEFI_TEST_HARNESS
enum test_mode {
    MODE_MENU = 0,
    MODE_AUTO_RUN,
    MODE_BAD_CRC,
    MODE_INJECT_HIGH,
    MODE_SIM_ALLOC_FAIL,
    MODE_SIM_INTERRUPT
};
#endif

struct uefi_run_ctx {
    EFI_SYSTEM_TABLE *st;
    struct uefi_display *disp;
    uint64_t tsc_per_ms;
    uint64_t last_wd_ms;
#ifdef UEFI_TEST_HARNESS
    enum test_mode mode;
    uint32_t claim_calls;
    uint32_t poll_calls;
    bool injected;
#endif
};

static uint64_t uefi_now_ms(void *vctx)
{
    struct uefi_run_ctx *c = vctx;
    return rdtsc_now() / c->tsc_per_ms;
}

static bool uefi_claim_range(void *vctx, uint64_t phys_base, uint64_t bytes,
                             volatile uint64_t **ptr_out)
{
    struct uefi_run_ctx *c = vctx;
#ifdef UEFI_TEST_HARNESS
    ++c->claim_calls;
    if (c->mode == MODE_SIM_ALLOC_FAIL && c->claim_calls == 1)
        return false;
#endif
    uint64_t pages = bytes / 4096u;
    uint64_t addr = phys_base;
    EFI_STATUS rc = c->st->BootServices->AllocatePages(AllocateAddress, EfiLoaderData, pages, &addr);
    if (EFI_ERROR(rc) || addr != phys_base) return false;
    *ptr_out = (volatile uint64_t *)(uintptr_t)phys_base;
    return true;
}

static void uefi_release_range(void *vctx, uint64_t phys_base, uint64_t bytes,
                               volatile uint64_t *ptr)
{
    (void)ptr;
    struct uefi_run_ctx *c = vctx;
    c->st->BootServices->FreePages(phys_base, bytes / 4096u);
}

static bool uefi_poll_cancel(void *vctx)
{
    struct uefi_run_ctx *c = vctx;
    uint64_t now = uefi_now_ms(c);
    if (now >= c->last_wd_ms + 30000u) {
        c->st->BootServices->SetWatchdogTimer(300, 0x10000, 0, NULL);
        c->last_wd_ms = now;
    }
#ifdef UEFI_TEST_HARNESS
    ++c->poll_calls;
    if (c->mode == MODE_SIM_INTERRUPT && c->poll_calls >= 3)
        return true;
#endif
    if (c->st->ConIn) {
        EFI_INPUT_KEY key;
        while (!EFI_ERROR(c->st->ConIn->ReadKeyStroke(c->st->ConIn, &key))) {
            if (key.ScanCode == 0x17 || key.UnicodeChar == 'q' || key.UnicodeChar == 'Q')
                return true;
        }
    }
    return false;
}

#ifdef UEFI_TEST_HARNESS
static void uefi_before_verify(void *vctx, uint64_t phys_base, uint64_t bytes,
                               volatile uint64_t *ptr, enum mem_pattern pat, uint32_t pass)
{
    (void)bytes; (void)pat; (void)pass;
    struct uefi_run_ctx *c = vctx;
    if (c->mode == MODE_INJECT_HIGH && !c->injected && phys_base >= UINT64_C(0x100000000)) {
        /* Flip bit 6 at phys_base + 0x40 (guaranteed above 4 GiB). */
        ptr[8] ^= UINT64_C(0x0000000000000040);
        c->injected = true;
    }
}
#endif

static void uefi_on_progress(void *vctx, const struct mem_progress *p)
{
    struct uefi_run_ctx *c = vctx;
    char line[160];
    struct strbuf sb;

    disp_fill_rect(c->disp, 24, 96, 760, 140, 0x101820);

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Range: 0x"); sb_put_hex64(&sb, p->range_base, 16);
    sb_puts(&sb, " - 0x"); sb_put_hex64(&sb, p->range_base + p->range_bytes - 1u, 16);
    disp_draw_text(c->disp, 32, 104, line, 0xE6EDF3, 0x101820);

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Pass: "); sb_put_u64(&sb, p->pass);
    sb_putc(&sb, '/'); sb_put_u64(&sb, p->planned_passes);
    sb_puts(&sb, "  Pattern: "); sb_puts(&sb, mem_pattern_name(p->pattern));
    sb_puts(&sb, "  Elapsed: "); sb_put_u64(&sb, p->elapsed_ms / 1000u); sb_putc(&sb, 's');
    disp_draw_text(c->disp, 32, 128, line, 0x9FB3C8, 0x101820);

    uint64_t cov_x100 = mem_pct_x100(p->unique_tested_bytes, p->initial_eligible_bytes);
    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Eligible tested: "); sb_put_u64(&sb, p->unique_tested_bytes / (1024u * 1024u));
    sb_puts(&sb, " / "); sb_put_u64(&sb, p->initial_eligible_bytes / (1024u * 1024u));
    sb_puts(&sb, " MiB ("); sb_put_pct_x100(&sb, cov_x100);
    sb_puts(&sb, ")   Errors: "); sb_put_u64(&sb, p->total_errors);
    disp_draw_text(c->disp, 32, 152, line, p->total_errors ? 0xFF6B6B : 0x7CE38B, 0x101820);

    disp_draw_text(c->disp, 32, 184, "Press [Esc] or [Q] to cancel test", 0xFFD166, 0x101820);
}

static bool collect_memory_map(EFI_HANDLE image, EFI_SYSTEM_TABLE *st,
                               struct mem_engine_report *rep)
{
    EFI_BOOT_SERVICES *bs = st->BootServices;

    uint64_t img_base = 0, img_end = 0;
    void *li_iface = NULL;
    if (!EFI_ERROR(bs->HandleProtocol(image, &gEfiLoadedImageProtocolGuid, &li_iface))) {
        EFI_LOADED_IMAGE_PROTOCOL *li = li_iface;
        img_base = (uint64_t)(uintptr_t)li->ImageBase;
        img_end = img_base + li->ImageSize;
    }

    uint64_t map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_ver = 0;
    void *map_buf = NULL;
    bool got_map = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        EFI_STATUS rc = bs->GetMemoryMap(&map_size, map_buf, &map_key, &desc_size, &desc_ver);
        if (!EFI_ERROR(rc)) {
            got_map = true;
            break;
        }
        if (map_buf) {
            bs->FreePool(map_buf);
            map_buf = NULL;
        }
        if (rc != EFI_BUFFER_TOO_SMALL) return false;
        map_size += 8192u;
        if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, map_size, &map_buf)))
            return false;
    }
    if (!got_map || !map_buf || desc_size < sizeof(EFI_MEMORY_DESCRIPTOR)) {
        if (map_buf) bs->FreePool(map_buf);
        return false;
    }

    for (uint64_t off = 0; off + desc_size <= map_size; off += desc_size) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)((const uint8_t *)map_buf + off);
        uint64_t bytes = d->NumberOfPages * 4096u;
        if (!bytes) continue;
        if (efi_type_is_ram(d->Type))
            rep->installed_ram_bytes += bytes;

        if (d->Type != EfiConventionalMemory) {
            mem_report_add_excluded(rep, d->PhysicalStart, bytes, d->Type, efi_mem_reason(d->Type));
            continue;
        }
        if (d->Attribute & (EFI_MEMORY_RP | EFI_MEMORY_RO)) {
            mem_report_add_excluded(rep, d->PhysicalStart, bytes, d->Type, "protected_attribute");
            continue;
        }

        uint64_t base = d->PhysicalStart;
        uint64_t len = bytes;
        if (base == 0) {
            mem_report_add_excluded(rep, 0, 4096u, d->Type, "null_page_reserved");
            if (len <= 4096u) continue;
            base += 4096u;
            len -= 4096u;
        }
        if (img_end > img_base && base < img_end && (base + len) > img_base) {
            mem_report_add_excluded(rep, base, len, d->Type, "engine_image_overlap");
            continue;
        }
        mem_report_add_eligible(rep, base, len);
    }

    bs->FreePool(map_buf);
    return true;
}

#ifdef UEFI_TEST_HARNESS
static bool parse_cfg(const char *cfg, enum test_mode *mode, uint32_t *passes)
{
    if (!cfg || !*cfg) return false;
    *passes = 1;
    if (strncmp(cfg, "mode=inject_high", 16) == 0) {
        *mode = MODE_INJECT_HIGH;
        return true;
    }
    if (strncmp(cfg, "mode=sim_alloc_fail", 19) == 0) {
        *mode = MODE_SIM_ALLOC_FAIL;
        return true;
    }
    if (strncmp(cfg, "mode=sim_interrupt", 18) == 0) {
        *mode = MODE_SIM_INTERRUPT;
        return true;
    }
    if (strncmp(cfg, "mode=bad_crc", 12) == 0) {
        *mode = MODE_BAD_CRC;
        return true;
    }
    if (strncmp(cfg, "mode=auto", 9) == 0) {
        *mode = MODE_AUTO_RUN;
        return true;
    }
    return false;
}
#endif

static int show_boot_menu(EFI_SYSTEM_TABLE *st, struct uefi_display *disp)
{
    disp_clear(disp, 0x0B1219);
    disp_draw_text(disp, 32, 32, "DiagnosticsOS UEFI Memory Engine 2.0.0", 0x58A6FF, 0x0B1219);
    disp_draw_text(disp, 32, 72, "[1] Deep Memory Test - Fail Fast (stop on first error)", 0xE6EDF3, 0x0B1219);
    disp_draw_text(disp, 32, 96, "[2] Deep Memory Test - Collect Evidence (sample multiple errors)", 0xE6EDF3, 0x0B1219);
    disp_draw_text(disp, 32, 120, "[3] Continue to DiagnosticsOS Linux (default)", 0xE6EDF3, 0x0B1219);

    con_puts(st, "DiagnosticsOS UEFI Memory Engine 2.0.0\n");
    con_puts(st, "[1] Deep Memory Test (Fail Fast)  [2] Collect Evidence  [3] Boot Linux (auto in 5s)\n");

    for (int sec = 5; sec > 0; --sec) {
        char msg[64];
        struct strbuf sb;
        sb_init(&sb, msg, sizeof msg);
        sb_puts(&sb, "Booting DiagnosticsOS Linux in ");
        sb_put_u64(&sb, (uint64_t)sec);
        sb_puts(&sb, "s...   ");
        disp_draw_text(disp, 32, 160, msg, 0xFFD166, 0x0B1219);

        for (int tick = 0; tick < 20; ++tick) {
            if (st->ConIn) {
                EFI_INPUT_KEY key;
                if (!EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
                    if (key.UnicodeChar == '1' || key.UnicodeChar == 'm' || key.UnicodeChar == 'M')
                        return 1;
                    if (key.UnicodeChar == '2' || key.UnicodeChar == 'c' || key.UnicodeChar == 'C')
                        return 2;
                    if (key.UnicodeChar == '3' || key.UnicodeChar == '\r' || key.UnicodeChar == ' ')
                        return 0;
                }
            }
            st->BootServices->Stall(50000);
        }
    }
    return 0;
}

static void print_summary(EFI_SYSTEM_TABLE *st, struct uefi_display *disp,
                          const struct mem_engine_report *rep, bool exported,
                          const char *file, const char *export_err)
{
    enum mem_verdict v = mem_compute_verdict(rep);
    uint64_t elig_x100 = mem_pct_x100(rep->unique_tested_bytes, rep->initial_eligible_bytes);
    uint64_t inst_x100 = mem_pct_x100(rep->unique_tested_bytes, rep->installed_ram_bytes);
    uint32_t vcol = v == MEM_PASS ? 0x7CE38B : v == MEM_FAIL ? 0xFF6B6B : 0xFFD166;

    disp_clear(disp, 0x0B1219);
    disp_draw_text(disp, 32, 24, "DiagnosticsOS UEFI Memory Engine 2.0.0 - Summary", 0x58A6FF, 0x0B1219);

    char line[192];
    struct strbuf sb;

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "UEFI_MEMTEST Result: "); sb_puts(&sb, mem_verdict_name(v));
    sb_puts(&sb, " | Policy: "); sb_puts(&sb, mem_policy_name(rep->policy));
    disp_draw_text(disp, 32, 60, line, vcol, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Installed memory: "); sb_put_u64(&sb, rep->installed_ram_bytes / (1024u * 1024u));
    sb_puts(&sb, " MiB | Eligible memory: "); sb_put_u64(&sb, rep->initial_eligible_bytes / (1024u * 1024u));
    sb_puts(&sb, " MiB | Tested memory: "); sb_put_u64(&sb, rep->unique_tested_bytes / (1024u * 1024u));
    sb_puts(&sb, " MiB");
    disp_draw_text(disp, 32, 84, line, 0xE6EDF3, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Eligible coverage: "); sb_put_pct_x100(&sb, elig_x100);
    sb_puts(&sb, " | Installed coverage: "); sb_put_pct_x100(&sb, inst_x100);
    disp_draw_text(disp, 32, 108, line, 0xE6EDF3, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");

    if (rep->eligible_overflow) {
        sb_init(&sb, line, sizeof line);
        sb_puts(&sb, "Coverage warning: range table full; untested eligible bytes=");
        sb_put_u64(&sb, rep->overflow_bytes);
        disp_draw_text(disp, 32, 132, line, 0xFFD166, 0x0B1219);
        con_puts(st, line); con_puts(st, "\n");
    }

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Passes: "); sb_put_u64(&sb, rep->completed_passes);
    sb_putc(&sb, '/'); sb_put_u64(&sb, rep->planned_passes);
    sb_puts(&sb, " | Alloc fails: "); sb_put_u64(&sb, rep->alloc_failures);
    sb_puts(&sb, " | Interrupted: "); sb_puts(&sb, rep->interrupted ? "yes" : "no");
    sb_puts(&sb, " | Elapsed: "); sb_put_u64(&sb, rep->elapsed_ms); sb_puts(&sb, " ms");
    disp_draw_text(disp, 32, 156, line, 0x9FB3C8, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "Total errors: "); sb_put_u64(&sb, rep->total_errors);
    sb_puts(&sb, " (sampled="); sb_put_u64(&sb, rep->sample_count); sb_putc(&sb, ')');
    disp_draw_text(disp, 32, 180, line, rep->total_errors ? 0xFF6B6B : 0x7CE38B, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");

    if (rep->sample_count > 0) {
        const struct mem_error_sample *e = &rep->samples[0];
        sb_init(&sb, line, sizeof line);
        sb_puts(&sb, "First mismatch: addr=0x"); sb_put_hex64(&sb, e->phys_addr, 16);
        sb_puts(&sb, " mask=0x"); sb_put_hex64(&sb, e->xor_mask, 16);
        sb_puts(&sb, " pattern="); sb_puts(&sb, mem_pattern_name(e->pattern));
        disp_draw_text(disp, 32, 204, line, 0xFF6B6B, 0x0B1219);
        con_puts(st, line); con_puts(st, "\n");
    }

    sb_init(&sb, line, sizeof line);
    sb_puts(&sb, "UEFI_MEMTEST USB export: ");
    if (exported) {
        sb_puts(&sb, "VERIFIED ("); sb_puts(&sb, file); sb_puts(&sb, " + .json)");
    } else {
        sb_puts(&sb, "FAILED ("); sb_puts(&sb, export_err ? export_err : "unknown"); sb_putc(&sb, ')');
    }
    disp_draw_text(disp, 32, 232, line, exported ? 0x7CE38B : 0xFFD166, 0x0B1219);
    con_puts(st, line); con_puts(st, "\n");
}

static struct mem_engine_report g_report;

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_BOOT_SERVICES *bs = st->BootServices;
    bs->SetWatchdogTimer(300, 0x10000, 0, NULL);

    struct uefi_display disp;
    disp_init(&disp, st);
    start_session(st);

    uint32_t passes = 2;
    enum mem_error_policy policy = MEM_POLICY_FAIL_FAST;
    int choice = 0;

#ifdef UEFI_TEST_HARNESS
    char cfg[128];
    enum test_mode mode = MODE_MENU;
    bool auto_triggered = uefi_read_optional_cfg(image, st, cfg, sizeof cfg) &&
                          parse_cfg(cfg, &mode, &passes);
    if (auto_triggered) choice = 1;
    else choice = show_boot_menu(st, &disp);
#else
    choice = show_boot_menu(st, &disp);
#endif

    if (choice == 0) {
        con_puts(st, "Chainloading \\EFI\\DIAGOS\\LINUX.EFI...\n");
        EFI_STATUS rc = uefi_chainload_linux(image, st);
        con_puts(st, "ERROR: Failed to start \\EFI\\DIAGOS\\LINUX.EFI\n");
        return rc;
    }
    if (choice == 2) policy = MEM_POLICY_COLLECT_EVIDENCE;

    disp_clear(&disp, 0x0B1219);
    disp_draw_text(&disp, 32, 24, "DiagnosticsOS UEFI Memory Engine 2.0.0 - Running", 0x58A6FF, 0x0B1219);
    con_puts(st, "UEFI_MEMTEST Starting pre-OS physical memory test...\n");

    mem_report_init(&g_report);
    enum mem_verdict verdict = MEM_INCOMPLETE;
    if (collect_memory_map(image, st, &g_report)) {
        struct uefi_run_ctx rctx = {
            .st = st,
            .disp = &disp,
            .tsc_per_ms = calibrate_tsc_per_ms(bs),
            .last_wd_ms = 0
#ifdef UEFI_TEST_HARNESS
            , .mode = mode
#endif
        };
        rctx.last_wd_ms = uefi_now_ms(&rctx);

        struct mem_ops ops = {
            .ctx = &rctx,
            .claim_range = uefi_claim_range,
            .release_range = uefi_release_range,
            .now_ms = uefi_now_ms,
            .poll_cancel = uefi_poll_cancel,
            .on_progress = uefi_on_progress,
#ifdef UEFI_TEST_HARNESS
            .before_verify = (mode == MODE_INJECT_HIGH) ? uefi_before_verify : NULL
#else
            .before_verify = NULL
#endif
        };

        con_puts(st, mem_clflush_supported() ? "Cache mode: CLFLUSH\n" :
                 "Cache mode: fence only (CLFLUSH unavailable)\n");
        struct mem_run_config cfg_run = {
            .passes = passes,
            .policy = policy,
            .error_limit = MEM_MAX_ERRORS,
            .flush_cache = true
        };
        verdict = mem_engine_run(&g_report, &ops, &cfg_run);
    } else {
        con_puts(st, "UEFI_MEMTEST Error: GetMemoryMap failed\n");
    }

    struct strbuf state;
    sb_init(&state, session.verdict, sizeof session.verdict);
    sb_puts(&state, mem_verdict_name(verdict));
    session.tested = g_report.unique_tested_bytes;
    session.eligible = g_report.initial_eligible_bytes;
    session.errors = g_report.total_errors;
    session.passes = g_report.completed_passes;
    char written[48] = "";
    const char *export_err = NULL;
    bool exported = uefi_export_memtest(st, &g_report, written, sizeof written, &export_err);
#ifdef UEFI_TEST_HARNESS
    if (mode == MODE_BAD_CRC) session.crc ^= 1;
#endif
    print_summary(st, &disp, &g_report, exported, written, export_err);

    if (verdict == MEM_PASS && exported) {
        con_puts(st, "UEFI_MEMTEST Clean pass verified; chainloading Linux...\n");
        EFI_STATUS rc = uefi_chainload_linux(image, st);
        con_puts(st, "ERROR: Failed to start Linux after memory PASS\n");
        return rc;
    }

    disp_draw_text(&disp, 32, 268,
                   "Linux NOT started automatically. [L] Boot Linux  [R] Reboot  [P] Power Off",
                   0xFFD166, 0x0B1219);
    con_puts(st, "UEFI_MEMTEST HALT: operator decision required (Linux not started)\n");
    for (;;) {
        bs->SetWatchdogTimer(300, 0x10000, 0, NULL);
        if (st->ConIn) {
            EFI_INPUT_KEY key;
            if (!EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
                if (key.UnicodeChar == 'l' || key.UnicodeChar == 'L')
                    return uefi_chainload_linux(image, st);
                if (key.UnicodeChar == 'r' || key.UnicodeChar == 'R')
                    st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
                if (key.UnicodeChar == 'p' || key.UnicodeChar == 'P')
                    st->RuntimeServices->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
            }
        }
        bs->Stall(100000);
    }
}
