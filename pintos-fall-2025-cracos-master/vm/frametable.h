#ifndef VM_FRAMETABLE_H
#define VM_FRAMETABLE_H

#include <stdbool.h>
#include <stdint.h>

bool frametable_lock_frame  (uint32_t *pd, void *upage, bool write);
void frametable_unlock_frame(uint32_t *pd, void *upage);

bool frametable_lock_buffer(uint32_t *pd, void *buffer, size_t size, bool write);
void frametable_unlock_buffer(uint32_t *pd, void *buffer, size_t size);

bool frametable_load_frame  (uint32_t *pd, void *upage, bool write);
void frametable_unload_frame(uint32_t *pd, void *upage);

void frametable_init(void);

#endif /* VM_FRAMETABLE_H */
