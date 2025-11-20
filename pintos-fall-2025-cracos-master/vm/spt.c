#include "vm/spt.h"

#include "lib/kernel/hash.h"
#include "threads/synch.h"
#include "threads/malloc.h" /* malloc/calloc/free */
#include <stdbool.h>
#include <stdint.h>

/* Per-page supplemental entry keyed by (pd, upage). */
struct spt_entry
{
  uint32_t *pd;           /* page directory this belongs to */
  const void *upage;      /* user virtual page (rounded down) */
  struct page_info *info; /* your VM’s metadata for this page */
  struct hash_elem elem;
};

/* Global SPT table (coarse-grained lock). */
static struct hash spt_global;
static struct lock spt_lock;
static bool spt_inited;

/* ---- local helpers ---- */
static unsigned spt_hash(const struct hash_elem *e, void *aux);
static bool spt_less(const struct hash_elem *a,
                     const struct hash_elem *b, void *aux);

struct spt_entry *spt_find(uint32_t *pd, const void *upage);

/* Hash by (pd, upage). */
static unsigned
spt_hash(const struct hash_elem *e, void *aux)
{
  (void)aux;
  const struct spt_entry *x = hash_entry(e, struct spt_entry, elem);
  uintptr_t pdv = (uintptr_t)x->pd;
  uintptr_t upv = (uintptr_t)x->upage;

  unsigned h = 0;
  h ^= hash_bytes(&pdv, sizeof pdv);
  h ^= hash_bytes(&upv, sizeof upv);
  return h;
}

/* Order by (pd, upage). */
static bool
spt_less(const struct hash_elem *a, const struct hash_elem *b, void *aux)
{
  (void)aux;
  const struct spt_entry *x = hash_entry(a, struct spt_entry, elem);
  const struct spt_entry *y = hash_entry(b, struct spt_entry, elem);

  if (x->pd != y->pd)
    return (uintptr_t)x->pd < (uintptr_t)y->pd;
  return (uintptr_t)x->upage < (uintptr_t)y->upage;
}

void spt_init_global(void)
{
  if (!spt_inited)
  {
    hash_init(&spt_global, spt_hash, spt_less, NULL);
    lock_init(&spt_lock);
    spt_inited = true;
  }
}

struct spt_entry *
spt_find(uint32_t *pd, const void *upage)
{
  struct spt_entry key;
  key.pd = pd;
  key.upage = upage;
  /* key.elem is unused as a key—hash_find only uses its address. */
  struct hash_elem *e = hash_find(&spt_global, &key.elem);
  return e ? hash_entry(e, struct spt_entry, elem) : NULL;
}

struct page_info *
spt_get(uint32_t *pd, const void *upage)
{
  if (!spt_inited)
    return NULL;

  lock_acquire(&spt_lock);
  struct spt_entry *e = spt_find(pd, upage);
  struct page_info *ret = e ? e->info : NULL;
  lock_release(&spt_lock);

  return ret;
}

void spt_set(uint32_t *pd, const void *upage, struct page_info *info)
{
  spt_init_global();
  lock_acquire(&spt_lock);

  struct spt_entry *e = spt_find(pd, upage);

  if (info == NULL)
  {
    if (e != NULL)
    {
      hash_delete(&spt_global, &e->elem);
      free(e);
    }
  }
  else
  {
    if (e == NULL)
    {
      e = (struct spt_entry *)calloc(1, sizeof *e);
      e->pd = pd;
      e->upage = upage;
      e->info = NULL; /* set below */
      hash_insert(&spt_global, &e->elem);
    }
    e->info = info;
  }

  lock_release(&spt_lock);
}

bool spt_next_page(uint32_t *pd, const void **upage_out)
{
  if (upage_out == NULL || !spt_inited)
    return false;

  bool found = false;
  *upage_out = NULL;

  lock_acquire(&spt_lock);
  struct hash_iterator it;
  hash_first(&it, &spt_global);
  while (hash_next(&it))
  {
    struct spt_entry *e = hash_entry(hash_cur(&it), struct spt_entry, elem);
    if (e->pd == pd)
    {
      *upage_out = e->upage;
      found = true;
      break;
    }
  }
  lock_release(&spt_lock);

  return found;
}

/* Remove all entries for a given page directory. */
void spt_forget_pd(uint32_t *pd)
{
  if (!spt_inited)
    return;

  lock_acquire(&spt_lock);

  /* Iterate and delete one by one. Since we restart iteration after each
     delete, this is safe but potentially slower. Acceptable for cleanup. */
  bool found;
  do
  {
    found = false;
    struct hash_iterator it;
    hash_first(&it, &spt_global);
    while (hash_next(&it))
    {
      struct spt_entry *e = hash_entry(hash_cur(&it), struct spt_entry, elem);
      if (e->pd == pd)
      {
        hash_delete(&spt_global, &e->elem);
        free(e);
        found = true;
        break; /* Restart iteration. */
      }
    }
  } while (found);

  lock_release(&spt_lock);
}
