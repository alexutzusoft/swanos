#include "kernel/swanos.h"

// Non-const external pointer table emits genuine DIR64 base relocations in
// .reloc so UEFI image relocation is exercised on every boot.
extern "C" const char *k_cxx_report_labels[4] = {
    "cxx: C/C++ runtime online\n",
    "cxx: free=",
    " mapped=",
    "\n",
};

namespace {

class RuntimeReport {
public:
    constexpr RuntimeReport(uint64_t free_pages, uint64_t mapped_pages)
        : free_pages_(free_pages), mapped_pages_(mapped_pages) {}

    void log(const char *const *labels) const {
        serial_write_str(labels[0]);
        serial_write_str(labels[1]);
        serial_write_hex64(free_pages_);
        serial_write_str(labels[2]);
        serial_write_hex64(mapped_pages_);
        serial_write_str(labels[3]);
    }

private:
    uint64_t free_pages_;
    uint64_t mapped_pages_;
};

} // namespace

extern "C" void kernel_c_init(void) {
    const RuntimeReport report(pmm_get_free_pages(), vmm_get_mapped_pages());
    report.log(k_cxx_report_labels);
}
