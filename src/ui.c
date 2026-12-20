#include "ui.h"
#include "export.h"
#include "output.h"
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <termios.h>
#include <unistd.h>

enum { W = 78, H = 24, UP = 256, DOWN, RIGHT, LEFT };
enum color { BG, PANEL, WHITE, MUTED, CYAN, GREEN, AMBER, RED };
static const unsigned rgb[] = {
    0x091423, 0x142943, 0xeaf4ff, 0x98b1cb, 0x54dfe0, 0x69e7ac, 0xffcc70, 0xff8589
};
static int tty = -1, pending = -1;
static unsigned char *fb, glyphs[512*32*4];
static unsigned pitch, cw, ch, ox, oy, scale, colors[8];
static unsigned fb_xres, fb_yres, fb_xoff, fb_yoff, fb_rsh, fb_gsh, fb_bsh;
struct cell { unsigned char c, fg, bg; };
static struct cell page[H][W], last[H][W];

/* Use the active VT font, including its 32-row glyph padding. */
static bool framebuffer(int fd)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    struct console_font_op font = {
        .op = KD_FONT_OP_GET, .width = 32, .height = 32, .charcount = 512, .data = glyphs
    };
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) ||
        ioctl(fd, FBIOGET_FSCREENINFO, &f) || ioctl(tty, KDFONTOP, &font) ||
        !font.width || !font.height || font.width > 32 || font.height > 32 ||
        font.charcount < 128 || v.bits_per_pixel != 32 || f.visual != FB_VISUAL_TRUECOLOR ||
        v.red.length != 8 || v.green.length != 8 || v.blue.length != 8 ||
        v.red.offset > 24 || v.green.offset > 24 || v.blue.offset > 24 ||
        f.line_length % 4 || (uint64_t)v.xoffset + v.xres > f.line_length/4 ||
        ((uint64_t)v.yoffset + v.yres)*f.line_length > f.smem_len) return false;
    cw = font.width;
    ch = font.height;
    scale = v.xres/(W*cw);
    if (scale > v.yres/(H*ch)) scale = v.yres/(H*ch);
    if (!scale) return false;
    pitch = f.line_length;
    ox = v.xoffset + (v.xres - W*cw*scale)/2;
    oy = v.yoffset + (v.yres - H*ch*scale)/2;
    void *map = mmap(NULL, f.smem_len, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) return false;
    if (ioctl(tty, KDSETMODE, KD_GRAPHICS)) {
        munmap(map, f.smem_len);
        return false;
    }
    fb = map;
    fb_xres = v.xres; fb_yres = v.yres;
    fb_xoff = v.xoffset; fb_yoff = v.yoffset;
    fb_rsh = v.red.offset; fb_gsh = v.green.offset; fb_bsh = v.blue.offset;
    for (unsigned i = 0; i < 8; i++)
        colors[i] = (rgb[i] >> 16) << v.red.offset |
                    ((rgb[i] >> 8) & 255) << v.green.offset |
                    (rgb[i] & 255) << v.blue.offset;
    for (unsigned y = 0; y < v.yres; y++) {
        unsigned *row = (unsigned *)(fb + (v.yoffset+y)*pitch) + v.xoffset;
        for (unsigned x = 0; x < v.xres; x++) row[x] = colors[BG];
    }
    return true;
}

bool ui_open(void)
{
    struct termios t;
    struct winsize size;
    int fd = open("/dev/tty1", O_RDWR|O_NOCTTY);
    if (fd < 0 || tcgetattr(fd, &t) || ioctl(fd, TIOCGWINSZ, &size) ||
        size.ws_col < W || size.ws_row < H) {
        if (fd >= 0) close(fd);
        return false;
    }
    cfmakeraw(&t);
    if (tcsetattr(fd, TCSANOW, &t)) { close(fd); return false; }
    tty = fd;
    fd = open("/dev/fb0", O_RDWR);
    if (!framebuffer(fd)) dprintf(tty, "\033[?25l\033[2J");
    if (fd >= 0) close(fd);
    report_hide_console();
    report("Display: %s\n", fb ? "framebuffer" : "VT");
    return true;
}

static void draw(unsigned x, unsigned y, struct cell a)
{
    unsigned bytes = (cw+7)/8;
    const unsigned char *g = glyphs + a.c*32*bytes;
    for (unsigned j = 0; j < ch*scale; j++) {
        unsigned *p = (unsigned *)(fb + (oy+y*ch*scale+j)*pitch) + ox+x*cw*scale;
        for (unsigned i = 0; i < cw; i++) {
            bool ink = g[j/scale*bytes+i/8] & (128 >> (i%8));
            for (unsigned k = 0; k < scale; k++) *p++ = colors[ink ? a.fg : a.bg];
        }
    }
}

static void present(void)
{
    static const int ansi[] = {30,34,97,37,96,92,93,91};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            struct cell a = page[y][x];
            if (fb) {
                if (memcmp(&last[y][x], &a, sizeof a)) draw(x,y,a);
                last[y][x] = a;
            } else {
                if (!x || a.fg != page[y][x-1].fg || a.bg != page[y][x-1].bg)
                    dprintf(tty,"\033[%d;%dH\033[%d;%dm", y+1,x+1,ansi[a.fg],ansi[a.bg]+10);
                (void)write(tty,&a.c,1);
            }
        }
}

static void bar(int y, int x, int n, enum color bg)
{
    for (int i = x; i < x+n && i < W; i++) page[y][i] = (struct cell){' ',WHITE,bg};
}

static void label(int y, int x, enum color fg, const char *fmt, ...)
{
    char s[W+1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s,sizeof s,fmt,ap);
    va_end(ap);
    for (unsigned char *p = (unsigned char *)s; *p && x < W; p++, x++) {
        page[y][x].c = *p >= 32 && *p < 127 ? *p : '?';
        page[y][x].fg = fg;
    }
}

static void screen(const char *title, const char *hint)
{
    for (int y = 0; y < H; y++) bar(y,0,W,y < 3 || y == 23 ? PANEL : BG);
    bar(1,2,2,CYAN);
    label(1,6,WHITE,"DiagnosticsOS  /  %s",title);
    label(1,61,CYAN,"UEFI   v" DIAG_VERSION);
    label(23,3,MUTED,"%s",hint);
}

static int byte(int ms)
{
    if (pending >= 0) {
        int c = pending;
        pending = -1;
        return c;
    }
    struct pollfd p = {tty,POLLIN,0};
    unsigned char c;
    return poll(&p,1,ms) > 0 && read(tty,&c,1) == 1 ? c : -1;
}

void ui_flush_input(void)
{
    pending = -1;
    if (tty >= 0) tcflush(tty, TCIFLUSH);
}

static int read_key(int ms, bool do_present)
{
    if (do_present) present();
    int k = byte(ms);
    if (k == 27) {
        int c = byte(40);
        if (c == '[') {
            int dir = byte(40);
            if (dir >= 'A' && dir <= 'D') return UP+dir-'A';
            if (dir >= '0' && dir <= '9') {
                int ch = dir;
                for (int i = 0; i < 8 && !(ch >= 0x40 && ch <= 0x7e); i++) {
                    ch = byte(10);
                    if (ch < 0) break;
                }
                if (dir == '5' && ch == '~') return LEFT;
                if (dir == '6' && ch == '~') return RIGHT;
            }
            return 0;
        }
        if (c >= 0) pending = c;
        return 27;
    }
    return k >= 'A' && k <= 'Z' ? k+32 : k;
}

static int key(int ms) { return read_key(ms, true); }

bool ui_is_open(void) { return tty >= 0; }

bool ui_fb_info_get(struct ui_fb_info *out)
{
    if (!fb || !out) return false;
    *out = (struct ui_fb_info){
        .base = fb, .xres = fb_xres, .yres = fb_yres,
        .xoff = fb_xoff, .yoff = fb_yoff, .pitch = pitch,
        .r_shift = fb_rsh, .g_shift = fb_gsh, .b_shift = fb_bsh
    };
    return true;
}

void ui_fb_invalidate(void)
{
    if (fb) {
        for (unsigned y = 0; y < fb_yres; y++) {
            unsigned *row = (unsigned *)(fb + (fb_yoff + y) * pitch) + fb_xoff;
            for (unsigned x = 0; x < fb_xres; x++) row[x] = colors[BG];
        }
    }
    memset(last, 0xff, sizeof last);
}

void ui_screen(const char *title, const char *hint) { screen(title, hint); }

void ui_bar(int y, int x, int n, enum ui_color_id bg)
{
    if (y >= 0 && y < H) bar(y, x, n, (enum color)bg);
}

void ui_label(int y, int x, enum ui_color_id fg, const char *fmt, ...)
{
    if (y < 0 || y >= H) return;
    char s[W + 1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    label(y, x, (enum color)fg, "%s", s);
}

void ui_present(void) { present(); }

int ui_key(int ms) { return read_key(ms, true); }

int ui_raw_key(int ms) { return read_key(ms, false); }

static void power(int op)
{
    screen("Power","Enter  Confirm      Esc  Cancel");
    label(10,5,AMBER,"%s this computer?",op == RB_POWER_OFF ? "Shut down" : "Restart");
    label(12,5,MUTED,"Unsaved results will be lost.");
    if (key(-1) == '\r') reboot(op);
}

const char *ui_choose(bool *automatic, unsigned *seconds)
{
    static const char *boot[] = {"Automatic", "General", "System information", "Shut down"};
    static const char *desc[] = {"Run tests, save to USB and shut down", "Choose tests and review results",
                                 "View hardware without running tests", "Exit DiagnosticsOS"};
    static const char *items[] = {"Full diagnostics","CPU integrity","Memory (RAM)","Storage health",
                                  "System audit","Power and thermal","Interactive checks",
                                  "System information","Stress test duration"};
    static const char *modes[] = {"--express","--cpu","--ram","--storage","--audit","--thermal",
                                  "--interactive","--info"};
    static unsigned pos;
    static bool extended;
    bool general = !*automatic;
    int timer = general ? 0 : 5;
    unsigned sel = general ? pos : 0;
    for (;;) {
        unsigned n = general ? 9 : 4;
        screen(general ? "General" : "Home","Up / Down  Move     Enter  Select     Esc  Home     P  Shut down");
        label(4,4,CYAN,general ? "TESTS AND INVENTORY" : "STARTUP MODE");
        for (unsigned i = 0; i < n; i++) {
            int y = 6 + i*(general ? 2 : 3);
            if (sel == i) bar(y,3,72,CYAN);
            label(y,4,sel == i ? BG : WHITE,"%s  %s",sel == i ? ">" : " ",general ? items[i] : boot[i]);
            if (!general) label(y,31,sel == i ? BG : MUTED,"%s",desc[i]);
        }
        if (general) {
            label(12,33,sel == 3 ? BG : CYAN,extended ? "< Extended read  1 GiB >" : "< Safe read    256 MiB >");
            label(18,33,sel == 6 ? BG : MUTED,"Display / Keys / Touch / USB / Cam");
            label(22,52,sel == 8 ? BG : CYAN,"<  %3u s  >",*seconds);
        } else if (timer) {
            label(19,4,WHITE,"Starting automatically in %d s    /    Press any key to stop the timer",timer);
            bar(21,4,70,PANEL);
            bar(21,4,timer*14,CYAN);
        }
        int k = key(timer ? 1000 : -1);
        if (timer && k == -1) {
            if (--timer) continue;
            k = '\r';
        }
        timer = 0;
        if (k == UP) sel = (sel+n-1)%n;
        if (k == DOWN) sel = (sel+1)%n;
        if (k == 27) { general = false; sel = 0; }
        if (k == 'p') power(RB_POWER_OFF);
        if (general && sel == 3 && (k == LEFT || k == RIGHT)) extended = !extended;
        if (general && sel == 8 && (k == LEFT || k == RIGHT || k == '\r')) {
            static const unsigned presets[] = {6,30,60,120,300};
            unsigned i = 0;
            while (i < 5 && presets[i] < *seconds) i++;
            if (k == LEFT)
                *seconds = presets[i > 0 ? i - 1 : 4];
            else if (i < 5 && presets[i] == *seconds)
                *seconds = presets[(i + 1) % 5];
            else
                *seconds = presets[i < 5 ? i : 0];
        } else if (k == '\r') {
            if (general) { pos = sel; *automatic = false; return sel == 3 && extended ? "--extended" : modes[sel]; }
            if (sel == 3) power(RB_POWER_OFF);
            else if (sel == 1) { general = true; sel = pos; }
            else { *automatic = sel == 0; return modes[sel == 0 ? 0 : 7]; }
        }
    }
}

void ui_progress(const char *phase)
{
    if (tty < 0) return;
    screen("Diagnostics","You can review the full report when the tests finish.");
    label(8,5,CYAN,"IN PROGRESS");
    label(10,5,WHITE,"%s",phase);
    present();
}

void ui_tick(unsigned elapsed, unsigned total, bool known, int64_t temp)
{
    if (tty < 0) return;
    unsigned fill = !total ? 0 : elapsed >= total ? 68 : (68u * elapsed) / total;
    bar(13,5,68,PANEL);
    bar(13,5,fill,CYAN);
    bar(15,5,68,BG);
    label(15,5,WHITE,"%u / %u s",elapsed,total);
    if (known) label(15,48,CYAN,"CPU  %lld C",(long long)temp/1000);
    else label(15,48,MUTED,"CPU  No sensor");
    present();
}

void ui_telemetry_tick(unsigned elapsed, unsigned total, const struct telemetry_sample *s)
{
    if (tty < 0) return;
    bar(17,5,68,BG);
    bar(18,5,68,BG);
    label(17,5,WHITE,"AC  %s",s->ac == NO_VALUE ? "N/A" : s->ac ? "Online" : "Offline");
    if (s->battery_mw != NO_VALUE)
        label(17,26,WHITE,"Battery  %+lld mW",(long long)s->battery_mw);
    if (s->fan != NO_VALUE) label(17,52,WHITE,"Fan  %lld RPM",(long long)s->fan);
    if (s->mhz != NO_VALUE) label(18,5,WHITE,"CPU0  %lld MHz",(long long)s->mhz);
    if (s->package_mw != NO_VALUE)
        label(18,26,WHITE,"Package  %lld mW",(long long)s->package_mw);
    if (s->core_event > 0 || s->package_event > 0) label(18,52,AMBER,"Throttle event");
    ui_tick(elapsed,total,s->temp!=NO_VALUE,s->temp);
}

void ui_storage_tick(const char *dev, unsigned done, unsigned total, int temp_c)
{
    if (tty < 0) return;
    unsigned fill = !total ? 0 : done >= total ? 68 : (68u * done) / total;
    bar(13,5,68,PANEL);
    bar(13,5,fill,CYAN);
    bar(15,5,68,BG);
    label(15,5,WHITE,"%s   %u / %u regions",dev ? dev : "drive",done,total);
    if (temp_c >= 0) label(15,48,CYAN,"Drive  %d C",temp_c);
    else label(15,48,MUTED,"Drive  No sensor");
    present();
}

static int transcript(int offset)
{
    const char *s;
    size_t len;
    report_buffer_complete(&s,&len);
    int row = 0;
    while (len) {
        size_t n = 0;
        while (n < len && n < 72 && s[n] != '\n') n++;
        if (row >= offset && row < offset+16)
            label(5+row-offset,3,WHITE,"%.*s",(int)n,s);
        if (n < len && s[n] == '\n') n++;
        s += n;
        len -= n;
        row++;
    }
    label(3,3,CYAN,"REPORT    /    Lines %d - %d of %d",row ? offset+1 : 0,offset+16 < row ? offset+16 : row,row);
    return row;
}

void ui_results(const struct assessment *a, const char *mode, bool automatic)
{
    const char *names[] = {"CPU","RAM","Drives","Battery","Temperature","Performance","PCIe","Enterprise"};
    enum status results[] = {a->cpu,a->memory,a->storage,a->battery,a->thermal,a->performance,a->pcie,a->corporate};
    enum color ink[] = {GREEN,AMBER,RED,MUTED};
    bool info = !strcmp(mode,"--info");
    bool detail = info;
    bool save = automatic && !info, saved = false, failed = false;
    char file[96] = "";
    int timer = 0, offset = 0;
    ui_flush_input();
    for (;;) {
        if (save) {
            ui_progress("Saving and verifying TXT and JSON reports on the USB drive");
            saved = export_report_to_usb(a,file,sizeof file);
            failed = !saved;
            if (automatic && saved) timer = 15;
            save = false;
        }
        if (automatic) {
            report("Diagnostics complete. %s\n",timer ? "Automatic power off in 15s..." : "Waiting for operator.");
            automatic = false;
        }
        screen(detail ? "Report" : "Results",detail ?
               (info ? "Up/Down  Scroll   < >  Page   Esc  General   R Restart   P Shut down" :
                       "Up/Down  Scroll   < >  Page   Enter  Summary   Esc  General") :
               "Enter Report   S Save to USB   Esc General   R Restart   P Shut down");
        int lines = 0;
        if (detail) lines = transcript(offset);
        else {
            if (!strcmp(mode,"--express") && a->decision.evaluated)
                label(5,4,CYAN,"%s   /   Confidence: %s",a->decision.disposition,
                      decision_confidence_name(a->decision.confidence));
            else
                label(5,4,CYAN,"%s",!strcmp(mode,"--express") ? classify_disposition(a) : "PARTIAL TEST / INVENTORY");
            for (int i = 0; i < 8; i++) {
                int y = 8+i%4*2, x = 4+i/4*36;
                bar(y,x,33,PANEL);
                label(y,x+2,WHITE,"%s",names[i]);
                label(y,x+24,ink[results[i]],"%s",status_name(results[i]));
            }
            bool cpu_fault = a->integrity.attempted && a->cpu != PASS;
            bool trace_issue = a->trace.count &&
                               (a->trace.aborted || a->trace.cancelled || a->trace.incomplete);
            if (a->trace.count && (!a->integrity.attempted || (!cpu_fault && trace_issue)))
                label(6,4,a->trace.aborted ? RED : trace_issue ? AMBER : CYAN,
                      "%u samples   /   %s   /   Enter for details",
                      a->trace.count,a->trace.aborted ? "Temperature stop" : a->trace.cancelled ? "Cancelled" :
                      a->trace.incomplete ? "Incomplete" : "Power and thermal");
            if (a->corr.corroborated_faults || a->corr.cross_domain_warnings) {
                const struct corr_finding *top = NULL;
                for (unsigned i = 0; i < a->corr.count; ++i) {
                    if (a->corr.items[i].severity == FAIL) { top = &a->corr.items[i]; break; }
                    if (!top && a->corr.items[i].severity == WARN) top = &a->corr.items[i];
                }
                if (top)
                    label(18,4,top->severity == FAIL ? RED : AMBER,
                          "Correlate [%s]   %s   (Enter for details)",top->domains,top->code);
            } else if (trace_warning(&a->trace))
                label(18,4,AMBER,"Review power   AC changes %u   Discharge streak on AC %u samples",
                      a->trace.transitions,a->trace.longest_run);
            else if (a->pcie == FAIL || a->pcie == WARN)
                label(18,4,a->pcie == FAIL ? RED : AMBER,
                      "PCIe bus %s   AER cor %u uncor %u   Width down %u   Lost %u",
                      status_name(a->pcie),a->bus.aer_cor_devices,a->bus.aer_uncor_devices,
                      a->bus.width_downgraded,a->bus.lost_devices);
            else if (a->decision.evaluated && a->decision.action_count > 0)
                label(18,4,MUTED,"Next: %.66s",a->decision.actions[0]);
            if (a->interactive.ran)
                label(6,4,a->interactive.failed_count ? RED : a->interactive.passed_count ? GREEN : AMBER,
                      "Interactive checks   %u passed / %u failed / %u skipped   Enter for details",
                      a->interactive.passed_count,a->interactive.failed_count,a->interactive.skipped_count);
            if (a->integrity.attempted && (cpu_fault || !trace_issue)) {
                const struct cpu_report *r = &a->integrity;
                label(6,4,a->cpu == PASS ? GREEN : AMBER,"CPU integrity   %u/%u passed   %s",
                      r->completed,r->eligible,r->hot ? "Thermal stop" :
                      r->cancelled ? "Cancelled" : "Enter for details");
                for (unsigned i = 0; i < r->count; i++)
                    if (r->rows[i].mismatch) {
                        bar(6,4,70,BG);
                        label(6,4,RED,"CPU %d mismatch   %s   Enter for details",
                              r->rows[i].id,r->rows[i].issue);
                        break;
                    }
            }
            label(16,4,a->memory == FAIL ? RED : MUTED,"UEFI RAM  %s   /   %s   /   Linux RAM  %s",
                  a->boot.verdict,session_evidence(&a->boot),status_name(a->linux_memory));
            label(17,4,MUTED,"Combined RAM  %s   /   Session  %.12s",
                  memory_result(a),*a->boot.id ? a->boot.id : "unknown");
            if (saved) label(19,4,GREEN,"USB save verified   /   %.48s",file);
            else if (failed) label(19,4,RED,"Save failed. Check the USB drive and press S to retry.");
            else label(19,4,AMBER,"Unsaved. Starting another test will replace this report in memory.");
        }
        if (timer) label(21,4,AMBER,"Shutting down in %d s    /    Press any key to cancel shutdown",timer);
        int k = key(timer ? 1000 : -1);
        if (timer && k == -1) {
            if (!--timer) reboot(RB_POWER_OFF);
            continue;
        }
        timer = 0;
        if (k == 27) return;
        if (k == '\r' && !info) detail = !detail;
        if (detail && (k == DOWN || k == RIGHT || k == UP || k == LEFT)) {
            offset += k == DOWN ? 1 : k == UP ? -1 : k == RIGHT ? 16 : -16;
            if (offset+16 > lines) offset = lines-16;
            if (offset < 0) offset = 0;
        }
        if (k == 's' && !saved && !info) { save = true; detail = false; }
        if (k == 'p') power(RB_POWER_OFF);
        if (k == 'r') power(RB_AUTOBOOT);
    }
}

bool ui_test_cancel(void)
{
    if (tty < 0) return false;
    int c = byte(0);
    if (c == 27) {
        int next = byte(40);
        if (next == -1) return true;
        if (next == '[') {
            for (int i = 0; i < 8; i++) {
                int ch = byte(10);
                if (ch < 0 || (ch >= 0x40 && ch <= 0x7e)) break;
            }
        }
        return false;
    }
    return c == 'q' || c == 'Q';
}
