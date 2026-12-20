#include "efi.h"

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else if (d > s) {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        ++x;
        ++y;
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) {
        ++a;
        ++b;
        --n;
    }
    if (!n) return 0;
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

void sb_init(struct strbuf *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->len = 0;
    sb->cap = cap;
    sb->overflow = false;
    if (cap) buf[0] = 0;
}

void sb_putc(struct strbuf *sb, char c)
{
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = 0;
    } else {
        sb->overflow = true;
    }
}

void sb_puts(struct strbuf *sb, const char *s)
{
    if (!s) return;
    while (*s) sb_putc(sb, *s++);
}

void sb_put_u64(struct strbuf *sb, uint64_t v)
{
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v);
    while (n--) sb_putc(sb, tmp[n]);
}

void sb_put_hex64(struct strbuf *sb, uint64_t v, unsigned digits)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = (int)digits - 1; i >= 0; --i) {
        unsigned shift = (unsigned)i * 4u;
        sb_putc(sb, hex[(v >> shift) & 0xFu]);
    }
}

void sb_put_json_escaped(struct strbuf *sb, const char *s)
{
    if (!s) return;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c == '"' || c == '\\') {
            sb_putc(sb, '\\');
            sb_putc(sb, (char)c);
        } else if (c >= 0x20 && c < 0x7f) {
            sb_putc(sb, (char)c);
        } else {
            sb_putc(sb, ' ');
        }
    }
}
