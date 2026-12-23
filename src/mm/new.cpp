#include "mm/heap.h"

void *operator new(size_t size) {
    return kmalloc(size ? size : 1);
}

void *operator new[](size_t size) {
    return kmalloc(size ? size : 1);
}

void operator delete(void *ptr) noexcept {
    kfree(ptr);
}

void operator delete[](void *ptr) noexcept {
    kfree(ptr);
}

void operator delete(void *ptr, size_t size) noexcept {
    (void)size;
    kfree(ptr);
}

void operator delete[](void *ptr, size_t size) noexcept {
    (void)size;
    kfree(ptr);
}
