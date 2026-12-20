#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define DIAG_VERSION "2.0.0"
#define SESSION_ARG "diag.session="
#define SESSION_JSON_START "{\n  \"engine\": \"uefi-memtest-v" DIAG_VERSION "\",\n  \"session_id\": \""
#define SESSION_VERDICT "\",\n  \"verdict\": \""
#define SESSION_MAX_JSON (512u * 1024u)

/* The loader passes this summary as ASCII, never as a pointer or raw struct.
 * Slot zero means there is no verified JSON on the USB. */
struct boot_session {
    char id[33], verdict[16];
    unsigned slot;
    uint32_t crc;
    uint64_t tested, eligible, errors;
    unsigned passes;
    bool verified;
};

/* Detect accidental corruption of the exact exported bytes. Not authentication. */
static inline uint32_t session_crc(const char *data, size_t n)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < n; ++i) {
        crc ^= (uint8_t)data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}
