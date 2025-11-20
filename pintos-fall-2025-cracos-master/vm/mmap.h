#ifndef VM_MMAP_H
#define VM_MMAP_H

#include <stddef.h>

/* Per-process cap on simultaneous mmaps. */
#define MAX_MMAP_FILES 128

struct file;   /* forward decl */

struct mmap {
  void   *upage;      /* start address of mapping */
  struct file *file;  /* backing file */
  size_t  num_pages;  /* number of pages mapped */
};

/* Map fd at addr; returns mapping id >=0 or -1 on failure. */
int mmap (int fd, void *addr);

/* Unmap mapping id md. */
void munmap (int md);

#endif /* VM_MMAP_H */
