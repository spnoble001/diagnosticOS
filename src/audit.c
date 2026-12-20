#include "audit.h"
#include "output.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define EFI_GLOBAL_GUID "8be4df61-93ca-11d2-aa0d-00e098032b8c"

bool efivar_parse_bool(const uint8_t *buf, size_t len, bool *out)
{
    if (!buf || !out || len < 5) return false;
    *out = buf[4] != 0;
    return true;
}

static bool read_file_line(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static bool is_placeholder(const char *s)
{
    static const char *const ignored[] = {
        "", "None", "N/A", "No Asset Tag", "No Asset Information",
        "To Be Filled By O.E.M.", "Default string", "Not Specified"
    };
    for (size_t i = 0; i < sizeof ignored / sizeof ignored[0]; ++i) {
        if (!strcasecmp(s, ignored[i])) return true;
    }
    return false;
}

static bool audit_identity(void)
{
    bool review = false;
    char val[256];
    if (read_file_line("/sys/class/dmi/id/product_name", val, sizeof val) && *val)
        report("Model: %s\n", val);
    else
        report("Model: N/A\n");

    if (read_file_line("/sys/class/dmi/id/product_serial", val, sizeof val) && *val)
        report("Serial: %s\n", val);
    else
        report("Serial: N/A\n");

    if (read_file_line("/sys/class/dmi/id/product_uuid", val, sizeof val) && *val)
        report("UUID: %s\n", val);
    else
        report("UUID: N/A\n");

    if (read_file_line("/sys/class/dmi/id/chassis_asset_tag", val, sizeof val) && *val) {
        if (is_placeholder(val)) {
            report("Asset tag: %s\n", val);
        } else {
            report("Asset tag: %s (review recommended; does not establish ownership)\n", val);
            review = true;
        }
    } else {
        report("Asset tag: N/A\n");
    }
    return review;
}

static bool read_efivar_bool(const char *name, bool *out)
{
    char path[160];
    if (snprintf(path, sizeof path, "/sys/firmware/efi/efivars/%s-%s",
                 name, EFI_GLOBAL_GUID) >= (int)sizeof path)
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t buf[16];
    ssize_t n = read(fd, buf, sizeof buf);
    close(fd);
    if (n < 5) return false;
    return efivar_parse_bool(buf, (size_t)n, out);
}

static void audit_uefi(void)
{
    if (access("/sys/firmware/efi", F_OK) != 0) {
        report("Boot mode: non-UEFI | Secure Boot: N/A\n");
        return;
    }
    bool sb = false, setup = false;
    bool has_sb = read_efivar_bool("SecureBoot", &sb);
    bool has_setup = read_efivar_bool("SetupMode", &setup);
    if (has_sb) {
        report("Boot mode: UEFI | Secure Boot: %s%s | Setup Mode: %s\n",
               sb ? "enabled" : "disabled",
               sb ? "" : " (expected for unsigned DiagnosticsOS)",
               has_setup ? (setup ? "yes" : "no") : "N/A");
    } else {
        report("Boot mode: UEFI | Secure Boot: N/A (efivarfs unavailable)\n");
    }
}

static void audit_tpm(void)
{
    if (access("/sys/class/tpm", F_OK) != 0) {
        report("TPM: N/A (interface unavailable)\n");
        return;
    }
    if (access("/sys/class/tpm/tpm0", F_OK) != 0) {
        report("TPM: absent (no /sys/class/tpm/tpm0)\n");
        return;
    }
    char major[32];
    if (read_file_line("/sys/class/tpm/tpm0/tpm_version_major", major, sizeof major) && *major) {
        if (!strcmp(major, "2"))
            report("TPM: present | version=2.0\n");
        else if (!strcmp(major, "1"))
            report("TPM: present | version=1.2\n");
        else
            report("TPM: present | version=%s\n", major);
    } else {
        report("TPM: present | version=unknown\n");
    }
}

static bool audit_acpi(void)
{
    if (access("/sys/firmware/acpi/tables", F_OK) != 0) {
        report("ACPI tables: N/A (interface unavailable)\n");
        return false;
    }
    bool has_msdm = access("/sys/firmware/acpi/tables/MSDM", F_OK) == 0;
    bool has_wpbt = access("/sys/firmware/acpi/tables/WPBT", F_OK) == 0;
    report("ACPI MSDM: %s\n",
           has_msdm ? "present (OEM key table; does not confirm activation)" : "absent");
    report("ACPI WPBT: %s\n",
           has_wpbt ? "present (review recommended; does not confirm active enrollment)" : "absent");
    return has_wpbt;
}

static bool dir_has_entries(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return false;
    bool found = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] != '.') {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void audit_provisioning(void)
{
    if (dir_has_entries("/sys/class/firmware-attributes"))
        report("BIOS password: interface present (manual review)\n");
    else
        report("BIOS password: N/A (no firmware-attributes interface)\n");

    if (access("/sys/class/mei/mei0", F_OK) == 0)
        report("Intel AMT: MEI present (provisioning unverified)\n");
    else
        report("Intel AMT: N/A (no MEI interface)\n");

    report("Autopilot / MDM: unverified offline\n");
}

void audit_run(struct assessment *a)
{
    report("--- Configuration and reuse audit ---\n");
    bool review = audit_identity();
    smbios_report();
    audit_uefi();
    audit_tpm();
    if (audit_acpi()) review = true;
    audit_provisioning();
    enum status pcie = UNAVAILABLE;
    if (a && a->bus.discovered) {
        pcie = a->pcie;
    } else if (a) {
        bus_discover(&a->bus, &a->events);
        pcie = bus_finalize(&a->bus, &a->events);
    } else {
        pcie = pcie_audit();
    }
    enum status bat = power_and_upgrade_report();
    if (a) {
        a->corporate = review ? WARN : PASS;
        if (!a->bus.discovered || a->pcie == UNAVAILABLE) a->pcie = pcie;
        a->battery = bat;
    }
}
