#ifndef SWANOS_STORAGE_CRC32_H
#define SWANOS_STORAGE_CRC32_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IEEE 802.3 CRC32 (polynomial 0xEDB88320 reflected) — used by GPT headers/entries. */
uint32_t crc32_ieee_update(uint32_t crc, const void *data, size_t len);
uint32_t crc32_ieee(const void *data, size_t len);

/* CRC32C Castagnoli (polynomial 0x82F63B78 reflected) — used by SwanFS v1 & WAL. */
uint32_t crc32c_update(uint32_t crc, const void *data, size_t len);
uint32_t crc32c(const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_CRC32_H */
