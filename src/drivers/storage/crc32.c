#include "drivers/storage/crc32.h"

static uint32_t g_ieee_table[256];
static uint32_t g_crc32c_table[256];
static int      g_tables_ready = 0;

static void init_table(uint32_t table[256], uint32_t poly) {
    for (uint32_t i = 0; i < 256U; ++i) {
        uint32_t c = i;
        for (int b = 0; b < 8; ++b) {
            if (c & 1U) {
                c = poly ^ (c >> 1);
            } else {
                c >>= 1;
            }
        }
        table[i] = c;
    }
}

static void ensure_tables(void) {
    if (!g_tables_ready) {
        init_table(g_ieee_table, 0xEDB88320U);
        init_table(g_crc32c_table, 0x82F63B78U);
        g_tables_ready = 1;
    }
}

uint32_t crc32_ieee_update(uint32_t crc, const void *data, size_t len) {
    ensure_tables();
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = crc;
    for (size_t i = 0; i < len; ++i) {
        c = g_ieee_table[(c ^ p[i]) & 0xFFU] ^ (c >> 8);
    }
    return c;
}

uint32_t crc32_ieee(const void *data, size_t len) {
    return crc32_ieee_update(0xFFFFFFFFU, data, len) ^ 0xFFFFFFFFU;
}

uint32_t crc32c_update(uint32_t crc, const void *data, size_t len) {
    ensure_tables();
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = crc;
    for (size_t i = 0; i < len; ++i) {
        c = g_crc32c_table[(c ^ p[i]) & 0xFFU] ^ (c >> 8);
    }
    return c;
}

uint32_t crc32c(const void *data, size_t len) {
    return crc32c_update(0xFFFFFFFFU, data, len) ^ 0xFFFFFFFFU;
}
