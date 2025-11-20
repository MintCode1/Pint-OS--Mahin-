#include "vm/pidir_info_shim.h"
#include "vm/spt.h"
#include "threads/vaddr.h"

/* These functions provide a compatibility shim so that frametable.c
   can use pagedir_get_info/pagedir_set_info while the actual storage
   is managed by the SPT (Supplemental Page Table). This avoids
   duplicating page metadata storage. */

struct page_info *
pagedir_get_info (uint32_t *pd, const void *upage)
{
  void *page = pg_round_down ((void *) upage);
  return spt_get (pd, page);
}

void
pagedir_set_info (uint32_t *pd, const void *upage, struct page_info *info)
{
  void *page = pg_round_down ((void *) upage);
  spt_set (pd, page, info);
}
