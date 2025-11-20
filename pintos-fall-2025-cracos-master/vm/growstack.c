#include "vm/growstack.h"
#include "threads/vaddr.h"
#include "threads/thread.h"
#include "vm/pageinfo.h"
#include "vm/frametable.h"
#include "vm/spt.h"
#include <debug.h>
#include <stddef.h>
#include <stdint.h>

/* If pageinfo_create_zero() is not in vm/pageinfo.h in your tree, keep this
   forward declaration so we compile. Remove it if your header already declares it. */
struct page_info *pageinfo_create_zero (void *upage);

/* Keep at least 256KB gap below PHYS_BASE reserved for kernel stacks etc. */
#define STACK_GUARD_BYTES (PGSIZE * 64)

/* Pintos heuristic: allow growth when the fault is close to esp (push/pushl),
   or above esp (alloca-like). Allow faults 4-32 bytes below esp (for PUSH),
   and also allow any fault at or above esp within the valid stack region. */
bool
is_stack_access (const void *vaddr, const void *esp)
{
  const uint8_t *top    = (const uint8_t *) PHYS_BASE;
  const uint8_t *bottom = top - STACK_GUARD_BYTES;
  const uint8_t *va     = (const uint8_t *) vaddr;
  const uint8_t *sp     = (const uint8_t *) esp;

  /* Check if address is within the valid stack region. */
  if (va < bottom || va >= top)
    return false;

  /* Allow access at or above esp (normal stack use). */
  if (va >= sp)
    return true;

  /* Allow access within 32 bytes below esp (for PUSH/PUSHA). */
  if (va >= sp - 32)
    return true;

  /* Reject access too far below esp. */
  return false;
}

void
maybe_grow_stack (uint32_t *pd, const void *vaddr, const void *esp)
{
  if (pd == NULL || vaddr == NULL || esp == NULL) return;

  if (!is_stack_access (vaddr, esp)) return;

  void *upage = pg_round_down ((void *) vaddr);

  /* If something already claims this page, we're done. */
  struct page_info *pi = spt_get (pd, upage);
  if (pi != NULL) return;

  /* New zero-filled anonymous page; frame will be allocated on-demand. */
  pi = pageinfo_create_zero (upage);
  if (pi == NULL) return;

  spt_set (pd, upage, pi);
  /* No frame allocation here; frametable_load_frame() will do it on PF. */
}
