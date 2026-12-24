#ifndef CHEZ_FILE_NOTIFY_H
#define CHEZ_FILE_NOTIFY_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define EXPORT __attribute__((visibility("default")))

enum kind { KIND_CREATED, KIND_CHANGED, KIND_DELETED, KIND_STOPPED, KIND_OVERFLOW };

enum error_class { ERROR_OTHER, ERROR_NOT_FOUND, ERROR_REFUSED, ERROR_LIMIT, ERROR_UNSUPPORTED };

typedef struct folder {
  int watch;
  char *path;
  dev_t device;
  ino_t inode;
  /* The path as the system reports it in events, where that differs. */
  char *real_path;
  /* Where events carry the system's ids, the last id before the folder
     was added: an earlier event is history the folder must not report. */
  uint64_t since;
} folder;

struct system;

typedef struct watcher {
  /* Guards the reference count and the folders. */
  pthread_mutex_t lock;
  int references;
  int wake[2];
  folder *folders;
  size_t folder_count, folder_capacity;
  struct system *system;
} watcher;

/* Called without the lock; each takes it to read or change the folders,
   and releases it around any wait, so the callback of macOS's stream,
   which takes it too, never waits on a caller that waits on the stream. */
int system_open(watcher *w);
void system_close(watcher *w);
int system_descriptor(watcher *w);
int system_add(watcher *w, const char *path, int *watch);
int system_remove(watcher *w, int watch);
/* Fills out with records and returns their length, or a negative errno. */
long system_read(watcher *w, uint8_t *out, size_t size);
int system_limit_error(int error);

/* Shared by the back ends; callers hold the lock. */
folder *find_folder(watcher *w, int watch);
folder *find_folder_by_identity(watcher *w, dev_t device, ino_t inode);
int add_folder(watcher *w, int watch, const char *path, dev_t device, ino_t inode,
               const char *real_path);
void remove_folder(watcher *w, int watch);

/* A record is the watch, the kind and the name's length as three 32-bit
   integers, then the name's bytes, padded to 4; a length of -1 is no
   name. Returns the bytes written, or 0 when the record does not fit. */
size_t put_record(uint8_t *out, size_t room, int watch, int kind, const char *name, size_t length);

#endif
