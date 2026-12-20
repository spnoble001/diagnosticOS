#include "engine.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool number(const char *str, unsigned base, uint64_t max, uint64_t *out)
{
    const char *digits = base == 16 ? "0123456789abcdef" : "0123456789";
    if (!str || !*str || str[strspn(str, digits)]) return false;
    errno = 0;
    uintmax_t n = strtoumax(str, NULL, base);
    if (errno || n > max) return false;
    *out = n;
    return true;
}

bool session_parse(struct boot_session *out, const char *cmdline)
{
    *out = (struct boot_session){ .verdict = "INVALID" };
    const char *arg = NULL;
    for (const char *p = cmdline; *p; ) {
        p += strspn(p, " \t\r\n");
        if (!strncmp(p, SESSION_ARG, sizeof SESSION_ARG - 1)) {
            if (arg) return false;
            arg = p + sizeof SESSION_ARG - 1;
        }
        p += strcspn(p, " \t\r\n");
    }
    if (!arg) return false;
    char buf[192];
    size_t n = strcspn(arg, " \t\r\n");
    if (n >= sizeof buf) return false;
    memcpy(buf, arg, n);
    buf[n] = 0;
    char *p = buf, *f[8];
    for (unsigned i = 0; i < 8; i++)
        if (!(f[i] = strsep(&p, ":"))) return false;
    struct boot_session s = {0};
    uint64_t slot, crc, passes;
    if (p || strlen(f[0]) != 32 || strspn(f[0], "0123456789abcdef") != 32 ||
        !number(f[2], 10, 999, &slot) || strlen(f[3]) != 8 ||
        !number(f[3], 16, UINT32_MAX, &crc) || (!slot && crc) ||
        !number(f[4], 10, UINT64_MAX, &s.tested) ||
        !number(f[5], 10, UINT64_MAX, &s.eligible) || s.tested > s.eligible ||
        !number(f[6], 10, UINT64_MAX, &s.errors) ||
        !number(f[7], 10, UINT32_MAX, &passes)) return false;
    if (!strcmp(f[1], "SKIPPED")) {
        if (slot || s.eligible || s.errors || passes) return false;
    } else if (!strcmp(f[1], "PASS")) {
        if (s.errors || !passes || !s.eligible || s.tested != s.eligible) return false;
    } else if (!strcmp(f[1], "FAIL")) {
        if (!s.errors) return false;
    } else if (strcmp(f[1], "INCOMPLETE") || s.errors) return false;
    strcpy(s.id, f[0]);
    strcpy(s.verdict, f[1]);
    s.slot = (unsigned)slot;
    s.crc = (uint32_t)crc;
    s.passes = (unsigned)passes;
    *out = s;
    return true;
}

bool session_matches(const struct boot_session *s, const char *json, size_t len)
{
    if (!s->slot || !json || !len || len > SESSION_MAX_JSON ||
        session_crc(json, len) != s->crc) return false;
    char prefix[192];
    int n = snprintf(prefix, sizeof prefix, SESSION_JSON_START "%s" SESSION_VERDICT "%s\",\n",
                     s->id, s->verdict);
    return n > 0 && (size_t)n < sizeof prefix && len >= (size_t)n &&
           !memcmp(json, prefix, (size_t)n);
}

const char *session_evidence(const struct boot_session *s)
{
    if (!s->verdict[0]) return "HOST";
    if (!strcmp(s->verdict, "INVALID")) return "INVALID_HANDOFF";
    if (!strcmp(s->verdict, "SKIPPED")) return "NOT_RUN";
    if (!s->slot) return "NOT_SAVED";
    return s->verified ? "VERIFIED" : "UNVERIFIED";
}

void merge_memory(struct assessment *a, enum status quick)
{
    const struct boot_session *s = &a->boot;
    a->linux_memory = quick;
    if (quick == FAIL || !strcmp(s->verdict, "FAIL")) a->memory = FAIL;
    else if (!*s->verdict || !strcmp(s->verdict, "SKIPPED")) a->memory = quick;
    else if (!s->verified || strcmp(s->verdict, "PASS")) a->memory = UNAVAILABLE;
    else a->memory = quick;
}

const char *memory_result(const struct assessment *a)
{
    if (a->memory == FAIL) return "FAIL";
    if (a->memory == PASS)
        return !strcmp(a->boot.verdict, "SKIPPED") ? "PASS_LIMITED" : "PASS";
    if (*a->boot.verdict && strcmp(a->boot.verdict, "SKIPPED") &&
        (!a->boot.verified || strcmp(a->boot.verdict, "PASS"))) return "INCOMPLETE";
    return status_name(a->memory);
}
