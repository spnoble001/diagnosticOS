/* QEMU-only initramfs for Peripheral, Network & External Firmware Engine validation. */
#include "engine.h"
#include "export.h"
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_file(const char *path, const char *val)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(val, f);
    fclose(f);
}

static void mklink(const char *target, const char *linkpath)
{
    if (symlink(target, linkpath) != 0)
        (void)0;
}

static void mkpath(const char *p)
{
    char buf[256];
    snprintf(buf, sizeof buf, "%.255s", p);
    for (char *s = buf + 1; *s; ++s) {
        if (*s == '/') {
            *s = 0;
            mkdir(buf, 0755);
            *s = '/';
        }
    }
    mkdir(buf, 0755);
}

static void emit(const struct assessment *a)
{
    static char buf[PERIPH_JSON_SIZE + DECISION_JSON_SIZE + CORR_JSON_SIZE + PCIE_JSON_SIZE + EVENT_JSON_SIZE + 8192];
    if (format_assessment_json(a, DIAG_VERSION, "fixture", "Lab", "Test", "Board", "1.0", "SN1", "CPU", buf, sizeof buf))
        printf("BEGIN-PERIPH\n%sEND-PERIPH\n", buf);
}

int main(void)
{
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Scenario 0: Unstaged Wi-Fi firmware + NVIDIA dGPU (no KMS) + USB cam/BT -> REUSE_READY */
    mkpath("/tmp/s0/bus/pci/devices/0000:01:00.0");
    write_file("/tmp/s0/bus/pci/devices/0000:01:00.0/class", "0x030200\n");
    write_file("/tmp/s0/bus/pci/devices/0000:01:00.0/vendor", "0x10de\n");
    write_file("/tmp/s0/bus/pci/devices/0000:01:00.0/device", "0x25a0\n");
    write_file("/tmp/s0/bus/pci/devices/0000:01:00.0/power_state", "D3cold\n");

    mkpath("/tmp/s0/bus/pci/devices/0000:02:00.0");
    write_file("/tmp/s0/bus/pci/devices/0000:02:00.0/class", "0x028000\n");
    write_file("/tmp/s0/bus/pci/devices/0000:02:00.0/vendor", "0x8086\n");
    write_file("/tmp/s0/bus/pci/devices/0000:02:00.0/device", "0x2725\n");
    mklink("/sys/bus/pci/drivers/iwlwifi", "/tmp/s0/bus/pci/devices/0000:02:00.0/driver");

    mkpath("/tmp/s0/bus/usb/devices/1-2/1-2:1.0");
    write_file("/tmp/s0/bus/usb/devices/1-2/idVendor", "04f2");
    write_file("/tmp/s0/bus/usb/devices/1-2/idProduct", "b711");
    write_file("/tmp/s0/bus/usb/devices/1-2/bDeviceClass", "ef");
    write_file("/tmp/s0/bus/usb/devices/1-2/product", "Integrated Camera");
    write_file("/tmp/s0/bus/usb/devices/1-2/speed", "480");
    write_file("/tmp/s0/bus/usb/devices/1-2/1-2:1.0/bInterfaceClass", "0e");

    mkpath("/tmp/s0/bus/usb/devices/1-3");
    write_file("/tmp/s0/bus/usb/devices/1-3/idVendor", "8087");
    write_file("/tmp/s0/bus/usb/devices/1-3/idProduct", "0032");
    write_file("/tmp/s0/bus/usb/devices/1-3/bDeviceClass", "e0");
    write_file("/tmp/s0/bus/usb/devices/1-3/product", "AX210 Bluetooth");
    write_file("/tmp/s0/bus/usb/devices/1-3/speed", "12");

    struct assessment a;
    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
    periph_scan_sysfs(&a.periph, &a.events, "/tmp/s0");
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 1: Staged firmware + Intel Wi-Fi ready + Realtek Ethernet link up -> PASS */
    mkpath("/tmp/s1/bus/pci/devices/0000:02:00.0/net/wlan0");
    write_file("/tmp/s1/bus/pci/devices/0000:02:00.0/class", "0x028000\n");
    write_file("/tmp/s1/bus/pci/devices/0000:02:00.0/vendor", "0x8086\n");
    write_file("/tmp/s1/bus/pci/devices/0000:02:00.0/device", "0x2725\n");
    mklink("/sys/bus/pci/drivers/iwlwifi", "/tmp/s1/bus/pci/devices/0000:02:00.0/driver");
    write_file("/tmp/s1/bus/pci/devices/0000:02:00.0/net/wlan0/address", "aa:bb:cc:dd:ee:01\n");

    mkpath("/tmp/s1/bus/pci/devices/0000:03:00.0/net/eth0");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/class", "0x020000\n");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/vendor", "0x10ec\n");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/device", "0x8168\n");
    mklink("/sys/bus/pci/drivers/r8169", "/tmp/s1/bus/pci/devices/0000:03:00.0/driver");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/net/eth0/address", "aa:bb:cc:dd:ee:02\n");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/net/eth0/carrier", "1\n");
    write_file("/tmp/s1/bus/pci/devices/0000:03:00.0/net/eth0/speed", "1000\n");

    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
    a.periph.fw_staged = true;
    a.periph.fw_files = 42;
    strcpy(a.periph.fw_profile, "wide");
    periph_scan_sysfs(&a.periph, &a.events, "/tmp/s1");
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 2: Wi-Fi hard-blocked by RFKill -> WARN + MANUAL_REVIEW */
    mkpath("/tmp/s2/bus/pci/devices/0000:02:00.0/net/wlan0");
    write_file("/tmp/s2/bus/pci/devices/0000:02:00.0/class", "0x028000\n");
    write_file("/tmp/s2/bus/pci/devices/0000:02:00.0/vendor", "0x8086\n");
    write_file("/tmp/s2/bus/pci/devices/0000:02:00.0/device", "0x2725\n");
    mklink("/sys/bus/pci/drivers/iwlwifi", "/tmp/s2/bus/pci/devices/0000:02:00.0/driver");
    write_file("/tmp/s2/bus/pci/devices/0000:02:00.0/net/wlan0/address", "aa:bb:cc:dd:ee:03\n");
    mkpath("/tmp/s2/class/rfkill/rfkill0");
    write_file("/tmp/s2/class/rfkill/rfkill0/type", "wlan\n");
    write_file("/tmp/s2/class/rfkill/rfkill0/hard", "1\n");
    write_file("/tmp/s2/class/rfkill/rfkill0/soft", "0\n");

    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
    a.periph.fw_staged = true;
    a.periph.fw_files = 42;
    strcpy(a.periph.fw_profile, "wide");
    periph_scan_sysfs(&a.periph, &a.events, "/tmp/s2");
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    /* Scenario 3: Staged firmware present but Wi-Fi failed init + PCIe AER error -> correlated WARN */
    mkpath("/tmp/s3/bus/pci/devices/0000:02:00.0");
    write_file("/tmp/s3/bus/pci/devices/0000:02:00.0/class", "0x028000\n");
    write_file("/tmp/s3/bus/pci/devices/0000:02:00.0/vendor", "0x8086\n");
    write_file("/tmp/s3/bus/pci/devices/0000:02:00.0/device", "0x2725\n");
    mklink("/sys/bus/pci/drivers/iwlwifi", "/tmp/s3/bus/pci/devices/0000:02:00.0/driver");

    assessment_init(&a);
    session_clock_reset();
    a.cpu = a.memory = a.storage = a.thermal = a.corporate = PASS;
    a.pcie = WARN;
    a.bus.count = 1;
    a.bus.status = WARN;
    strcpy(a.bus.rows[0].addr, "0000:02:00.0");
    a.bus.rows[0].cor_delta = 17;
    a.bus.rows[0].result = WARN;
    a.periph.fw_staged = true;
    a.periph.fw_files = 42;
    strcpy(a.periph.fw_profile, "wide");
    periph_scan_sysfs(&a.periph, &a.events, "/tmp/s3");
    correlate_run(&a);
    decision_run(&a);
    emit(&a);

    reboot(RB_POWER_OFF);
    for (;;) pause();
}
