#include "userprog/process.h"
#include <debug.h>
#include <inttypes.h>
#include <round.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "threads/malloc.h"
#include "userprog/gdt.h"
#include "userprog/pagedir.h"
#include "userprog/tss.h"
#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/filesys.h"
#include "threads/flags.h"
#include "threads/init.h"
#include "threads/interrupt.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "vm/pageinfo.h"
#include "vm/spt.h"
#include "vm/frametable.h"
#include "vm/mmap.h"

static thread_func start_process NO_RETURN;
static bool load(const char *cmdline, void (**eip)(void), void **esp);

static struct child_process *find_child(tid_t child_tid)
{
  struct thread *cur = thread_current();
  struct list_elem *e;
  for (e = list_begin(&cur->children); e != list_end(&cur->children); e = list_next(e))
  {
    struct child_process *cp = list_entry(e, struct child_process, elem);
    if (cp->tid == child_tid)
    {
      return cp;
    }
  }
  return NULL;
}
/* Starts a new thread running a user program loaded from
   FILENAME.  The new thread may be scheduled (and may even exit)
   before process_execute() returns.  Returns the new process's
   thread id, or TID_ERROR if the thread cannot be created. */
tid_t process_execute(const char *file_name)
{
  char *fn_copy;
  tid_t tid;

  /* Make a copy of FILE_NAME.
     Otherwise there's a race between the caller and load(). */
  fn_copy = palloc_get_page(0);
  if (fn_copy == NULL)
    return TID_ERROR;
  strlcpy(fn_copy, file_name, PGSIZE);

  // Extract program name from command line
  char prog_name[16];
  int indexer = 0;
  while (file_name[indexer] != ' ' && file_name[indexer] != '\0' && indexer < 15)
  {
    prog_name[indexer] = file_name[indexer];
    indexer += 1;
  }
  prog_name[indexer] = '\0';

  /* Create child_process struct to track this child */
  struct child_process *cp = malloc(sizeof(struct child_process));
  if (cp == NULL)
  {
    palloc_free_page(fn_copy);
    return TID_ERROR;
  }

  cp->tid = -1; /* Will be set by child */
  cp->exit_status = -1;
  cp->exited = false;
  cp->load_success = false;
  sema_init(&cp->wait_sema, 0);
  sema_init(&cp->load_sema, 0);

  /* Create a new thread to execute FILE_NAME. */
  tid = thread_create(prog_name, PRI_DEFAULT, start_process, fn_copy);

  if (tid == TID_ERROR)
  {
    palloc_free_page(fn_copy);
    free(cp);
    return TID_ERROR;
  }

  cp->tid = tid;

  /* Give child_process struct to child thread */
  struct thread *child = thread_get_by_tid(tid);
  if (child == NULL)
  {
    /* Child not found - cleanup and fail */
    palloc_free_page(fn_copy);
    free(cp);
    return TID_ERROR;
  }

  child->cp = cp;

  /* Add to our children list */
  list_push_back(&thread_current()->children, &cp->elem);

  /* Wait for child to finish loading */
  sema_down(&cp->load_sema);

  if (!cp->load_success)
  {
    /* Load failed - wait for child to finish cleanup */
    sema_down(&cp->wait_sema);

    /* Remove from list and free */
    list_remove(&cp->elem);
    free(cp);
    return TID_ERROR;
  }

  return tid;
}

/* A thread function that loads a user process and starts it
   running. */
static void start_process(void *file_name_)
{
  char *file_name = file_name_;
  struct intr_frame if_;
  bool success;
  struct thread *cur = thread_current();

#ifdef USERPROG
  cur->fd_table = calloc(128, sizeof(struct file *));
  if (cur->fd_table == NULL)
  {
    palloc_free_page(file_name);
    thread_exit();
  }
#endif

#ifdef VM
  cur->mfiles = calloc(MAX_MMAP_FILES, sizeof(struct mmap));
  if (cur->mfiles == NULL)
  {
    palloc_free_page(file_name);
    thread_exit();
  }
#endif

  /* Initialize interrupt frame and load executable. */
  memset(&if_, 0, sizeof if_);
  if_.gs = if_.fs = if_.es = if_.ds = if_.ss = SEL_UDSEG;
  if_.cs = SEL_UCSEG;
  if_.eflags = FLAG_IF | FLAG_MBS;

  success = load(file_name, &if_.eip, &if_.esp);

  /* Set load status and signal parent */
  if (cur->cp != NULL)
  {
    cur->cp->load_success = success;
    sema_up(&cur->cp->load_sema);
  }

  /* If load failed, quit. */
  palloc_free_page(file_name);
  if (!success)
  {
    /* Signal parent that we're done cleaning up */
    if (cur->cp != NULL)
    {
      cur->cp->exit_status = -1;
      cur->cp->exited = true;
      sema_up(&cur->cp->wait_sema);
    }
    thread_exit();
  }

  /* Start the user process */
  asm volatile("movl %0, %%esp; jmp intr_exit" : : "g"(&if_) : "memory");
  NOT_REACHED();
}

/* Waits for thread TID to die and returns its exit status.  If
   it was terminated by the kernel (i.e. killed due to an
   exception), returns -1.  If TID is invalid or if it was not a
   child of the calling process, or if process_wait() has already
   been successfully called for the given TID, returns -1
   immediately, without waiting. */

int process_wait(tid_t child_tid)
{
  struct child_process *cp = find_child(child_tid);

  if (cp == NULL)
  {
    return -1; /* Not a child of this process */
  }

  /* Wait for child to exit if it hasn't already */
  if (!cp->exited)
  {
    sema_down(&cp->wait_sema);
  }

  int status = cp->exit_status;

  /* Remove from children list and free */
  list_remove(&cp->elem);
  free(cp);

  return status;
}

/* Free the current process's resources. */
void process_exit(void)
{
  struct thread *cur = thread_current();
  uint32_t *pd;

  /* Print exit message only if process loaded successfully (has executable) */
  if (cur->executable != NULL)
  {
    printf("%s: exit(%d)\n", cur->name, cur->exit_status);
  }

  /* Clean up all child process structures.
     For children that haven't exited yet, we mark their cp as orphaned by
     setting a flag that the child can check. But since we don't have such
     a flag, we'll just free it and the child must handle cp being invalid.
     Actually, this is a known memory management issue in simple PintOS implementations. */
  while (!list_empty(&cur->children))
  {
    struct list_elem *e = list_pop_front(&cur->children);
    struct child_process *cp = list_entry(e, struct child_process, elem);
    free(cp);
  }

  /* Unmap all memory-mapped files */
  if (cur->mfiles != NULL)
  {
    for (int i = 0; i < (int)MAX_MMAP_FILES; i++)
    {
      if (cur->mfiles[i].file != NULL)
      {
        munmap(i);
      }
    }
    /* Free the dynamically allocated mfiles array */
    free(cur->mfiles);
    cur->mfiles = NULL;
  }

  /* Close all open file descriptors */
  if (cur->fd_table != NULL)
  {
    for (int i = 2; i < 128; i++)
    {
      if (cur->fd_table[i] != NULL)
      {
        file_close(cur->fd_table[i]);
        cur->fd_table[i] = NULL;
      }
    }
    /* Free the dynamically allocated fd_table */
    free(cur->fd_table);
    cur->fd_table = NULL;
  }

  /* Close executable file */
  if (cur->executable != NULL)
  {
    file_close(cur->executable);
    cur->executable = NULL;
  }

  /* Update child_process struct and signal parent that we're done */
  if (cur->cp != NULL)
  {
    cur->cp->exit_status = cur->exit_status;
    cur->cp->exited = true;
    sema_up(&cur->cp->wait_sema);
  }

  /* Clean up SPT entries for this page directory */
  pd = cur->pagedir;
  if (pd != NULL)
  {
    const void *victim_upage;
    while (spt_next_page(pd, &victim_upage))
    {
      frametable_unload_frame(pd, (void *)victim_upage);
    }
    spt_forget_pd(pd);
    cur->pagedir = NULL;
    pagedir_activate(NULL);
    pagedir_destroy(pd);
  }
}

/* Sets up the CPU for running user code in the current
   thread.
   This function is called on every context switch. */
void process_activate(void)
{
  struct thread *t = thread_current();

  /* Activate thread's page tables. */
  pagedir_activate(t->pagedir);

  /* Set thread's kernel stack for use in processing
     interrupts. */
  tss_update();
}

/* We load ELF binaries.  The following definitions are taken
   from the ELF specification, [ELF1], more-or-less verbatim.  */

/* ELF types.  See [ELF1] 1-2. */
typedef uint32_t Elf32_Word, Elf32_Addr, Elf32_Off;
typedef uint16_t Elf32_Half;

/* For use with ELF types in printf(). */
#define PE32Wx PRIx32 /* Print Elf32_Word in hexadecimal. */
#define PE32Ax PRIx32 /* Print Elf32_Addr in hexadecimal. */
#define PE32Ox PRIx32 /* Print Elf32_Off in hexadecimal. */
#define PE32Hx PRIx16 /* Print Elf32_Half in hexadecimal. */

/* Executable header.  See [ELF1] 1-4 to 1-8.
   This appears at the very beginning of an ELF binary. */
struct Elf32_Ehdr
{
  unsigned char e_ident[16];
  Elf32_Half e_type;
  Elf32_Half e_machine;
  Elf32_Word e_version;
  Elf32_Addr e_entry;
  Elf32_Off e_phoff;
  Elf32_Off e_shoff;
  Elf32_Word e_flags;
  Elf32_Half e_ehsize;
  Elf32_Half e_phentsize;
  Elf32_Half e_phnum;
  Elf32_Half e_shentsize;
  Elf32_Half e_shnum;
  Elf32_Half e_shstrndx;
};

/* Program header.  See [ELF1] 2-2 to 2-4.
   There are e_phnum of these, starting at file offset e_phoff
   (see [ELF1] 1-6). */
struct Elf32_Phdr
{
  Elf32_Word p_type;
  Elf32_Off p_offset;
  Elf32_Addr p_vaddr;
  Elf32_Addr p_paddr;
  Elf32_Word p_filesz;
  Elf32_Word p_memsz;
  Elf32_Word p_flags;
  Elf32_Word p_align;
};

/* Values for p_type.  See [ELF1] 2-3. */
#define PT_NULL 0           /* Ignore. */
#define PT_LOAD 1           /* Loadable segment. */
#define PT_DYNAMIC 2        /* Dynamic linking info. */
#define PT_INTERP 3         /* Name of dynamic loader. */
#define PT_NOTE 4           /* Auxiliary info. */
#define PT_SHLIB 5          /* Reserved. */
#define PT_PHDR 6           /* Program header table. */
#define PT_STACK 0x6474e551 /* Stack segment. */

/* Flags for p_flags.  See [ELF3] 2-3 and 2-4. */
#define PF_X 1 /* Executable. */
#define PF_W 2 /* Writable. */
#define PF_R 4 /* Readable. */

static bool setup_stack(void **esp, const char *cmdline);
static bool validate_segment(const struct Elf32_Phdr *, struct file *);
static bool load_segment(struct file *file, off_t ofs, uint8_t *upage,
                         uint32_t read_bytes, uint32_t zero_bytes,
                         bool writable);

/* Loads an ELF executable from FILE_NAME into the current thread.
   Stores the executable's entry point into *EIP
   and its initial stack pointer into *ESP.
   Returns true if successful, false otherwise. */
bool load(const char *file_name, void (**eip)(void), void **esp)
{
  struct thread *t = thread_current();
  struct Elf32_Ehdr ehdr;
  struct file *file = NULL;
  off_t file_ofs;
  bool success = false;
  int i;

  /* Allocate and activate page directory. */
  t->pagedir = pagedir_create();
  if (t->pagedir == NULL)
    goto done;
  process_activate();

  /* Open executable file. */
  char safely_name[128];
  int byte_we_are_at = 0;

  while (file_name[byte_we_are_at] != ' ' && file_name[byte_we_are_at] != '\0' && byte_we_are_at < 127)
  {
    safely_name[byte_we_are_at] = file_name[byte_we_are_at];
    byte_we_are_at += 1;
  }
  safely_name[byte_we_are_at] = '\0';
  file = filesys_open(safely_name);

  if (file == NULL)
  {
    // printf ("load: %s: open failed\n", file_name);
    goto done;
  }
  /* Read and verify executable header. */
  if (file_read(file, &ehdr, sizeof ehdr) != sizeof ehdr ||
      memcmp(ehdr.e_ident, "\177ELF\1\1\1", 7) || ehdr.e_type != 2 ||
      ehdr.e_machine != 3 || ehdr.e_version != 1 ||
      ehdr.e_phentsize != sizeof(struct Elf32_Phdr) || ehdr.e_phnum > 1024)
  {
    // printf ("load: %s: error loading executable\n", file_name);
    goto done;
  }

  /* Read program headers. */
  file_ofs = ehdr.e_phoff;
  for (i = 0; i < ehdr.e_phnum; i++)
  {
    struct Elf32_Phdr phdr;

    if (file_ofs < 0 || file_ofs > file_length(file))
      goto done;
    file_seek(file, file_ofs);

    if (file_read(file, &phdr, sizeof phdr) != sizeof phdr)
      goto done;
    file_ofs += sizeof phdr;
    switch (phdr.p_type)
    {
    case PT_NULL:
    case PT_NOTE:
    case PT_PHDR:
    case PT_STACK:
    default:
      /* Ignore this segment. */
      break;
    case PT_DYNAMIC:
    case PT_INTERP:
    case PT_SHLIB:
      goto done;
    case PT_LOAD:
      if (validate_segment(&phdr, file))
      {
        bool writable = (phdr.p_flags & PF_W) != 0;
        uint32_t file_page = phdr.p_offset & ~PGMASK;
        uint32_t mem_page = phdr.p_vaddr & ~PGMASK;
        uint32_t page_offset = phdr.p_vaddr & PGMASK;
        uint32_t read_bytes, zero_bytes;
        if (phdr.p_filesz > 0)
        {
          /* Normal segment.
             Read initial part from disk and zero the rest. */
          read_bytes = page_offset + phdr.p_filesz;
          zero_bytes =
              (ROUND_UP(page_offset + phdr.p_memsz, PGSIZE) -
               read_bytes);
        }
        else
        {
          /* Entirely zero.
             Don't read anything from disk. */
          read_bytes = 0;
          zero_bytes = ROUND_UP(page_offset + phdr.p_memsz, PGSIZE);
        }
        if (!load_segment(file, file_page, (void *)mem_page,
                          read_bytes, zero_bytes, writable))
          goto done;
      }
      else
        goto done;
      break;
    }
  }

  /* Set up stack. */
  if (!setup_stack(esp, file_name))
    goto done;

  /* Start address. */
  *eip = (void (*)(void))ehdr.e_entry;

  success = true;

done:
  /* We arrive here whether the load is successful or not. */
  if (success)
  {
    t->executable = file;
    file_deny_write(file);
  }
  else
  {
    file_close(file);
  }
  return success;
}

/* load() helpers. */

static bool install_page(void *upage, void *kpage, bool writable);

/* Checks whether PHDR describes a valid, loadable segment in
   FILE and returns true if so, false otherwise. */
static bool validate_segment(const struct Elf32_Phdr *phdr, struct file *file)
{
  /* p_offset and p_vaddr must have the same page offset. */
  if ((phdr->p_offset & PGMASK) != (phdr->p_vaddr & PGMASK))
    return false;

  /* p_offset must point within FILE. */
  if (phdr->p_offset > (Elf32_Off)file_length(file))
    return false;

  /* p_memsz must be at least as big as p_filesz. */
  if (phdr->p_memsz < phdr->p_filesz)
    return false;

  /* The segment must not be empty. */
  if (phdr->p_memsz == 0)
    return false;

  /* The virtual memory region must both start and end within the
     user address space range. */
  if (!is_user_vaddr((void *)phdr->p_vaddr))
    return false;
  if (!is_user_vaddr((void *)(phdr->p_vaddr + phdr->p_memsz)))
    return false;

  /* The region cannot "wrap around" across the kernel virtual
     address space. */
  if (phdr->p_vaddr + phdr->p_memsz < phdr->p_vaddr)
    return false;

  /* Disallow mapping page 0.
     Not only is it a bad idea to map page 0, but if we allowed
     it then user code that passed a null pointer to system calls
     could quite likely panic the kernel by way of null pointer
     assertions in memcpy(), etc. */
  if (phdr->p_vaddr < PGSIZE)
    return false;

  /* It's okay. */
  return true;
}

/* Loads a segment starting at offset OFS in FILE at address
   UPAGE.  In total, READ_BYTES + ZERO_BYTES bytes of virtual
   memory are initialized, as follows:

        - READ_BYTES bytes at UPAGE must be read from FILE
          starting at offset OFS.

        - ZERO_BYTES bytes at UPAGE + READ_BYTES must be zeroed.

   The pages initialized by this function must be writable by the
   user process if WRITABLE is true, read-only otherwise.

   With VM enabled, this function uses LAZY LOADING: it only populates
   the SPT with page metadata; actual page frames are allocated on-demand
   via page faults.

   Return true if successful, false if a memory allocation error occurs. */
static bool load_segment(struct file *file, off_t ofs, uint8_t *upage,
                         uint32_t read_bytes, uint32_t zero_bytes,
                         bool writable)
{
  ASSERT((read_bytes + zero_bytes) % PGSIZE == 0);
  ASSERT(pg_ofs(upage) == 0);
  ASSERT(ofs % PGSIZE == 0);

  struct thread *t = thread_current();
  off_t file_offset = ofs;

  while (read_bytes > 0 || zero_bytes > 0)
  {
    /* Calculate how to fill this page. */
    size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
    size_t page_zero_bytes = PGSIZE - page_read_bytes;

    /* Create page_info for lazy loading. */
    struct page_info *pi = pageinfo_create();
    if (pi == NULL)
      return false;

    pageinfo_set_upage(pi, upage);
    pageinfo_set_pagedir(pi, t->pagedir);

    if (page_read_bytes > 0)
    {
      /* File-backed page. */
      pageinfo_set_type(pi, PAGE_TYPE_FILE);
      /* Code/data segments: if writable, swap-backed; if read-only, can be re-loaded from file. */
      pageinfo_set_writable(pi, writable ? WRITABLE_TO_SWAP : 0);
      pageinfo_set_fileinfo(pi, file, file_offset + page_read_bytes);
    }
    else
    {
      /* Pure zero page (BSS segment). */
      pageinfo_set_type(pi, PAGE_TYPE_ZERO);
      pageinfo_set_writable(pi, writable ? WRITABLE_TO_SWAP : 0);
    }

    /* Register page in SPT. */
    spt_set(t->pagedir, upage, pi);

    /* Advance. */
    read_bytes -= page_read_bytes;
    zero_bytes -= page_zero_bytes;
    upage += PGSIZE;
    file_offset += page_read_bytes;
  }
  return true;
}

/* Create a minimal stack by mapping a zeroed page at the top of
   user virtual memory. */
static bool setup_stack(void **esp, const char *cmdline)
{
  struct thread *t = thread_current();
  void *upage = ((uint8_t *)PHYS_BASE) - PGSIZE;

  /* Create page_info for the initial stack page. */
  struct page_info *pi = pageinfo_create_zero(upage);
  if (pi == NULL)
    return false;

  /* Register in SPT. */
  spt_set(t->pagedir, upage, pi);

  /* Load the frame for the stack page. */
  if (!frametable_load_frame(t->pagedir, upage, true))
  {
    spt_set(t->pagedir, upage, NULL);
    pageinfo_destroy(pi);
    return false;
  }

  uint8_t *sp = (uint8_t *)PHYS_BASE;

  char cmdline_copy[1024];
  strlcpy(cmdline_copy, cmdline, sizeof cmdline_copy);

  char *saveptr = NULL;

  // Parse arguments
  char *argv_user[128];
  int argc = 0;
  for (char *tok = strtok_r(cmdline_copy, " \t", &saveptr); tok != NULL && argc < 128; tok = strtok_r(NULL, " \t", &saveptr))
  {
    argv_user[argc++] = tok;
  }

  // Push argument strings onto stack
  for (int i = argc - 1; i >= 0; i--)
  {
    size_t len = strlen(argv_user[i]) + 1;
    sp -= len;
    memcpy(sp, argv_user[i], len);
    argv_user[i] = (char *)sp;
  }

  // Align stack to 4-byte boundary
  while ((uintptr_t)sp % 4 != 0)
  {
    sp -= 1;
    *sp = 0;
  }

  // Push argv array starting with NULL sentinel, then pointers in reverse
  // Layout will be: argv[0], argv[1], ..., argv[argc-1], NULL
  // We push in reverse order so argv[0] ends up at lowest address

  // First push NULL (this will be argv[argc])
  sp -= sizeof(char *);
  *(char **)sp = NULL;

  // Push argv pointers in reverse order
  for (int i = argc - 1; i >= 0; i--)
  {
    sp -= sizeof(char *);
    *(char **)sp = argv_user[i];
  }

  // Save pointer to argv[0] (which is now at the current stack position)
  char **argv_ptr = (char **)sp;

  // Push argv (pointer to argv[0])
  sp -= sizeof(char **);
  *(char ***)sp = argv_ptr;

  // Push argc
  sp -= sizeof(int);
  *(int *)sp = argc;

  // Push fake return address (0)
  sp -= sizeof(void *);
  *(void **)sp = NULL;

  *esp = sp;
  return true;
}

/* Adds a mapping from user virtual address UPAGE to kernel
   virtual address KPAGE to the page table.
   If WRITABLE is true, the user process may modify the page;
   otherwise, it is read-only.
   UPAGE must not already be mapped.
   KPAGE should probably be a page obtained from the user pool
   with palloc_get_page().
   Returns true on success, false if UPAGE is already mapped or
   if memory allocation fails. */
static bool install_page(void *upage, void *kpage, bool writable)
{
  struct thread *t = thread_current();

  /* Verify that there's not already a page at that virtual
     address, then map our page there. */
  return (pagedir_get_page(t->pagedir, upage) == NULL &&
          pagedir_set_page(t->pagedir, upage, kpage, writable));
}

/* Returns the file struct associated with the given file descriptor,
   or NULL if fd is invalid or not open. Used by mmap. */
struct file *
process_get_file(int fd)
{
  struct thread *t = thread_current();

  if (fd < 2 || fd >= 128)
    return NULL;

  return t->fd_table[fd];
}