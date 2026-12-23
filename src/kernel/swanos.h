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

/* Physical Memory Manager (PMM) */
uint64_t pmm_get_total_pages(void);
uint64_t pmm_get_free_pages(void);
uint64_t pmm_get_used_pages(void);
uint64_t pmm_alloc_page(void);
void     pmm_free_page(uint64_t phys_addr);

/* Page size and VMM leaf PTE flag constants */
#define SWANOS_PAGE_SIZE 0x1000ULL
#define VMM_PTE_PRESENT  (1ULL << 0)
#define VMM_PTE_WRITABLE (1ULL << 1)

/* Virtual Memory Manager (VMM) */
uint64_t vmm_get_pml4(void);
uint64_t vmm_get_pt_pages(void);
uint64_t vmm_get_mapped_pages(void);
uint64_t vmm_virt_to_phys(uint64_t virt);
uint32_t vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags);
uint32_t vmm_unmap_page(uint64_t virt);

/* Framebuffer dimensions */
uint32_t fb_get_width(void);
uint32_t fb_get_height(void);

/* Freestanding C/C++ entry hooks called from kernel.asm */
void kernel_c_init(void);
void kernel_c_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_H */
