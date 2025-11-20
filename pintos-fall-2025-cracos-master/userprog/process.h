#ifndef USERPROG_PROCESS_H
#define USERPROG_PROCESS_H

#include "threads/thread.h"
#include "threads/synch.h"
#include <list.h>

/* Structure to hold child process information that persists after child exits */
struct child_process
{
  tid_t tid;                  /* Thread ID of child */
  int exit_status;            /* Exit status of child */
  bool exited;                /* Has the child exited? */
  bool load_success;          /* Did the executable load successfully? */
  struct semaphore wait_sema; /* Semaphore for parent to wait on */
  struct semaphore load_sema; /* Semaphore to wait for load to complete */
  struct list_elem elem;      /* List element for parent's children list */
};

tid_t process_execute(const char *file_name);
int process_wait(tid_t);
void process_exit(void);
void process_activate(void);
struct file *process_get_file(int fd);

#endif /* userprog/process.h */