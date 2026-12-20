#pragma once
#include <stdbool.h>
#include "session.h"
#include "integrity.h"
#include <stddef.h>
#include <stdint.h>

#include "storage.h"
#include "telemetry.h"
#include "events.h"
#include "pcie.h"
#include "periph.h"
#include "interactive.h"
#include "correlate.h"
#include "decision.h"
struct summary {
    unsigned passes, warnings, failures, missing;
    bool memory_failed;
};
struct assessment {
    struct cpu_report integrity;
    struct storage_report drives;
    struct telemetry trace;
    struct pcie_report bus;
    struct periph_report periph;
    struct interactive_report interactive;
    struct event_log events;
    struct correlation_report corr;
    struct decision_report decision;
    struct boot_session boot;
    enum status linux_memory;
    enum status cpu;
    enum status memory;
    enum status storage;
    enum status battery;
    enum status thermal;
    enum status performance;
    enum status pcie;
    enum status corporate;
    unsigned bench_workers;
    unsigned bench_duration_s;
    uint64_t elapsed_ms;
    bool bench_complete;
    bool thermal_aborted;
    uint64_t bench_sustained_rate;
    unsigned bench_retention_pct;
    bool bench_has_retention;
    int bench_ac_state;
    bool has_temp_sensor;
    int64_t peak_temp_mc;
};
struct summary coverage(const struct assessment *a);
void assessment_init(struct assessment *a);
void record(struct summary *s, enum status result);
unsigned score(const struct summary *s);
const char *verdict(const struct summary *s);
const char *status_name(enum status result);
enum status cpu_check(void);
enum status nvme_health(const uint8_t *log, size_t len);
enum status ata_health(const uint8_t *data, size_t len, bool threshold_exceeded);
int express_run(struct summary *out, struct assessment *a);
int express(void);
bool session_parse(struct boot_session *out, const char *cmdline);
bool session_matches(const struct boot_session *s, const char *json, size_t len);
void session_load(struct boot_session *s);
const char *session_evidence(const struct boot_session *s);
void merge_memory(struct assessment *a, enum status quick);
const char *memory_result(const struct assessment *a);
enum status cpu_integrity(struct cpu_report *r, unsigned seconds);
