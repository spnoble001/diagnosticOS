#pragma once
#include <stdbool.h>
#include <stddef.h>
void enable_serial(void);
void report(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool report_buffer_complete(const char **data, size_t *len);
void report_reset(void);
void report_hide_console(void);
