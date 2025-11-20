#include "vm/swap.h"
#include <bitmap.h>
#include <debug.h>
#include <stdio.h>
#include "devices/block.h"
#include "threads/synch.h"
#include "threads/vaddr.h"

/* The swap device. */
static struct block *swap_device;

/* Bitmap tracking free swap slots. */
static struct bitmap *swap_bitmap;

/* Lock for swap operations. */
static struct lock swap_lock;

/* Number of sectors per page. */
#define SECTORS_PER_PAGE (PGSIZE / BLOCK_SECTOR_SIZE)

/* Initializes the swap subsystem. */
void
swap_init (void)
{
  swap_device = block_get_role (BLOCK_SWAP);
  if (swap_device == NULL)
    {
      printf ("Warning: no swap device found\n");
      swap_bitmap = NULL;
      return;
    }

  /* Calculate number of pages that can fit in swap device. */
  block_sector_t swap_size = block_size (swap_device);
  size_t swap_pages = swap_size / SECTORS_PER_PAGE;

  /* Create bitmap to track free slots (true = free, false = used). */
  swap_bitmap = bitmap_create (swap_pages);
  if (swap_bitmap == NULL)
    PANIC ("Failed to create swap bitmap");

  bitmap_set_all (swap_bitmap, true);
  lock_init (&swap_lock);
}

/* Writes one page from KPAGE to swap.
   Returns the FIRST sector of the reserved swap slot on success,
   or (block_sector_t) -1 on failure. */
block_sector_t
swap_write (void *kpage)
{
  if (swap_device == NULL || swap_bitmap == NULL)
    return (block_sector_t) -1;

  lock_acquire (&swap_lock);

  /* Find a free slot. */
  size_t slot = bitmap_scan_and_flip (swap_bitmap, 0, 1, true);
  if (slot == BITMAP_ERROR)
    {
      lock_release (&swap_lock);
      PANIC ("swap_write: out of swap space");
      return (block_sector_t) -1;
    }

  /* Write the page to swap, one sector at a time. */
  block_sector_t sector = slot * SECTORS_PER_PAGE;
  for (size_t i = 0; i < SECTORS_PER_PAGE; i++)
    {
      block_write (swap_device, sector + i,
                   (uint8_t *) kpage + i * BLOCK_SECTOR_SIZE);
    }

  lock_release (&swap_lock);
  return sector;
}

/* Reads one page from swap slot identified by FIRST sector SECTOR
   into KPAGE. Does NOT free the slot; caller should call swap_release. */
void
swap_read (block_sector_t sector, void *kpage)
{
  if (swap_device == NULL || swap_bitmap == NULL)
    PANIC ("swap_read: no swap device");

  lock_acquire (&swap_lock);

  /* Verify the slot is actually in use. */
  size_t slot = sector / SECTORS_PER_PAGE;
  ASSERT (slot < bitmap_size (swap_bitmap));
  ASSERT (!bitmap_test (swap_bitmap, slot));

  /* Read the page from swap, one sector at a time. */
  for (size_t i = 0; i < SECTORS_PER_PAGE; i++)
    {
      block_read (swap_device, sector + i,
                  (uint8_t *) kpage + i * BLOCK_SECTOR_SIZE);
    }

  lock_release (&swap_lock);
}

/* Releases (frees) the swap slot identified by FIRST sector SECTOR. */
void
swap_release (block_sector_t sector)
{
  if (swap_device == NULL || swap_bitmap == NULL)
    return;

  lock_acquire (&swap_lock);

  size_t slot = sector / SECTORS_PER_PAGE;
  ASSERT (slot < bitmap_size (swap_bitmap));
  ASSERT (!bitmap_test (swap_bitmap, slot));

  bitmap_flip (swap_bitmap, slot);

  lock_release (&swap_lock);
}
