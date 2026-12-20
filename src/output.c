#include "output.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int serial = -1;
static bool ttys0_console;
static bool hide_console;

void report_hide_console(void)
{
    hide_console = true;
}
static char *capture_buf = NULL;
static size_t capture_len = 0;
static size_t capture_cap = 0;
static bool capture_truncated = false;

bool report_buffer_complete(const char **data, size_t *len)
{
    if (data) *data = capture_buf ? capture_buf : "";
    if (len) *len = capture_len;
    return !capture_truncated && capture_len > 0;
}

static void capture_append(const char *line, size_t len)
{
    if (capture_truncated) return;
    if (capture_len + len + 1 > capture_cap) {
        size_t next = capture_cap ? capture_cap * 2 : 65536;
        while (next < capture_len + len + 1) next *= 2;
        if (next > 1024 * 1024) {
            capture_truncated = true;
            return;
        }
        char *tmp = realloc(capture_buf, next);
        if (!tmp) {
            capture_truncated = true;
            return;
        }
        capture_buf = tmp;
        capture_cap = next;
    }
    memcpy(capture_buf + capture_len, line, len);
    capture_len += len;
    capture_buf[capture_len] = 0;
}

static int console_is_ttys0(void)
{
    FILE *f = fopen("/sys/class/tty/console/active", "r");
    if (!f)
        return 0;
    char buf[128];
    int match = 0;
    if (fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\r\n")] = 0;
        char *last = strrchr(buf, ' ');
        const char *primary = last ? last + 1 : buf;
        match = !strcmp(primary, "ttyS0");
    }
    fclose(f);
    return match;
}

void enable_serial(void)
{
    if (console_is_ttys0()) {
        ttys0_console = true;
        return;
    }
    serial = open("/dev/ttyS0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
}

static void write_serial(const char *buf, size_t len)
{
    if (serial < 0)
        return;
    size_t off = 0;
    int retries = 0;
    while (off < len) {
        ssize_t n = write(serial, buf + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            retries = 0;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && retries < 20) {
            ++retries;
            usleep(1000);
        } else {
            break;
        }
    }
}

void report(const char *fmt, ...)
{
    char line[1024];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    if (n <= 0)
        return;
    if ((size_t)n >= sizeof line) capture_truncated = true;
    size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
    capture_append(line, len);
    if (!hide_console || ttys0_console) fputs(line, stdout);
    write_serial(line, len);
}

void report_reset(void)
{
    capture_len = 0;
    capture_truncated = false;
    if (capture_buf) capture_buf[0] = 0;
}
