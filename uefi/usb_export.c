#include "efi.h"
#include "../src/memcore.h"

/* Mixed-endian GPT GUID for d1a60500-0000-4000-8000-000000000001 (DIAGREP). */
static const uint8_t kDiagReportsGuid[16] = {
    0x00, 0x05, 0xa6, 0xd1, 0x00, 0x00, 0x00, 0x40,
    0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};

static uint16_t dp_node_len(const EFI_DEVICE_PATH_PROTOCOL *node)
{
    return (uint16_t)node->Length[0] | ((uint16_t)node->Length[1] << 8);
}

static bool usb_path_matches(const EFI_DEVICE_PATH_PROTOCOL *dp, bool require_reports)
{
    if (!dp) return false;
    bool has_usb = false;
    bool has_guid = false;
    const uint8_t *p = (const uint8_t *)dp;
    for (unsigned guard = 0; guard < 64; ++guard) {
        const EFI_DEVICE_PATH_PROTOCOL *node = (const EFI_DEVICE_PATH_PROTOCOL *)p;
        uint16_t len = dp_node_len(node);
        if (len < 4) break;
        if (node->Type == 0x7F && node->SubType == 0xFF) break;
        /* Messaging USB (0x03/0x05) or USB WWID (0x03/0x0F). */
        if (node->Type == 0x03 && (node->SubType == 0x05 || node->SubType == 0x0F))
            has_usb = true;
        /* Media Hard Drive (0x04/0x01), GPT (fmt=0x02), GUID signature (sig=0x02). */
        if (node->Type == 0x04 && node->SubType == 0x01 && len >= 42 &&
            p[40] == 0x02 && p[41] == 0x02 &&
            memcmp(p + 24, kDiagReportsGuid, 16) == 0)
            has_guid = true;
        p += len;
    }
    return has_usb && (!require_reports || has_guid);
}

static void ascii_to_utf16(const char *src, CHAR16 *dst, size_t cap)
{
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = (CHAR16)(unsigned char)src[i];
        ++i;
    }
    dst[i] = 0;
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

static void format_memtest_txt(const struct mem_engine_report *rep, struct strbuf *sb)
{
    enum mem_verdict v = mem_compute_verdict(rep);
    uint64_t elig_pct = mem_pct_x100(rep->unique_tested_bytes, rep->initial_eligible_bytes);
    uint64_t inst_pct = mem_pct_x100(rep->unique_tested_bytes, rep->installed_ram_bytes);

    sb_puts(sb, "DiagnosticsOS UEFI Memory Engine 2.0.0\n");
    sb_puts(sb, "Session: "); sb_puts(sb, session.id); sb_putc(sb, '\n');
    sb_puts(sb, "Result: "); sb_puts(sb, mem_verdict_name(v)); sb_putc(sb, '\n');
    sb_puts(sb, mem_clflush_supported() ? "Cache mode: CLFLUSH\n" :
            "Cache mode: fence only (CLFLUSH unavailable)\n");
    sb_puts(sb, "Policy: "); sb_puts(sb, mem_policy_name(rep->policy)); sb_putc(sb, '\n');
    sb_puts(sb, "Installed memory bytes: "); sb_put_u64(sb, rep->installed_ram_bytes); sb_putc(sb, '\n');
    sb_puts(sb, "Eligible memory bytes: "); sb_put_u64(sb, rep->initial_eligible_bytes); sb_putc(sb, '\n');
    sb_puts(sb, "Tested memory bytes (unique): "); sb_put_u64(sb, rep->unique_tested_bytes); sb_putc(sb, '\n');
    sb_puts(sb, "Eligible coverage: "); sb_put_pct_x100(sb, elig_pct); sb_putc(sb, '\n');
    sb_puts(sb, "Installed coverage: "); sb_put_pct_x100(sb, inst_pct); sb_putc(sb, '\n');
    if (rep->eligible_overflow) {
        sb_puts(sb, "Range table overflow bytes: "); sb_put_u64(sb, rep->overflow_bytes); sb_putc(sb, '\n');
    }
    sb_puts(sb, "Passes: "); sb_put_u64(sb, rep->completed_passes);
    sb_putc(sb, '/'); sb_put_u64(sb, rep->planned_passes); sb_putc(sb, '\n');
    sb_puts(sb, "Elapsed ms: "); sb_put_u64(sb, rep->elapsed_ms); sb_putc(sb, '\n');
    sb_puts(sb, "Allocation failures: "); sb_put_u64(sb, rep->alloc_failures); sb_putc(sb, '\n');
    sb_puts(sb, "Interrupted: "); sb_puts(sb, rep->interrupted ? "yes\n" : "no\n");
    sb_puts(sb, "Total errors: "); sb_put_u64(sb, rep->total_errors);
    sb_puts(sb, " (sampled="); sb_put_u64(sb, rep->sample_count); sb_puts(sb, ")\n");

    sb_puts(sb, "--- Eligible ranges ---\n");
    for (size_t i = 0; i < rep->eligible_count; ++i) {
        const struct mem_range *r = &rep->eligible[i];
        sb_puts(sb, "  0x"); sb_put_hex64(sb, r->base, 16);
        sb_puts(sb, "-0x"); sb_put_hex64(sb, r->base + r->bytes - 1u, 16);
        sb_puts(sb, " bytes="); sb_put_u64(sb, r->bytes);
        sb_puts(sb, " passes="); sb_put_u64(sb, r->passes_completed);
        sb_putc(sb, '\n');
    }
    sb_puts(sb, "--- Excluded ranges ---\n");
    for (size_t i = 0; i < rep->excluded_count; ++i) {
        const struct mem_excluded *x = &rep->excluded[i];
        sb_puts(sb, "  0x"); sb_put_hex64(sb, x->base, 16);
        sb_puts(sb, "-0x"); sb_put_hex64(sb, x->base + x->bytes - 1u, 16);
        sb_puts(sb, " type="); sb_put_u64(sb, x->region_type);
        sb_puts(sb, " reason="); sb_puts(sb, x->reason);
        sb_putc(sb, '\n');
    }
    if (rep->sample_count > 0) {
        sb_puts(sb, "--- Error samples ---\n");
        for (size_t i = 0; i < rep->sample_count; ++i) {
            const struct mem_error_sample *e = &rep->samples[i];
            sb_puts(sb, "  addr=0x"); sb_put_hex64(sb, e->phys_addr, 16);
            sb_puts(sb, " expected=0x"); sb_put_hex64(sb, e->expected, 16);
            sb_puts(sb, " actual=0x"); sb_put_hex64(sb, e->actual, 16);
            sb_puts(sb, " mask=0x"); sb_put_hex64(sb, e->xor_mask, 16);
            sb_puts(sb, " pattern="); sb_puts(sb, mem_pattern_name(e->pattern));
            sb_puts(sb, " seed=0x"); sb_put_hex64(sb, e->seed, 16);
            sb_puts(sb, " pass="); sb_put_u64(sb, e->pass);
            sb_puts(sb, " elapsed_ms="); sb_put_u64(sb, e->elapsed_ms);
            sb_putc(sb, '\n');
        }
    }
}

static void format_memtest_json(const struct mem_engine_report *rep, struct strbuf *sb)
{
    enum mem_verdict v = mem_compute_verdict(rep);
    uint64_t elig_pct = mem_pct_x100(rep->unique_tested_bytes, rep->initial_eligible_bytes);
    uint64_t inst_pct = mem_pct_x100(rep->unique_tested_bytes, rep->installed_ram_bytes);

    sb_puts(sb, SESSION_JSON_START);
    sb_puts(sb, session.id);
    sb_puts(sb, SESSION_VERDICT);
    sb_puts(sb, mem_verdict_name(v)); sb_puts(sb, "\",\n");
    sb_puts(sb, "  \"policy\": \""); sb_puts(sb, mem_policy_name(rep->policy)); sb_puts(sb, "\",\n");
    sb_puts(sb, "  \"clflush_supported\": ");
    sb_puts(sb, mem_clflush_supported() ? "true,\n" : "false,\n");
    sb_puts(sb, "  \"installed_ram_bytes\": "); sb_put_u64(sb, rep->installed_ram_bytes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"initial_eligible_bytes\": "); sb_put_u64(sb, rep->initial_eligible_bytes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"planned_bytes\": "); sb_put_u64(sb, rep->planned_bytes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"unique_tested_bytes\": "); sb_put_u64(sb, rep->unique_tested_bytes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"eligible_coverage_x100\": "); sb_put_u64(sb, elig_pct); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"installed_coverage_x100\": "); sb_put_u64(sb, inst_pct); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"eligible_overflow\": "); sb_puts(sb, rep->eligible_overflow ? "true" : "false"); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"overflow_bytes\": "); sb_put_u64(sb, rep->overflow_bytes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"planned_passes\": "); sb_put_u64(sb, rep->planned_passes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"completed_passes\": "); sb_put_u64(sb, rep->completed_passes); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"elapsed_ms\": "); sb_put_u64(sb, rep->elapsed_ms); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"alloc_failures\": "); sb_put_u64(sb, rep->alloc_failures); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"interrupted\": "); sb_puts(sb, rep->interrupted ? "true" : "false"); sb_puts(sb, ",\n");
    sb_puts(sb, "  \"total_errors\": "); sb_put_u64(sb, rep->total_errors); sb_puts(sb, ",\n");

    sb_puts(sb, "  \"eligible_ranges\": [\n");
    for (size_t i = 0; i < rep->eligible_count; ++i) {
        const struct mem_range *r = &rep->eligible[i];
        sb_puts(sb, "    {\"base\": \"0x"); sb_put_hex64(sb, r->base, 16);
        sb_puts(sb, "\", \"bytes\": "); sb_put_u64(sb, r->bytes);
        sb_puts(sb, ", \"passes\": "); sb_put_u64(sb, r->passes_completed);
        sb_puts(sb, (i + 1 < rep->eligible_count) ? "},\n" : "}\n");
    }
    sb_puts(sb, "  ],\n");

    sb_puts(sb, "  \"excluded_ranges\": [\n");
    for (size_t i = 0; i < rep->excluded_count; ++i) {
        const struct mem_excluded *x = &rep->excluded[i];
        sb_puts(sb, "    {\"base\": \"0x"); sb_put_hex64(sb, x->base, 16);
        sb_puts(sb, "\", \"bytes\": "); sb_put_u64(sb, x->bytes);
        sb_puts(sb, ", \"type\": "); sb_put_u64(sb, x->region_type);
        sb_puts(sb, ", \"reason\": \""); sb_put_json_escaped(sb, x->reason);
        sb_puts(sb, (i + 1 < rep->excluded_count) ? "\"},\n" : "\"}\n");
    }
    sb_puts(sb, "  ],\n");

    sb_puts(sb, "  \"error_samples\": [\n");
    for (size_t i = 0; i < rep->sample_count; ++i) {
        const struct mem_error_sample *e = &rep->samples[i];
        sb_puts(sb, "    {\"phys_addr\": \"0x"); sb_put_hex64(sb, e->phys_addr, 16);
        sb_puts(sb, "\", \"expected\": \"0x"); sb_put_hex64(sb, e->expected, 16);
        sb_puts(sb, "\", \"actual\": \"0x"); sb_put_hex64(sb, e->actual, 16);
        sb_puts(sb, "\", \"xor_mask\": \"0x"); sb_put_hex64(sb, e->xor_mask, 16);
        sb_puts(sb, "\", \"pattern\": \""); sb_puts(sb, mem_pattern_name(e->pattern));
        sb_puts(sb, "\", \"seed\": \"0x"); sb_put_hex64(sb, e->seed, 16);
        sb_puts(sb, "\", \"pass\": "); sb_put_u64(sb, e->pass);
        sb_puts(sb, ", \"elapsed_ms\": "); sb_put_u64(sb, e->elapsed_ms);
        sb_puts(sb, (i + 1 < rep->sample_count) ? "},\n" : "}\n");
    }
    sb_puts(sb, "  ]\n");
    sb_puts(sb, "}\n");
}

static bool write_and_verify_efi_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *dir,
                                      const CHAR16 *name, const char *data, size_t len)
{
    EFI_FILE_PROTOCOL *f = NULL;
    if (EFI_ERROR(dir->Open(dir, &f, name,
                            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0)))
        return false;
    uint64_t to_write = len;
    EFI_STATUS wr = f->Write(f, &to_write, data);
    EFI_STATUS fl = f->Flush(f);
    f->Close(f);
    if (EFI_ERROR(wr) || EFI_ERROR(fl) || to_write != len) return false;

    /* Read back len + 1 bytes to verify exact length and byte-for-byte content. */
    if (EFI_ERROR(dir->Open(dir, &f, name, EFI_FILE_MODE_READ, 0))) return false;
    void *verify = NULL;
    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, len + 1u, &verify))) {
        f->Close(f);
        return false;
    }
    uint64_t rd_len = len + 1u;
    EFI_STATUS rd = f->Read(f, &rd_len, verify);
    f->Close(f);
    bool ok = !EFI_ERROR(rd) && rd_len == len && memcmp(verify, data, len) == 0;
    bs->FreePool(verify);
    return ok;
}

static void delete_efi_file(EFI_FILE_PROTOCOL *dir, const CHAR16 *name)
{
    EFI_FILE_PROTOCOL *f = NULL;
    if (!EFI_ERROR(dir->Open(dir, &f, name, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)))
        f->Delete(f);
}

static bool efi_file_exists(EFI_FILE_PROTOCOL *dir, const CHAR16 *name)
{
    EFI_FILE_PROTOCOL *f = NULL;
    if (EFI_ERROR(dir->Open(dir, &f, name, EFI_FILE_MODE_READ, 0))) return false;
    f->Close(f);
    return true;
}

#ifdef UEFI_TEST_HARNESS
bool uefi_read_optional_cfg(EFI_HANDLE image, EFI_SYSTEM_TABLE *st, char *buf, size_t cap)
{
    if (!st || !st->BootServices || !buf || cap < 2) return false;
    EFI_BOOT_SERVICES *bs = st->BootServices;
    void *li_iface = NULL;
    if (EFI_ERROR(bs->HandleProtocol(image, &gEfiLoadedImageProtocolGuid, &li_iface)))
        return false;
    EFI_LOADED_IMAGE_PROTOCOL *li = li_iface;
    void *fs_iface = NULL;
    if (EFI_ERROR(bs->HandleProtocol(li->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, &fs_iface)))
        return false;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = fs_iface;
    EFI_FILE_PROTOCOL *root = NULL;
    if (EFI_ERROR(fs->OpenVolume(fs, &root))) return false;
    EFI_FILE_PROTOCOL *f = NULL;
    static const CHAR16 kCfgPath[] = u"\\EFI\\DIAGOS\\MEMTEST.CFG";
    if (EFI_ERROR(root->Open(root, &f, kCfgPath, EFI_FILE_MODE_READ, 0))) {
        root->Close(root);
        return false;
    }
    uint64_t n = cap - 1u;
    EFI_STATUS rd = f->Read(f, &n, buf);
    f->Close(f);
    root->Close(root);
    if (EFI_ERROR(rd)) return false;
    buf[n] = 0;
    return true;
}
#endif

/* Boot firmware may have connected only the boot disk. Bind USB drivers
 * recursively before counting partitions, including those without a FAT driver. */
static bool connect_usb_devices(EFI_BOOT_SERVICES *bs)
{
    EFI_HANDLE *list = NULL;
    uint64_t n = 0;
    if (EFI_ERROR(bs->LocateHandleBuffer(ByProtocol, &gEfiDevicePathProtocolGuid,
                                         NULL, &n, &list))) return false;
    for (uint64_t i = 0; i < n; ++i) {
        void *path = NULL;
        if (!EFI_ERROR(bs->HandleProtocol(list[i], &gEfiDevicePathProtocolGuid, &path)) &&
            usb_path_matches(path, false))
            bs->ConnectController(list[i], NULL, NULL, true);
    }
    bs->FreePool(list);
    return true;
}

bool uefi_export_memtest(EFI_SYSTEM_TABLE *st, const struct mem_engine_report *rep,
                         char *written_name, size_t name_cap, const char **err_reason)
{
    if (err_reason) *err_reason = "unknown";
    if (!st || !st->BootServices || !rep) return false;
    EFI_BOOT_SERVICES *bs = st->BootServices;

    uint64_t count = 0;
    EFI_HANDLE *handles = NULL;
    if (!connect_usb_devices(bs) ||
        EFI_ERROR(bs->LocateHandleBuffer(ByProtocol, &gEfiDevicePathProtocolGuid,
                                         NULL, &count, &handles))) {
        if (err_reason) *err_reason = "device_path_enumeration_failed";
        return false;
    }

    /* Scan ALL handles and refuse export if more than one DiagnosticsOS USB is present. */
    EFI_HANDLE target = NULL;
    unsigned matches = 0;
    for (uint64_t i = 0; i < count; ++i) {
        void *dp_iface = NULL;
        if (EFI_ERROR(bs->HandleProtocol(handles[i], &gEfiDevicePathProtocolGuid, &dp_iface)))
            continue;
        if (usb_path_matches(dp_iface, true)) {
            target = handles[i];
            ++matches;
        }
    }
    bs->FreePool(handles);
    if (matches == 0) {
        if (err_reason) *err_reason = "no_designated_usb_found";
        return false;
    }
    if (matches > 1) {
        if (err_reason) *err_reason = "duplicate_diagnostics_usb_detected";
        return false;
    }

    void *fs_iface = NULL;
    if (EFI_ERROR(bs->HandleProtocol(target, &gEfiSimpleFileSystemProtocolGuid, &fs_iface))) {
        if (err_reason) *err_reason = "sfs_protocol_error";
        return false;
    }
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = fs_iface;
    EFI_FILE_PROTOCOL *root = NULL;
    if (EFI_ERROR(fs->OpenVolume(fs, &root))) {
        if (err_reason) *err_reason = "open_volume_failed";
        return false;
    }

    EFI_FILE_PROTOCOL *dir = NULL;
    static const CHAR16 kReportsDir[] = u"reports";
    if (EFI_ERROR(root->Open(root, &dir, kReportsDir,
                             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                             EFI_FILE_DIRECTORY))) {
        root->Close(root);
        if (err_reason) *err_reason = "reports_dir_readonly_or_unavailable";
        return false;
    }

    size_t buf_cap = SESSION_MAX_JSON;
    void *txt_mem = NULL, *json_mem = NULL;
    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, buf_cap, &txt_mem)) ||
        EFI_ERROR(bs->AllocatePool(EfiLoaderData, buf_cap, &json_mem))) {
        if (txt_mem) bs->FreePool(txt_mem);
        if (json_mem) bs->FreePool(json_mem);
        dir->Close(dir);
        root->Close(root);
        if (err_reason) *err_reason = "pool_allocation_failed";
        return false;
    }

    struct strbuf sb_txt, sb_json;
    sb_init(&sb_txt, txt_mem, buf_cap);
    sb_init(&sb_json, json_mem, buf_cap);
    format_memtest_txt(rep, &sb_txt);
    format_memtest_json(rep, &sb_json);

    bool ok = false;
    if (sb_txt.overflow || sb_json.overflow) {
        if (err_reason) *err_reason = "report_buffer_overflow";
    } else {
        bool found_slot = false;
        for (unsigned seq = 1; seq <= 999; ++seq) {
            char a_txt[32], a_json[32];
            struct strbuf n1, n2;
            sb_init(&n1, a_txt, sizeof a_txt);
            sb_puts(&n1, "memtest-");
            sb_putc(&n1, (char)('0' + (seq / 100u) % 10u));
            sb_putc(&n1, (char)('0' + (seq / 10u) % 10u));
            sb_putc(&n1, (char)('0' + seq % 10u));
            sb_puts(&n1, ".txt");

            sb_init(&n2, a_json, sizeof a_json);
            sb_puts(&n2, "memtest-");
            sb_putc(&n2, (char)('0' + (seq / 100u) % 10u));
            sb_putc(&n2, (char)('0' + (seq / 10u) % 10u));
            sb_putc(&n2, (char)('0' + seq % 10u));
            sb_puts(&n2, ".json");

            CHAR16 w_txt[32], w_json[32];
            ascii_to_utf16(a_txt, w_txt, 32);
            ascii_to_utf16(a_json, w_json, 32);
            if (efi_file_exists(dir, w_txt) || efi_file_exists(dir, w_json))
                continue;

            found_slot = true;
            bool txt_ok = write_and_verify_efi_file(bs, dir, w_txt, sb_txt.buf, sb_txt.len);
            bool json_ok = txt_ok && write_and_verify_efi_file(bs, dir, w_json, sb_json.buf, sb_json.len);
            if (txt_ok && !json_ok) delete_efi_file(dir, w_txt);
            ok = txt_ok && json_ok;
            if (!ok && err_reason) *err_reason = "write_or_verify_failed";
            if (ok) {
                session.slot = seq;
                session.crc = session_crc(sb_json.buf, sb_json.len);
            }
            if (ok && written_name && name_cap) {
                struct strbuf out;
                sb_init(&out, written_name, name_cap);
                sb_puts(&out, a_txt);
            }
            break;
        }
        if (!found_slot && err_reason) *err_reason = "report_slots_full";
    }

    dir->Flush(dir);
    dir->Close(dir);
    root->Close(root);
    bs->FreePool(txt_mem);
    bs->FreePool(json_mem);
    return ok;
}

EFI_STATUS uefi_chainload_linux(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_BOOT_SERVICES *bs = st->BootServices;
    void *li_iface = NULL;
    EFI_STATUS rc = bs->HandleProtocol(image, &gEfiLoadedImageProtocolGuid, &li_iface);
    if (EFI_ERROR(rc)) return rc;
    EFI_LOADED_IMAGE_PROTOCOL *li = li_iface;

    void *dp_iface = NULL;
    rc = bs->HandleProtocol(li->DeviceHandle, &gEfiDevicePathProtocolGuid, &dp_iface);
    if (EFI_ERROR(rc)) return rc;

    const uint8_t *dev_dp = dp_iface;
    size_t dev_len = 0;
    for (unsigned guard = 0; guard < 64; ++guard) {
        const EFI_DEVICE_PATH_PROTOCOL *node = (const EFI_DEVICE_PATH_PROTOCOL *)(dev_dp + dev_len);
        uint16_t nlen = dp_node_len(node);
        if (nlen < 4) return EFI_NOT_FOUND;
        if (node->Type == 0x7F && node->SubType == 0xFF) break;
        dev_len += nlen;
    }

    static const CHAR16 kLinuxPath[] = u"\\EFI\\DIAGOS\\LINUX.EFI";
    size_t path_bytes = sizeof kLinuxPath;
    uint16_t fp_len = (uint16_t)(4u + path_bytes);
    size_t total_len = dev_len + fp_len + 4u;

    void *buf = NULL;
    rc = bs->AllocatePool(EfiLoaderData, total_len, &buf);
    if (EFI_ERROR(rc)) return rc;

    uint8_t *out = buf;
    memcpy(out, dev_dp, dev_len);
    out[dev_len + 0] = 0x04;
    out[dev_len + 1] = 0x04;
    out[dev_len + 2] = (uint8_t)(fp_len & 0xFFu);
    out[dev_len + 3] = (uint8_t)((fp_len >> 8) & 0xFFu);
    memcpy(out + dev_len + 4, kLinuxPath, path_bytes);
    size_t end_off = dev_len + fp_len;
    out[end_off + 0] = 0x7F;
    out[end_off + 1] = 0xFF;
    out[end_off + 2] = 0x04;
    out[end_off + 3] = 0x00;

    EFI_HANDLE child = NULL;
    rc = bs->LoadImage(false, image, (EFI_DEVICE_PATH_PROTOCOL *)buf, NULL, 0, &child);
    bs->FreePool(buf);
    if (EFI_ERROR(rc)) return rc;

    void *loaded = NULL;
    rc = bs->HandleProtocol(child, &gEfiLoadedImageProtocolGuid, &loaded);
    if (EFI_ERROR(rc)) {
        bs->UnloadImage(child);
        return rc;
    }
    char args[192];
    CHAR16 options[192];
    struct strbuf b;
    sb_init(&b, args, sizeof args);
    sb_puts(&b, SESSION_ARG);
    sb_puts(&b, session.id);
    sb_putc(&b, ':'); sb_puts(&b, session.verdict);
    sb_putc(&b, ':'); sb_put_u64(&b, session.slot);
    sb_putc(&b, ':'); sb_put_hex64(&b, session.crc, 8);
    sb_putc(&b, ':'); sb_put_u64(&b, session.tested);
    sb_putc(&b, ':'); sb_put_u64(&b, session.eligible);
    sb_putc(&b, ':'); sb_put_u64(&b, session.errors);
    sb_putc(&b, ':'); sb_put_u64(&b, session.passes);
    if (b.overflow) {
        bs->UnloadImage(child);
        return EFI_BUFFER_TOO_SMALL;
    }
    ascii_to_utf16(args, options, sizeof options / sizeof options[0]);
    EFI_LOADED_IMAGE_PROTOCOL *linux_image = loaded;
    linux_image->LoadOptions = options;
    linux_image->LoadOptionsSize = (uint32_t)((b.len + 1) * sizeof(CHAR16));

    bs->SetWatchdogTimer(300, 0x10000, 0, NULL);
    rc = bs->StartImage(child, NULL, NULL);
    bs->UnloadImage(child);
    return rc;
}
