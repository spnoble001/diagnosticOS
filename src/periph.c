#include "periph.h"
#include "engine.h"
#include "export.h"
#include "output.h"
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static bool read_line(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || !cap) return false;
    buf[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)cap, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static bool write_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    size_t len = strlen(val);
    ssize_t n = write(fd, val, len);
    close(fd);
    return n == (ssize_t)len;
}

static unsigned parse_hex_u32(const char *s)
{
    if (!s || !*s) return 0;
    return (unsigned)strtoul(s, NULL, 16);
}

const char *periph_vendor_name(uint16_t vid)
{
    switch (vid) {
    case 0x8086: return "Intel";
    case 0x1002: return "AMD";
    case 0x1022: return "AMD";
    case 0x10de: return "NVIDIA";
    case 0x10ec: return "Realtek";
    case 0x14c3: return "MediaTek";
    case 0x17cb: return "Qualcomm";
    case 0x168c: return "Qualcomm/Atheros";
    case 0x14e4: return "Broadcom";
    case 0x1af4: return "RedHat/VirtIO";
    case 0x1234: return "QEMU";
    default: return "Other";
    }
}

static bool mac_is_valid(const char *mac)
{
    if (!mac || strlen(mac) < 17) return false;
    bool non_zero = false;
    for (size_t i = 0; i < 17; ++i) {
        if ((i % 3) == 2) {
            if (mac[i] != ':') return false;
        } else {
            if (!isxdigit((unsigned char)mac[i])) return false;
            if (mac[i] != '0') non_zero = true;
        }
    }
    return non_zero;
}

static bool driver_needs_firmware(const struct pci_periph *p)
{
    if (!p) return false;
    if (!strcmp(p->category, "wifi")) {
        return p->vendor_id == 0x8086 || p->vendor_id == 0x10ec ||
               p->vendor_id == 0x14c3 || p->vendor_id == 0x17cb ||
               p->vendor_id == 0x168c;
    }
    if (!strcmp(p->category, "ethernet")) {
        return p->vendor_id == 0x10ec && !strcmp(p->driver, "r8169");
    }
    return false;
}

enum status periph_eval_pci(struct pci_periph *p, bool fw_staged)
{
    if (!p) return UNAVAILABLE;
    if (!strcmp(p->category, "gpu")) {
        if (p->driver[0] && strcmp(p->driver, "none") != 0) {
            p->reason = "gpu_driver_bound";
            p->result = PASS;
        } else {
            p->reason = "pci_enumerated_no_kms";
            p->result = UNAVAILABLE;
        }
        return p->result;
    }
    if (!strcmp(p->category, "audio")) {
        p->reason = p->driver[0] ? "audio_driver_bound" : "pci_enumerated_passive";
        p->result = UNAVAILABLE;
        return p->result;
    }
    if (!strcmp(p->category, "wifi")) {
        if (p->net_iface[0] && mac_is_valid(p->mac)) {
            if (p->rfkill_hard) {
                p->reason = "rfkill_hard_blocked";
                p->result = WARN;
            } else {
                p->reason = "wifi_radio_ready";
                p->result = PASS;
            }
            return p->result;
        }
        if (p->vendor_id == 0x14e4 && !p->driver[0]) {
            p->reason = "proprietary_driver_required";
            p->result = UNAVAILABLE;
            return p->result;
        }
        if (driver_needs_firmware(p)) {
            if (!fw_staged) {
                p->reason = "firmware_not_staged";
                p->result = UNAVAILABLE;
            } else if (p->driver[0]) {
                p->reason = "wifi_init_failed_with_firmware";
                p->result = WARN;
            } else {
                p->reason = "no_driver_bound";
                p->result = UNAVAILABLE;
            }
            return p->result;
        }
        p->reason = p->driver[0] ? "wifi_no_net_iface" : "no_driver_bound";
        p->result = UNAVAILABLE;
        return p->result;
    }
    if (!strcmp(p->category, "ethernet")) {
        if (p->net_iface[0] && mac_is_valid(p->mac)) {
            p->reason = p->link_up ? "ethernet_link_up" : "ethernet_ready_no_cable";
            p->result = PASS;
            return p->result;
        }
        if (driver_needs_firmware(p) && !fw_staged) {
            p->reason = "firmware_not_staged";
            p->result = UNAVAILABLE;
            return p->result;
        }
        p->reason = p->driver[0] ? "ethernet_no_net_iface" : "no_driver_bound";
        p->result = UNAVAILABLE;
        return p->result;
    }
    p->reason = "unclassified";
    p->result = UNAVAILABLE;
    return p->result;
}

static void read_driver_name(const char *dev_dir, char *out, size_t cap)
{
    out[0] = 0;
    char link_path[320], target[320];
    if (snprintf(link_path, sizeof link_path, "%s/driver", dev_dir) >= (int)sizeof link_path)
        return;
    ssize_t n = readlink(link_path, target, sizeof target - 1);
    if (n <= 0) return;
    target[n] = 0;
    const char *base = strrchr(target, '/');
    snprintf(out, cap, "%s", base ? base + 1 : target);
}

static void read_net_details(const char *dev_dir, struct pci_periph *p)
{
    char net_dir[320];
    if (snprintf(net_dir, sizeof net_dir, "%s/net", dev_dir) >= (int)sizeof net_dir)
        return;
    DIR *d = opendir(net_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p->net_iface, sizeof p->net_iface, "%.31s", e->d_name);
        break;
    }
    closedir(d);
    if (!p->net_iface[0]) return;

    char path[384], val[64];
    if (snprintf(path, sizeof path, "%s/%s/address", net_dir, p->net_iface) < (int)sizeof path &&
        read_line(path, val, sizeof val))
        snprintf(p->mac, sizeof p->mac, "%.23s", val);

    if (snprintf(path, sizeof path, "%s/%s/carrier", net_dir, p->net_iface) < (int)sizeof path &&
        read_line(path, val, sizeof val))
        p->link_up = atoi(val) == 1;

    if (snprintf(path, sizeof path, "%s/%s/speed", net_dir, p->net_iface) < (int)sizeof path &&
        read_line(path, val, sizeof val)) {
        int spd = atoi(val);
        if (spd > 0) p->speed_mbps = spd;
    }
}

static void read_rfkill_for_wlan(const char *sysfs_root, struct pci_periph *p)
{
    char rf_dir[256];
    if (snprintf(rf_dir, sizeof rf_dir, "%s/class/rfkill", sysfs_root) >= (int)sizeof rf_dir)
        return;
    DIR *d = opendir(rf_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "rfkill", 6) != 0) continue;
        char path[384], type[32], hard[16], soft[16];
        if (snprintf(path, sizeof path, "%s/%s/type", rf_dir, e->d_name) >= (int)sizeof path)
            continue;
        if (!read_line(path, type, sizeof type) || strcmp(type, "wlan") != 0)
            continue;
        if (snprintf(path, sizeof path, "%s/%s/hard", rf_dir, e->d_name) < (int)sizeof path &&
            read_line(path, hard, sizeof hard) && atoi(hard) == 1)
            p->rfkill_hard = true;
        if (snprintf(path, sizeof path, "%s/%s/soft", rf_dir, e->d_name) < (int)sizeof path &&
            read_line(path, soft, sizeof soft) && atoi(soft) == 1)
            p->rfkill_soft = true;
    }
    closedir(d);
}

static const char *classify_usb_class(unsigned dev_cls, unsigned iface_cls)
{
    unsigned c = dev_cls ? dev_cls : iface_cls;
    switch (c) {
    case 0x0e: return "camera";
    case 0xe0: return "bluetooth";
    case 0x03: return "hid";
    case 0x02:
    case 0x0a: return "net";
    case 0x08: return "storage";
    case 0x09: return "hub";
    case 0x01: return "audio";
    default: return "other";
    }
}

static unsigned first_usb_iface_class(const char *dev_dir, const char *dev_name)
{
    DIR *d = opendir(dev_dir);
    if (!d) return 0;
    size_t nlen = strlen(dev_name);
    unsigned cls = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, dev_name, nlen) != 0 || e->d_name[nlen] != ':')
            continue;
        char path[384], buf[32];
        if (snprintf(path, sizeof path, "%s/%s/bInterfaceClass", dev_dir, e->d_name) < (int)sizeof path &&
            read_line(path, buf, sizeof buf)) {
            cls = parse_hex_u32(buf);
            if (cls) break;
        }
    }
    closedir(d);
    return cls;
}

static void scan_usb_devices(struct periph_report *r, const char *sysfs_root)
{
    char usb_dir[256];
    if (snprintf(usb_dir, sizeof usb_dir, "%s/bus/usb/devices", sysfs_root) >= (int)sizeof usb_dir)
        return;
    DIR *d = opendir(usb_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strncmp(e->d_name, "usb", 3) == 0 || strchr(e->d_name, ':'))
            continue;
        char dev_dir[320], p[384], vid[16], pid[16], cls_s[16], prod[64], spd[16];
        if (snprintf(dev_dir, sizeof dev_dir, "%s/%s", usb_dir, e->d_name) >= (int)sizeof dev_dir)
            continue;
        if (snprintf(p, sizeof p, "%s/idVendor", dev_dir) >= (int)sizeof p ||
            !read_line(p, vid, sizeof vid))
            continue;
        if (snprintf(p, sizeof p, "%s/idProduct", dev_dir) >= (int)sizeof p ||
            !read_line(p, pid, sizeof pid))
            continue;

        unsigned dcls = 0, icls = 0;
        if (snprintf(p, sizeof p, "%s/bDeviceClass", dev_dir) < (int)sizeof p &&
            read_line(p, cls_s, sizeof cls_s))
            dcls = parse_hex_u32(cls_s);
        if (dcls == 0 || dcls == 0xef)
            icls = first_usb_iface_class(dev_dir, e->d_name);
        const char *cat = classify_usb_class(dcls == 0xef ? 0 : dcls, icls);
        if (!strcmp(cat, "camera")) ++r->usb_camera_count;
        else if (!strcmp(cat, "bluetooth")) ++r->usb_bt_count;

        if (r->usb_count >= PERIPH_MAX_USB) {
            r->usb_overflow = true;
            continue;
        }
        struct usb_periph *u = &r->usb[r->usb_count++];
        *u = (struct usb_periph){0};
        snprintf(u->bus_dev, sizeof u->bus_dev, "%.15s", e->d_name);
        snprintf(u->category, sizeof u->category, "%s", cat);
        snprintf(u->vid_pid, sizeof u->vid_pid, "%.4s:%.4s", vid, pid);
        if (snprintf(p, sizeof p, "%s/product", dev_dir) < (int)sizeof p &&
            read_line(p, prod, sizeof prod) && prod[0])
            snprintf(u->product, sizeof u->product, "%.63s", prod);
        else
            snprintf(u->product, sizeof u->product, "USB %s", cat);
        if (snprintf(p, sizeof p, "%s/speed", dev_dir) < (int)sizeof p &&
            read_line(p, spd, sizeof spd) && spd[0])
            snprintf(u->speed, sizeof u->speed, "%.15s", spd);
        else
            snprintf(u->speed, sizeof u->speed, "unknown");
    }
    closedir(d);
}

static unsigned count_files_rec(const char *dir, unsigned depth)
{
    if (depth > 4) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    unsigned total = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (!strcmp(e->d_name, "MANIFEST.TXT")) continue;
        char child[384];
        if (snprintf(child, sizeof child, "%s/%s", dir, e->d_name) >= (int)sizeof child)
            continue;
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) total += count_files_rec(child, depth + 1);
        else if (S_ISREG(st.st_mode)) ++total;
    }
    closedir(d);
    return total;
}

static void read_fw_manifest(const char *fw_root, struct periph_report *r)
{
    r->fw_files = count_files_rec(fw_root, 0);
    r->fw_staged = r->fw_files > 0;
    snprintf(r->fw_profile, sizeof r->fw_profile, "%s", r->fw_staged ? "custom" : "none");
    if (!r->fw_staged) return;
    char path[384];
    if (snprintf(path, sizeof path, "%s/MANIFEST.TXT", fw_root) >= (int)sizeof path)
        return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "profile=", 8) && line[8]) {
            snprintf(r->fw_profile, sizeof r->fw_profile, "%.31s", line + 8);
            break;
        }
    }
    fclose(f);
}

static void reprobe_net_pci_for_firmware(void)
{
    DIR *d = opendir("/sys/bus/pci/devices");
    if (!d) return;
    char probed_dirs[16][288];
    unsigned probed_count = 0;
    bool probed_any = false;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char dev_dir[288], path[352], cls_s[32];
        if (snprintf(dev_dir, sizeof dev_dir, "/sys/bus/pci/devices/%s", e->d_name) >= (int)sizeof dev_dir)
            continue;
        if (snprintf(path, sizeof path, "%s/class", dev_dir) >= (int)sizeof path ||
            !read_line(path, cls_s, sizeof cls_s))
            continue;
        unsigned cls = parse_hex_u32(cls_s) >> 8;
        if (cls != 0x0200u && cls != 0x0280u) continue;
        /* Already initialized a network interface -> leave untouched. */
        if (snprintf(path, sizeof path, "%s/net", dev_dir) < (int)sizeof path &&
            access(path, F_OK) == 0)
            continue;
        /* If bound without a net/ interface (early boot failed firmware load), unbind first. */
        if (snprintf(path, sizeof path, "%s/driver/unbind", dev_dir) < (int)sizeof path &&
            access(path, F_OK) == 0)
            write_str(path, e->d_name);
        if (write_str("/sys/bus/pci/drivers_probe", e->d_name)) {
            probed_any = true;
            if (probed_count < 16)
                snprintf(probed_dirs[probed_count++], sizeof probed_dirs[0], "%s", dev_dir);
        }
    }
    closedir(d);
    if (!probed_any) return;
    /* Poll up to 1.5 s, exiting early once all reprobed adapters expose net/. */
    for (unsigned step = 0; step < 15; ++step) {
        usleep(100000);
        if (!probed_count) break;
        bool all_ready = true;
        for (unsigned i = 0; i < probed_count; ++i) {
            char net_path[304];
            if (snprintf(net_path, sizeof net_path, "%s/net", probed_dirs[i]) < (int)sizeof net_path &&
                access(net_path, F_OK) != 0) {
                all_ready = false;
                break;
            }
        }
        if (all_ready) break;
    }
}

enum status periph_scan_sysfs(struct periph_report *r, struct event_log *events,
                              const char *sysfs_root)
{
    if (!r) return UNAVAILABLE;
    bool prev_fw_staged = r->fw_staged;
    unsigned prev_fw_files = r->fw_files;
    char prev_fw_profile[32];
    snprintf(prev_fw_profile, sizeof prev_fw_profile, "%s",
             r->fw_profile[0] ? r->fw_profile : "none");

    *r = (struct periph_report){
        .scanned = true,
        .fw_staged = prev_fw_staged,
        .fw_files = prev_fw_files,
        .status = UNAVAILABLE
    };
    snprintf(r->fw_profile, sizeof r->fw_profile, "%s", prev_fw_profile);

    if (!sysfs_root) sysfs_root = "/sys";

    char pci_dir[256];
    if (snprintf(pci_dir, sizeof pci_dir, "%s/bus/pci/devices", sysfs_root) < (int)sizeof pci_dir) {
        DIR *d = opendir(pci_dir);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.') continue;
                char dev_dir[320], path[384], buf[64];
                if (snprintf(dev_dir, sizeof dev_dir, "%s/%s", pci_dir, e->d_name) >= (int)sizeof dev_dir)
                    continue;
                if (snprintf(path, sizeof path, "%s/class", dev_dir) >= (int)sizeof path ||
                    !read_line(path, buf, sizeof buf))
                    continue;
                unsigned raw_cls = parse_hex_u32(buf);
                unsigned cls16 = raw_cls >> 8;
                const char *cat = NULL;
                if (cls16 == 0x0300u || cls16 == 0x0302u || cls16 == 0x0380u) cat = "gpu";
                else if (cls16 == 0x0280u) cat = "wifi";
                else if (cls16 == 0x0200u) cat = "ethernet";
                else if (cls16 == 0x0403u) cat = "audio";
                else continue;

                if (!strcmp(cat, "gpu")) ++r->gpu_count;
                else if (!strcmp(cat, "wifi")) ++r->wifi_count;
                else if (!strcmp(cat, "ethernet")) ++r->eth_count;
                else if (!strcmp(cat, "audio")) ++r->audio_count;

                if (r->pci_count >= PERIPH_MAX_PCI) {
                    r->pci_overflow = true;
                    continue;
                }
                struct pci_periph *p = &r->pci[r->pci_count++];
                *p = (struct pci_periph){.pci_class = raw_cls, .speed_mbps = -1, .result = UNAVAILABLE};
                snprintf(p->addr, sizeof p->addr, "%.23s", e->d_name);
                snprintf(p->category, sizeof p->category, "%s", cat);
                if (snprintf(path, sizeof path, "%s/vendor", dev_dir) < (int)sizeof path &&
                    read_line(path, buf, sizeof buf))
                    p->vendor_id = (uint16_t)parse_hex_u32(buf);
                if (snprintf(path, sizeof path, "%s/device", dev_dir) < (int)sizeof path &&
                    read_line(path, buf, sizeof buf))
                    p->device_id = (uint16_t)parse_hex_u32(buf);
                snprintf(p->vendor_name, sizeof p->vendor_name, "%s",
                         periph_vendor_name(p->vendor_id));
                read_driver_name(dev_dir, p->driver, sizeof p->driver);
                if (snprintf(path, sizeof path, "%s/power_state", dev_dir) < (int)sizeof path &&
                    read_line(path, buf, sizeof buf))
                    snprintf(p->power_state, sizeof p->power_state, "%.15s", buf);
                if (!strcmp(cat, "wifi") || !strcmp(cat, "ethernet"))
                    read_net_details(dev_dir, p);
                if (!strcmp(cat, "wifi"))
                    read_rfkill_for_wlan(sysfs_root, p);

                enum status st = periph_eval_pci(p, r->fw_staged);
                if (!strcmp(cat, "wifi") && st == PASS) ++r->wifi_ready;
                if (!strcmp(cat, "ethernet") && st == PASS) ++r->eth_ready;
                if (p->reason && !strcmp(p->reason, "firmware_not_staged")) {
                    ++r->fw_missing_count;
                    if (events)
                        event_log_add(events, EVT_SRC_PERIPH, EVT_PERIPH_FW_MISSING,
                                      (uint16_t)r->pci_count, EVT_INFO, p->vendor_id, p->device_id);
                } else if (p->reason && !strcmp(p->reason, "rfkill_hard_blocked")) {
                    ++r->rfkill_hard_count;
                    if (events)
                        event_log_add(events, EVT_SRC_PERIPH, EVT_PERIPH_RFKILL_HARD,
                                      (uint16_t)r->pci_count, EVT_WARN, p->vendor_id, p->device_id);
                } else if (p->reason && !strcmp(p->reason, "wifi_init_failed_with_firmware")) {
                    ++r->init_failed_count;
                    if (events)
                        event_log_add(events, EVT_SRC_PERIPH, EVT_PERIPH_NET_INIT_FAIL,
                                      (uint16_t)r->pci_count, EVT_WARN, p->vendor_id, p->device_id);
                }
            }
            closedir(d);
        }
    }

    scan_usb_devices(r, sysfs_root);

    if (r->init_failed_count > 0 || r->rfkill_hard_count > 0)
        r->status = WARN;
    else if (r->wifi_ready > 0 || r->eth_ready > 0)
        r->status = PASS;
    else
        r->status = UNAVAILABLE;
    return r->status;
}

enum status periph_run(struct periph_report *r, struct event_log *events)
{
    if (!r) return UNAVAILABLE;
    *r = (struct periph_report){.status = UNAVAILABLE};
    snprintf(r->fw_profile, sizeof r->fw_profile, "none");

    bool mounted_esp = false;
    bool set_fw_path = false;
    char esp_dev[128];
    if (getpid() == 1 && find_diag_esp_partition(esp_dev, sizeof esp_dev)) {
        mkdir("/mnt", 0755);
        mkdir("/mnt/fw", 0755);
        if (mount(esp_dev, "/mnt/fw", "vfat", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) == 0) {
            mounted_esp = true;
            read_fw_manifest("/mnt/fw/firmware", r);
            if (r->fw_staged &&
                write_str("/sys/module/firmware_class/parameters/path", "/mnt/fw/firmware")) {
                set_fw_path = true;
                reprobe_net_pci_for_firmware();
            }
        }
    } else if (getpid() != 1) {
        if (access("/usr/lib/firmware", R_OK) == 0 || access("/lib/firmware", R_OK) == 0) {
            r->fw_staged = true;
            snprintf(r->fw_profile, sizeof r->fw_profile, "host");
        }
    }

    enum status st = periph_scan_sysfs(r, events, "/sys");

    if (set_fw_path)
        write_str("/sys/module/firmware_class/parameters/path", "");
    if (mounted_esp)
        umount("/mnt/fw");

    report("--- Peripherals, network & firmware ---\n");
    report("Firmware pack: %s (profile=%s, files=%u) | PCI: gpu=%u wifi=%u eth=%u audio=%u | USB: total=%u cam=%u bt=%u\n",
           r->fw_staged ? "staged" : "absent", r->fw_profile, r->fw_files,
           r->gpu_count, r->wifi_count, r->eth_count, r->audio_count,
           r->usb_count, r->usb_camera_count, r->usb_bt_count);
    for (unsigned i = 0; i < r->pci_count; ++i) {
        const struct pci_periph *p = &r->pci[i];
        report("  [%s] %s %s (%04x:%04x) driver=%s%s%s%s%s -> %s (%s)\n",
               p->category, p->addr, p->vendor_name, p->vendor_id, p->device_id,
               p->driver[0] ? p->driver : "none",
               p->net_iface[0] ? " iface=" : "", p->net_iface,
               p->mac[0] ? " mac=" : "", p->mac,
               status_name(p->result), p->reason ? p->reason : "unknown");
    }
    return st;
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool periph_json(const struct periph_report *r, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!r || !r->scanned) return true;
    char eprof[64];
    json_escape(r->fw_profile, eprof, sizeof eprof);
    ADD("  \"peripherals\":{\"status\":\"%s\",\"firmware_staged\":%s,"
        "\"firmware_profile\":\"%s\",\"firmware_files\":%u,"
        "\"gpu_count\":%u,\"wifi_count\":%u,\"eth_count\":%u,\"audio_count\":%u,"
        "\"wifi_ready\":%u,\"eth_ready\":%u,\"firmware_missing\":%u,"
        "\"init_failed\":%u,\"rfkill_hard_blocked\":%u,"
        "\"usb_camera_count\":%u,\"usb_bt_count\":%u,"
        "\"pci_overflow\":%s,\"pci\":[",
        status_name(r->status), r->fw_staged ? "true" : "false",
        eprof, r->fw_files,
        r->gpu_count, r->wifi_count, r->eth_count, r->audio_count,
        r->wifi_ready, r->eth_ready, r->fw_missing_count,
        r->init_failed_count, r->rfkill_hard_count,
        r->usb_camera_count, r->usb_bt_count,
        r->pci_overflow ? "true" : "false");
    for (unsigned i = 0; i < r->pci_count; ++i) {
        const struct pci_periph *p = &r->pci[i];
        char edrv[80], eif[64], emac[48], eps[32];
        json_escape(p->driver, edrv, sizeof edrv);
        json_escape(p->net_iface, eif, sizeof eif);
        json_escape(p->mac, emac, sizeof emac);
        json_escape(p->power_state, eps, sizeof eps);
        ADD("%s{\"address\":\"%s\",\"category\":\"%s\",\"vendor\":\"%s\","
            "\"vendor_id\":\"0x%04x\",\"device_id\":\"0x%04x\","
            "\"driver\":%s%s%s,\"iface\":%s%s%s,\"mac\":%s%s%s,"
            "\"power_state\":\"%s\",\"link_up\":%s,\"speed_mbps\":%d,"
            "\"rfkill_hard\":%s,\"rfkill_soft\":%s,\"status\":\"%s\",\"reason\":\"%s\"}",
            i ? "," : "", p->addr, p->category, p->vendor_name,
            p->vendor_id, p->device_id,
            edrv[0] ? "\"" : "", edrv[0] ? edrv : "null", edrv[0] ? "\"" : "",
            eif[0] ? "\"" : "", eif[0] ? eif : "null", eif[0] ? "\"" : "",
            emac[0] ? "\"" : "", emac[0] ? emac : "null", emac[0] ? "\"" : "",
            eps[0] ? eps : "unknown", p->link_up ? "true" : "false", p->speed_mbps,
            p->rfkill_hard ? "true" : "false", p->rfkill_soft ? "true" : "false",
            status_name(p->result), p->reason ? p->reason : "unknown");
    }
    ADD("],\"usb_overflow\":%s,\"usb\":[", r->usb_overflow ? "true" : "false");
    for (unsigned i = 0; i < r->usb_count; ++i) {
        const struct usb_periph *u = &r->usb[i];
        char eprod[128], espd[32];
        json_escape(u->product, eprod, sizeof eprod);
        json_escape(u->speed, espd, sizeof espd);
        ADD("%s{\"bus_dev\":\"%s\",\"category\":\"%s\",\"vid_pid\":\"%s\","
            "\"product\":\"%s\",\"speed\":\"%s\"}",
            i ? "," : "", u->bus_dev, u->category, u->vid_pid, eprod, espd);
    }
    ADD("]},\n");
    return true;
}
