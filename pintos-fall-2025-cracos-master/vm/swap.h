#ifndef VM_SWAP_H
#define VM_SWAP_H

#include "devices/block.h"

/* Initializes the swap subsystem. Safe to call even if no swap device
   is present (functions will no-op / fail gracefully). */
void swap_init (void);

/* Writes one page from KPAGE to swap.
   Returns the FIRST sector of the reserved swap slot on success,
   or (block_sector_t) -1 on failure (e.g., no swap device or no space). */
block_sector_t swap_write (void *kpage);

/* Reads one page from swap slot identified by FIRST sector SECTOR
   into KPAGE. Does NOT free the slot; caller should call swap_release. */
void swap_read (block_sector_t sector, void *kpage);

/* Releases (frees) the swap slot identified by FIRST sector SECTOR. */
void swap_release (block_sector_t sector);

#endif /* VM_SWAP_H */
