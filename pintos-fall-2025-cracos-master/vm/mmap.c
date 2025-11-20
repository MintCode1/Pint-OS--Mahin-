#include "vm/mmap.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "lib/round.h"          /* DIV_ROUND_UP */
#include "filesys/file.h"
#include "vm/spt.h"
#include "vm/frametable.h"
#include "userprog/pagedir.h"

#include <debug.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Provided by user-space fd table (usually in userprog/). */
extern struct file *process_get_file (int fd);

/* Helpers local to this module. */
static int  allocate_md_slot (void);
static bool page_already_mapped (uint32_t *pd, const void *upage);

/* Map fd at addr; returns mapping id >=0 or -1 on failure. */
int
mmap (int fd, void *addr)
{
  /* Pintos spec: addr must be non-NULL and page-aligned. */
  if (addr == NULL || pg_ofs (addr) != 0)
    return -1;

  /* Get process file and reopen so mapping owns a handle. */
  struct file *f = process_get_file (fd);
  if (f == NULL) return -1;

  f = file_reopen (f);
  if (f == NULL) return -1;

  off_t len = file_length (f);
  if (len <= 0) { file_close (f); return -1; }

  struct thread *t = thread_current ();

  /* Ensure the target range is not already mapped. */
  size_t npages = (size_t) DIV_ROUND_UP ((size_t) len, PGSIZE);
  uint8_t *up = (uint8_t *) addr;
  for (size_t i = 0; i < npages; i++, up += PGSIZE)
  {
    if (page_already_mapped (t->pagedir, up))
    {
      file_close (f);
      return -1;
    }
  }

  /* Allocate a map-id slot. */
  int md = allocate_md_slot ();
  if (md < 0) { file_close (f); return -1; }

  /* Defensive check (should never fail since allocate_md_slot checks). */
  if (t->mfiles == NULL) { file_close (f); return -1; }

  /* Record mapping metadata. */
  t->mfiles[md].upage     = addr;
  t->mfiles[md].file      = f;
  t->mfiles[md].num_pages = npages;

  /* Install per-page lazy state in SPT (lazy loading). */
  up = (uint8_t *) addr;
  off_t offset = 0;
  for (size_t i = 0; i < npages; i++, up += PGSIZE, offset += PGSIZE)
  {
    struct page_info *pi = pageinfo_create ();
    if (pi == NULL)
    {
      munmap (md);
      return -1;
    }

    /* Calculate how much of this page is from file vs. zero-filled. */
    off_t bytes_remaining = len - offset;
    off_t page_bytes = bytes_remaining < (off_t) PGSIZE ? bytes_remaining : (off_t) PGSIZE;

    pageinfo_set_upage (pi, up);
    pageinfo_set_pagedir (pi, t->pagedir);
    pageinfo_set_type (pi, PAGE_TYPE_FILE);
    pageinfo_set_writable (pi, WRITABLE_TO_FILE);  /* mmap is writable */
    pageinfo_set_fileinfo (pi, f, offset + page_bytes);

    spt_set (t->pagedir, up, pi);
  }

  return md;
}

/* Unmap mapping id md. */
void
munmap (int md)
{
  struct thread *t = thread_current ();
  if (md < 0 || md >= (int) MAX_MMAP_FILES)
    return;

  if (t->mfiles == NULL)
    return;

  struct mmap *m = &t->mfiles[md];
  if (m->file == NULL || m->upage == NULL)
    return;

  /* Determine original file length to compute last-page write size. */
  off_t file_len = file_length (m->file);
  if (file_len < 0) file_len = 0; /* defensive */

  uint8_t *up = (uint8_t *) m->upage;

  for (size_t i = 0; i < m->num_pages; i++, up += PGSIZE)
  {
    void *kpage = pagedir_get_page (t->pagedir, up);
    if (kpage != NULL)
    {
      bool dirty = pagedir_is_dirty (t->pagedir, up);
      if (dirty)
      {
        /* Write back only the valid payload bytes for the last (partial) page. */
        off_t ofs = (off_t) i * (off_t) PGSIZE;
        size_t to_write = PGSIZE;
        if ((ofs + (off_t) PGSIZE) > file_len)
        {
          /* clamp for the tail page */
          off_t remain = file_len - ofs;
          to_write = remain > 0 ? (size_t) remain : 0;
        }
        if (to_write > 0)
          (void) file_write_at (m->file, kpage, to_write, ofs);
      }

      /* Drop the frame mapping and clear the PTE. */
      frametable_unload_frame (t->pagedir, up);
    }

    pagedir_clear_page (t->pagedir, up);
  }

  file_close (m->file);
  m->file = NULL;
  m->upage = NULL;
  m->num_pages = 0;
}

/* ===== local helpers ===== */

static bool
page_already_mapped (uint32_t *pd, const void *upage)
{
  return pagedir_get_page (pd, upage) != NULL;
}

static int
allocate_md_slot (void)
{
  struct thread *t = thread_current ();
  if (t->mfiles == NULL)
    return -1;
  for (int i = 0; i < (int) MAX_MMAP_FILES; i++)
  {
    if (t->mfiles[i].file == NULL && t->mfiles[i].upage == NULL)
      return i;
  }
  return -1;
}
