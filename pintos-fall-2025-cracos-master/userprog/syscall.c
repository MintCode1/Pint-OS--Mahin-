#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>
#include <limits.h>
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "threads/synch.h"
#include "userprog/pagedir.h"
#include "userprog/process.h"
#include "devices/shutdown.h"
#include "devices/input.h"
#include "filesys/file.h"
#include "vm/mmap.h"
#include "vm/growstack.h"
#include "vm/spt.h"
#include "vm/frametable.h"

// to remove file
#include "filesys/filesys.h"

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

struct lock locker; // use for files

#define MAX_FDS 128

static int allocate_fd(struct file *file);
static void exit_process(int status);
static void syscall_handler(struct intr_frame *);

// Validates that a user pointer is safe to dereference
static void validate_pointer(const void *ptr)
{
  if (ptr == NULL)
  {
    exit_process(-1);
  }

  if (!is_user_vaddr(ptr))
  {
    exit_process(-1);
  }
}

// Validates that a buffer of a given size is fully mapped in user space
static void validate_buffer(const void *vaddr, unsigned size)
{
  // Sanity check: size 0 is always valid.
  if (size == 0)
    return;

  // 1. Check bounds and NULL pointers immediately.
  // If vaddr is NULL, if it's kernel space, or if the buffer extends past PHYS_BASE.
  if (vaddr == NULL || !is_user_vaddr(vaddr) || (char *)vaddr + size > PHYS_BASE)
  {
    exit_process(-1);
  }

  struct thread *t = thread_current();
  uint32_t *pd = t->pagedir;
  const void *curr_vaddr = vaddr;
  const void *end_vaddr = (char *)vaddr + size;

  // 2. Iterate page-by-page across the buffer range.
  while (curr_vaddr < end_vaddr)
  {
    // Check only the starting virtual address of the current page.
    const void *upage = pg_round_down(curr_vaddr);

    // Use your global SPT lookup function (spt_find)
    if (spt_find(pd, upage) == NULL)
    {
      maybe_grow_stack(pd, curr_vaddr, t->user_esp);
      if (spt_find(pd, upage) == NULL)
      {
        // Found a page in the buffer range that is not backed by the SPT
        // and cannot be satisfied via stack growth.
        exit_process(-1);
      }
    }

    // Move to the next page boundary to continue the check.
    curr_vaddr = (const char *)upage + PGSIZE;
  }
}

static void validate_string(const char *str)
{
  // The starting address must be a valid user address.
  if (str == NULL || !is_user_vaddr(str))
  {
    exit_process(-1);
  }

  // Iterate page by page starting from the page containing 'str'.
  const void *curr_vaddr;
  struct thread *t = thread_current();
  uint32_t *pd = t->pagedir;

  for (curr_vaddr = pg_round_down(str);
       curr_vaddr < PHYS_BASE;
       curr_vaddr = (const char *)curr_vaddr + PGSIZE)
  {
    // 1. Check if the current page exists in the Supplemental Page Table (SPT).
    // Since you use a global SPT keyed by PD, use thread_current()->pagedir.
    if (spt_find(pd, curr_vaddr) == NULL)
    {
      maybe_grow_stack(pd, curr_vaddr, t->user_esp);
      if (spt_find(pd, curr_vaddr) == NULL)
      {
        // Found a gap in the SPT before the null terminator.
        exit_process(-1);
      }
    }

    // 2. Search for the null terminator within this page's range.
    const char *search_start = (const char *)MAX(str, curr_vaddr);
    const char *page_end = (const char *)curr_vaddr + PGSIZE;

    for (const char *i = search_start; i < page_end; i++)
    {
      // Dereference: Since spt_find succeeded, this dereference is allowed
      // and will trigger a page fault handler to load the page if needed.
      if (*i == '\0')
      {
        return; // String successfully validated.
      }
    }
  }

  // If the loop finishes without returning, the string crossed PHYS_BASE.
  exit_process(-1);
}

/* === Safe user memory access helpers (minimal additions) === */

/* Read a byte from user virtual address, return -1 on fault. */
static int get_user_u8(const uint8_t *uaddr)
{
  if (!is_user_vaddr(uaddr))
    return -1;
  int result;
  asm volatile("movl $1f, %0; movzbl %1, %0; 1:"
               : "=&a"(result) : "m"(*uaddr));
  return result;
}

/* Write a byte to user virtual address, return false on fault. */
static bool put_user_u8(uint8_t *uaddr, uint8_t b)
{
  if (!is_user_vaddr(uaddr))
    return false;
  int error_code;
  asm volatile("movl $1f, %0; movb %b2, %1; 1:"
               : "=&a"(error_code), "=m"(*uaddr) : "q"(b));
  return error_code != -1;
}

/* Copy SIZE bytes from user USRC into kernel DST safely. */
static void copy_in(void *dst_, const void *usrc_, size_t size)
{
  uint8_t *dst = dst_;
  const uint8_t *usrc = usrc_;
  for (size_t i = 0; i < size; i++)
  {
    int v = get_user_u8(usrc + i);
    if (v == -1)
    {
      exit_process(-1);
    }
    dst[i] = (uint8_t)v;
  }
}

/* Copy SIZE bytes from kernel SRC into user UDST safely. */
static void copy_out(void *udst_, const void *src_, size_t size)
{
  uint8_t *udst = udst_;
  const uint8_t *src = src_;
  for (size_t i = 0; i < size; i++)
  {
    if (!put_user_u8(udst + i, src[i]))
    {
      exit_process(-1);
    }
  }
}

static int get_user_word(const void *addr)
{
  if (!is_user_vaddr(addr) || !is_user_vaddr((char *)addr + 3))
    exit_process(-1);

  if (pagedir_get_page(thread_current()->pagedir, addr) == NULL)
    exit_process(-1);

  int result;
  asm volatile("movl $1f, %0; movl %1, %0; 1:"
               : "=&a"(result) : "m"(*(int *)addr));
  return result;
}

static void exit_process(int status)
{
  struct thread *t = thread_current();
  t->exit_status = status;
  thread_exit();
}

static int get_argument(void *esp, int n)
{
  void *arg_addr = (char *)esp + 4 + (4 * n);
  return get_user_word(arg_addr);
}

void syscall_init(void)
{
  lock_init(&locker);
  intr_register_int(0x30, 3, INTR_ON, syscall_handler, "syscall");
}

static int allocate_fd(struct file *file)
{
  struct thread *t = thread_current();

  /* Find first available fd (starting from 2, since 0/1 are stdin/stdout) */
  for (int fd = 2; fd < MAX_FDS; fd++)
  {
    if (t->fd_table[fd] == NULL)
    {
      t->fd_table[fd] = file;
      return fd;
    }
  }

  return -1; /* No available fd */
}

static void syscall_handler(struct intr_frame *f)
{
  thread_current()->user_esp = f->esp;

  validate_pointer(f->esp);
  int syscall_number = get_user_word(f->esp);
  switch (syscall_number)
  {
  case SYS_HALT:
    shutdown_power_off();
    break;
  case SYS_EXIT:
  {
    int status = get_argument(f->esp, 0);
    exit_process(status);
    break;
  }
  case SYS_EXEC:
  {
    const char *cmd_line = (const char *)get_argument(f->esp, 0);
    validate_string(cmd_line);
    f->eax = process_execute(cmd_line);
    break;
  }
  case SYS_WAIT:
  {
    tid_t tid = (tid_t)get_argument(f->esp, 0);
    f->eax = process_wait(tid);
    break;
  }
  case SYS_CREATE:
  {
    const char *file = (const char *)get_argument(f->esp, 0);
    unsigned initial_size = (unsigned)get_argument(f->esp, 1);
    validate_string(file);
    lock_acquire(&locker);
    f->eax = filesys_create(file, initial_size);
    lock_release(&locker);
    break;
  }
  case SYS_REMOVE:
  {
    const char *file = (const char *)get_argument(f->esp, 0);
    validate_string(file);
    lock_acquire(&locker);
    f->eax = filesys_remove(file);
    lock_release(&locker);
    break;
  }
  case SYS_OPEN:
  {
    const char *file = (const char *)get_argument(f->esp, 0);
    validate_string(file);
    struct file *opened = NULL;

    lock_acquire(&locker);
    opened = filesys_open(file);
    lock_release(&locker);

    if (opened == NULL)
    {
      f->eax = -1;
    }
    else
    {
      int fd = allocate_fd(opened);
      f->eax = fd;
      if (fd == -1)
      {
        lock_acquire(&locker);
        file_close(opened);
        lock_release(&locker);
      }
    }
    break;
  }
  case SYS_FILESIZE:
  {
    int fd = get_argument(f->esp, 0);
    struct thread *t = thread_current();

    if (fd < 2 || fd >= MAX_FDS || t->fd_table[fd] == NULL)
    {
      f->eax = -1;
    }
    else
    {
      lock_acquire(&locker);
      off_t size = file_length(t->fd_table[fd]);
      lock_release(&locker);

      if (size < 0 || size > INT_MAX)
      {
        f->eax = -1;
      }
      else
      {
        f->eax = (int)size;
      }
    }
    break;
  }
  case SYS_WRITE:
  {
    int fd = get_argument(f->esp, 0);
    const void *buffer = (const void *)get_argument(f->esp, 1);
    unsigned size = (unsigned)get_argument(f->esp, 2);

    validate_buffer(buffer, size);

    /* Write via a bounce buffer to avoid kernel touching user memory directly. */
    uint8_t tmp[256];
    unsigned total = 0;
    while (total < size)
    {
      unsigned chunk = size - total;
      if (chunk > sizeof tmp)
        chunk = sizeof tmp;

      copy_in(tmp, (const uint8_t *)buffer + total, chunk);

      if (fd == 1)
      {
        putbuf((const char *)tmp, chunk);
        total += chunk;
      }
      else
      {
        if (fd < 0)
        {
          f->eax = -1;
          break;
        }
        struct thread *t = thread_current();
        if (fd >= MAX_FDS || t->fd_table[fd] == NULL)
        {
          f->eax = -1;
          break;
        }
        lock_acquire(&locker);
        int w = file_write(t->fd_table[fd], tmp, chunk);
        lock_release(&locker);
        if (w <= 0)
          break;
        total += (unsigned)w;
        if ((unsigned)w < chunk)
          break;
      }
    }
    f->eax = (int)total;
    break;
  }
  case SYS_SEEK:
  {
    int fd = get_argument(f->esp, 0);
    unsigned pos = (unsigned)get_argument(f->esp, 1);
    struct thread *t = thread_current();

    if (fd >= 2 && fd < MAX_FDS && t->fd_table[fd] != NULL)
    {
      lock_acquire(&locker);
      file_seek(t->fd_table[fd], pos);
      lock_release(&locker);
    }
    /* SEEK has no return value, don't set eax */
    break;
  }
  case SYS_TELL:
  {
    int fd = get_argument(f->esp, 0);
    struct thread *t = thread_current();

    if (fd >= 2 && fd < MAX_FDS && t->fd_table[fd] != NULL)
    {
      lock_acquire(&locker);
      f->eax = file_tell(t->fd_table[fd]);
      lock_release(&locker);
    }
    else
    {
      f->eax = -1;
    }
    break;
  }
  case SYS_CLOSE:
  {
    int fd = get_argument(f->esp, 0);
    struct thread *t = thread_current();

    if (fd >= 2 && fd < MAX_FDS && t->fd_table[fd] != NULL)
    {
      lock_acquire(&locker);
      file_close(t->fd_table[fd]);
      lock_release(&locker);
      t->fd_table[fd] = NULL;
    }
    /* CLOSE has no return value, don't set eax */
    break;
  }

  case SYS_READ:
  {
    int fd = get_argument(f->esp, 0);
    void *buffer = (void *)get_argument(f->esp, 1);
    unsigned size = (unsigned)get_argument(f->esp, 2);
    struct thread *t = thread_current();
    uint32_t *pd = t->pagedir;

    /* Validate destination buffer addresses. */
    validate_buffer(buffer, size);

    if (!frametable_lock_buffer(pd, buffer, size, true))
    {
      exit_process(-1);
    }

    uint8_t tmp[256];
    unsigned total = 0;
    while (total < size)
    {
      unsigned chunk = size - total;
      if (chunk > sizeof tmp)
        chunk = sizeof tmp;

      int n = 0;
      if (fd == 0)
      {
        /* stdin */
        for (unsigned i = 0; i < chunk; i++)
          tmp[i] = input_getc();
        n = (int)chunk;
      }
      else if (fd == 1)
      {
        f->eax = -1;
        break;
      }
      else
      {
        struct thread *t = thread_current();
        if (fd < 0 || fd >= MAX_FDS || t->fd_table[fd] == NULL)
        {
          f->eax = -1;
          break;
        }

        lock_acquire(&locker);

        n = file_read(t->fd_table[fd], tmp, chunk);
        // printf(" after reading fd %d\n", fd);
        lock_release(&locker);
        // printf(" after releasing lock for fd %d\n", fd);
        if (n <= 0)
          break;
      }

      copy_out((uint8_t *)buffer + total, tmp, (size_t)n);
      total += (unsigned)n;
      if ((unsigned)n < chunk)
        break;
    }

    frametable_unlock_buffer(pd, buffer, size);
    f->eax = (int)total;
    break;
  }

  case SYS_MMAP:
  {
    int fd = get_argument(f->esp, 0);
    void *va = (void *)get_argument(f->esp, 1);
    f->eax = mmap(fd, va);
    break;
  }

  case SYS_MUNMAP:
  {
    int md = get_argument(f->esp, 0);
    munmap(md);
    f->eax = 0;
    break;
  }

  default:
    printf("unknown syscall: %d\n", syscall_number);
    exit_process(-1);
    break;
  }

  // printf ("System call number: %d\n", syscall_number);
  // thread_exit ();
}
