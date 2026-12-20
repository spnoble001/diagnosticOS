#include "output.h"
#include "profile.h"
#include <inttypes.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool copy_field(char *dst, size_t cap, const char *src, size_t len)
{
    if (!len || len >= cap) return false;
    memcpy(dst, src, len);
    dst[len] = 0;
    return true;
}

static bool parse_u64_field(const char *src, size_t len, uint64_t *out)
{
    char buf[32];
    if (!copy_field(buf, sizeof buf, src, len)) return false;
    char *end = NULL;
    if (strspn(buf, "0123456789") != len) return false;
    errno = 0;
    unsigned long long v = strtoull(buf, &end, 10);
    if (errno || !end || *end != 0) return false;
    *out = (uint64_t)v;
    return true;
}

bool profile_parse_line(const char *line, struct ref_profile *out)
{
    if (!line || !out) return false;
    while (*line == ' ' || *line == '\t') ++line;
    if (*line == 0 || *line == '#' || *line == '\r' || *line == '\n')
        return false;

    const char *fields[15];
    size_t lens[15];
    const char *p = line;
    for (int i = 0; i < 15; ++i) {
        fields[i] = p;
        const char *sep = strchr(p, '\t');
        if (i < 14) {
            if (!sep) return false;
            lens[i] = (size_t)(sep - p);
            p = sep + 1;
        } else {
            if (sep) return false; /* extra columns */
            lens[i] = strcspn(p, "\r\n");
        }
    }

    struct ref_profile tmp = {0};
    uint64_t min_w = 0, dur = 0, samples = 0, p10r = 0, p50r = 0;
    if (!copy_field(tmp.id, sizeof tmp.id, fields[0], lens[0]) ||
        !copy_field(tmp.bench_version, sizeof tmp.bench_version, fields[1], lens[1]) ||
        !copy_field(tmp.cpu_substr, sizeof tmp.cpu_substr, fields[2], lens[2]) ||
        !copy_field(tmp.vendor_substr, sizeof tmp.vendor_substr, fields[3], lens[3]) ||
        !copy_field(tmp.board_substr, sizeof tmp.board_substr, fields[4], lens[4]) ||
        !copy_field(tmp.ac_state, sizeof tmp.ac_state, fields[5], lens[5]) ||
        !parse_u64_field(fields[6], lens[6], &min_w) ||
        !parse_u64_field(fields[7], lens[7], &dur) ||
        !parse_u64_field(fields[8], lens[8], &samples) ||
        !copy_field(tmp.provenance, sizeof tmp.provenance, fields[9], lens[9]) ||
        !parse_u64_field(fields[10], lens[10], &tmp.p10_sustained) ||
        !parse_u64_field(fields[11], lens[11], &tmp.p50_sustained) ||
        !parse_u64_field(fields[12], lens[12], &tmp.p90_sustained) ||
        !parse_u64_field(fields[13], lens[13], &p10r) ||
        !parse_u64_field(fields[14], lens[14], &p50r))
        return false;

    if (strcmp(tmp.ac_state, "ac") && strcmp(tmp.ac_state, "battery") &&
        strcmp(tmp.ac_state, "any"))
        return false;
    if (min_w > 64 || dur > 300 || samples > UINT_MAX || p50r > UINT_MAX ||
        !min_w || !dur || !tmp.p10_sustained ||
        tmp.p10_sustained > tmp.p50_sustained ||
        tmp.p50_sustained > tmp.p90_sustained ||
        p10r > p50r)
        return false;

    tmp.workers = (unsigned)min_w;
    tmp.duration_s = (unsigned)dur;
    tmp.sample_count = (unsigned)samples;
    tmp.p10_retention = (unsigned)p10r;
    tmp.p50_retention = (unsigned)p50r;
    *out = tmp;
    return true;
}

size_t profile_load_file(const char *path, struct ref_profile *out, size_t max_count)
{
    if (!path || !out || !max_count) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    size_t count = 0;
    while (count < max_count && fgets(line, sizeof line, f)) {
        if (profile_parse_line(line, &out[count]))
            ++count;
    }
    fclose(f);
    return count;
}

static bool match_substr(const char *pattern, const char *value)
{
    if (!strcmp(pattern, "*")) return true;
    if (!value || !*value) return false;
    return strstr(value, pattern) != NULL;
}

static bool match_ac(const char *ac_rule, int ac_state)
{
    if (!strcmp(ac_rule, "any")) return true;
    if (ac_state == 1) return !strcmp(ac_rule, "ac");
    if (ac_state == 0) return !strcmp(ac_rule, "battery");
    return false; /* Unknown AC state only matches "any". */
}

const struct ref_profile *profile_match(const struct ref_profile *profiles, size_t count,
                                        const struct bench_context *ctx)
{
    if (!profiles || !ctx || !ctx->bench_version || !ctx->cpu_model) return NULL;
    for (size_t i = 0; i < count; ++i) {
        const struct ref_profile *p = &profiles[i];
        if (p->sample_count < 5) continue; /* Reject under-sampled profiles. */
        if (strcmp(p->bench_version, ctx->bench_version)) continue;
        if (!match_substr(p->cpu_substr, ctx->cpu_model)) continue;
        if (!match_substr(p->vendor_substr, ctx->vendor)) continue;
        if (!match_substr(p->board_substr, ctx->board)) continue;
        if (!match_ac(p->ac_state, ctx->ac_state)) continue;
        if (ctx->workers != p->workers || ctx->duration_s != p->duration_s) continue;
        return p;
    }
    return NULL;
}

enum status profile_eval_perf(const struct ref_profile *p, uint64_t sustained_rate,
                              unsigned retention_pct, bool has_retention)
{
    if (!p || !sustained_rate) return UNAVAILABLE;
    if (sustained_rate < p->p10_sustained) return WARN;
    if (has_retention && p->p10_retention > 0 && retention_pct < p->p10_retention)
        return WARN;
    return PASS;
}

enum status profile_compare_and_report(const char *path, const struct bench_context *ctx)
{
    struct ref_profile profiles[MAX_REF_PROFILES];
    size_t loaded = profile_load_file(path, profiles, MAX_REF_PROFILES);
    if (!loaded) {
        report("Baseline comparison: N/A (no validated offline reference profiles in %s)\n",
               path ? path : "none");
        return UNAVAILABLE;
    }
    const struct ref_profile *m = profile_match(profiles, loaded, ctx);
    if (!m) {
        report("Baseline comparison: N/A (no matching validated profile among %zu loaded)\n",
               loaded);
        return UNAVAILABLE;
    }
    enum status st = profile_eval_perf(m, ctx->sustained_rate,
                                       ctx->retention_pct, ctx->has_retention);
    report("Baseline comparison %s | profile=%s n=%u source=%s | "
           "sustained=%" PRIu64 " (p10=%" PRIu64 " p50=%" PRIu64 " p90=%" PRIu64 ") "
           "retention_p10=%u%%\n",
           status_name(st), m->id, m->sample_count, m->provenance,
           ctx->sustained_rate, m->p10_sustained, m->p50_sustained, m->p90_sustained,
           m->p10_retention);
    return st;
}
