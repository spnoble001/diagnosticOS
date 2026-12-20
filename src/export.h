#pragma once
#include "engine.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DIAG_REPORTS_PARTUUID "d1a60500-0000-4000-8000-000000000001"

extern const uint8_t DIAG_REPORTS_GPT_GUID[16];

const char *classify_disposition(const struct assessment *a);
void sanitize_filename(const char *src, char *dst, size_t cap);
void json_escape(const char *src, char *dst, size_t cap);
size_t format_assessment_json(const struct assessment *a, const char *os_version,
                              const char *kernel, const char *vendor,
                              const char *model, const char *board,
                              const char *bios, const char *serial,
                              const char *cpu_model, char *out, size_t cap);
unsigned gpt_find_part_num(const uint8_t *disk_head, size_t len,
                           const uint8_t target_guid[16]);
bool is_diag_usb_disk(const char *block_name);
bool find_diag_esp_partition(char *dev_out, size_t cap);
bool export_write_and_verify(const char *path, const char *data, size_t len);
bool export_assessment_json_file(const struct assessment *a, const char *path);
bool export_report_to_usb(const struct assessment *a, char *written_name, size_t cap);
