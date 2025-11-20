#ifndef VM_PIDIR_INFO_SHIM_H
#define VM_PIDIR_INFO_SHIM_H

#include <stdint.h>

struct page_info;

/* Look up per-(pd, upage) metadata; returns NULL if none. */
struct page_info *pagedir_get_info(uint32_t *pd, const void *upage);

/* Set per-(pd, upage) metadata (info may be NULL to clear). */
void pagedir_set_info(uint32_t *pd, const void *upage, struct page_info *info);

#endif /* VM_PIDIR_INFO_SHIM_H */
