#ifndef VM_GROWSTACK_H
#define VM_GROWSTACK_H

#include <stdbool.h>
#include <stdint.h>

/* Returns true if a fault on vaddr near esp should be treated as stack growth. */
bool is_stack_access (const void *vaddr, const void *esp);

/* If a user program page faults on an address that might be a stack access,
   grow the stack by installing a zero page into the SPT so the frame can be
   demand-allocated on the next access. */
void maybe_grow_stack (uint32_t *pd, const void *vaddr, const void *esp);

#endif /* VM_GROWSTACK_H */
