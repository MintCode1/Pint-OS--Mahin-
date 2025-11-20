#ifndef VM_SPT_H
#define VM_SPT_H

#include <stdbool.h>
#include <stdint.h>
#include "vm/pageinfo.h"

/* Global supplemental page table API (keyed by (pd, upage)). */
void spt_init_global(void);
struct page_info *spt_get(uint32_t *pd, const void *upage);
void spt_set(uint32_t *pd, const void *upage,
             struct page_info *info);
void spt_forget_pd(uint32_t *pd);
struct spt_entry *spt_find(uint32_t *pd, const void *upage);
bool spt_next_page(uint32_t *pd, const void **upage_out);

#endif /* VM_SPT_H */
