#ifndef SWANOS_H
#define SWANOS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Serial driver (COM1, 115200 8N1) */
void serial_write_str(const char *str);
void serial_write_hex64(uint64_t value);

/* Boot metadata */
uint64_t boot_get_acpi_rsdp(void);

/* Physical Memory Manager (PMM) */
uint64_t pmm_get_total_pages(void);
uint64_t pmm_get_free_pages(void);
uint64_t pmm_get_used_pages(void);
uint64_t pmm_alloc_page(void);
uint64_t pmm_alloc_page_below(uint64_t max_phys_exclusive);
void     pmm_free_page(uint64_t phys_addr);

/* Page size and VMM leaf PTE flag constants */
#define SWANOS_PAGE_SIZE 0x1000ULL
#define VMM_PTE_PRESENT  (1ULL << 0)
#define VMM_PTE_WRITABLE (1ULL << 1)
#define VMM_PTE_PWT      (1ULL << 3)
#define VMM_PTE_PCD      (1ULL << 4)

/* Virtual Memory Manager (VMM) */
uint64_t vmm_get_pml4(void);
uint64_t vmm_get_pt_pages(void);
uint64_t vmm_get_mapped_pages(void);
uint64_t vmm_virt_to_phys(uint64_t virt);
uint32_t vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags);
uint32_t vmm_unmap_page(uint64_t virt);

/* GOP pixel format constants (matches src/boot/efi_defs.inc) */
#define SWANOS_GOP_FMT_RGBX 0U
#define SWANOS_GOP_FMT_BGRX 1U

/* Framebuffer accessors */
uint32_t fb_get_width(void);
uint32_t fb_get_height(void);
uint64_t fb_get_front(void);
uint64_t fb_get_backbuf(void);
uint32_t fb_get_ppsl(void);
uint32_t fb_get_pixel_format(void);

/* 8x8 ASCII bitmap font (0x20..0x7E, bit 0 = leftmost pixel) */
extern const uint8_t font_8x8[];

/* Freestanding C/C++ entry hooks called from kernel.asm */
void kernel_c_init(void);
void kernel_c_poll(void);
void kernel_c_render(void);
int  gui_is_active(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_H */
