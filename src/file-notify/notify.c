#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "notify.h"

folder *find_folder(watcher *w, int watch) {
  for (size_t i = 0; i < w->folder_count; i++)
    if (w->folders[i].watch == watch) return &w->folders[i];
  return NULL;
}

folder *find_folder_by_identity(watcher *w, dev_t device, ino_t inode) {
  for (size_t i = 0; i < w->folder_count; i++)
    if (w->folders[i].device == device && w->folders[i].inode == inode) return &w->folders[i];
  return NULL;
}

int add_folder(watcher *w, int watch, const char *path, dev_t device, ino_t inode,
               const char *real_path) {
  if (w->folder_count == w->folder_capacity) {
    size_t capacity = w->folder_capacity ? 2 * w->folder_capacity : 8;
    folder *folders = realloc(w->folders, capacity * sizeof *folders);
    if (!folders) return ENOMEM;
    w->folders = folders;
    w->folder_capacity = capacity;
  }
  char *copy = strdup(path);
  char *real_copy = real_path ? strdup(real_path) : NULL;
  if (!copy || (real_path && !real_copy)) {
    free(copy);
    free(real_copy);
    return ENOMEM;
  }
  w->folders[w->folder_count++] =
      (folder){.watch = watch, .path = copy, .device = device, .inode = inode, .real_path = real_copy};
  return 0;
}

void remove_folder(watcher *w, int watch) {
  folder *f = find_folder(w, watch);
  if (!f) return;
  free(f->path);
  free(f->real_path);
  *f = w->folders[--w->folder_count];
}

size_t put_record(uint8_t *out, size_t room, int watch, int kind, const char *name, size_t length) {
  size_t size = 12 + (name ? (length + 3) & ~(size_t)3 : 0);
  if (size > room) return 0;
  int32_t header[3] = {watch, kind, name ? (int32_t)length : -1};
  memcpy(out, header, sizeof header);
  if (name) {
    memset(out + 12, 0, size - 12);
    memcpy(out + 12, name, length);
  }
  return size;
}

static int set_flags(int fd) {
  int fdflags = fcntl(fd, F_GETFD);
  int flflags = fcntl(fd, F_GETFL);
  if (fdflags < 0 || flflags < 0 || fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0 ||
      fcntl(fd, F_SETFL, flflags | O_NONBLOCK) < 0)
    return errno;
  return 0;
}

EXPORT watcher *chez_file_notify_open(int *error) {
  watcher *w = calloc(1, sizeof *w);
  if (!w) {
    *error = ENOMEM;
    return NULL;
  }
  w->references = 1;
  w->wake[0] = w->wake[1] = -1;
  pthread_mutex_init(&w->lock, NULL);
  int e = pipe(w->wake) < 0 ? errno : 0;
  if (!e) e = set_flags(w->wake[0]);
  if (!e) e = set_flags(w->wake[1]);
  if (!e) e = system_open(w);
  if (e) {
    if (w->wake[0] >= 0) close(w->wake[0]);
    if (w->wake[1] >= 0) close(w->wake[1]);
    pthread_mutex_destroy(&w->lock);
    free(w);
    *error = e;
    return NULL;
  }
  return w;
}

EXPORT void chez_file_notify_share(watcher *w) {
  pthread_mutex_lock(&w->lock);
  w->references++;
  pthread_mutex_unlock(&w->lock);
}

EXPORT void chez_file_notify_close(watcher *w) {
  pthread_mutex_lock(&w->lock);
  int last = --w->references == 0;
  pthread_mutex_unlock(&w->lock);
  if (!last) return;
  system_close(w);
  close(w->wake[0]);
  close(w->wake[1]);
  for (size_t i = 0; i < w->folder_count; i++) {
    free(w->folders[i].path);
    free(w->folders[i].real_path);
  }
  free(w->folders);
  pthread_mutex_destroy(&w->lock);
  free(w);
}

EXPORT int chez_file_notify_add(watcher *w, const char *path, int *watch) {
  return system_add(w, path, watch);
}

EXPORT int chez_file_notify_remove(watcher *w, int watch) { return system_remove(w, watch); }

/* 1 when events are ready, 0 after the time, a wake or a signal, or a
   negative errno. Wakes are drained as they are seen, so one wake ends one
   wait, and a wake made while none waits ends the next. */
EXPORT int chez_file_notify_wait(watcher *w, int milliseconds) {
  struct pollfd fds[2] = {{.fd = system_descriptor(w), .events = POLLIN},
                          {.fd = w->wake[0], .events = POLLIN}};
  int n = poll(fds, 2, milliseconds);
  if (n < 0) return errno == EINTR ? 0 : -errno;
  if (fds[1].revents) {
    char drain[64];
    while (read(w->wake[0], drain, sizeof drain) > 0) {
    }
  }
  return (fds[0].revents & POLLIN) != 0;
}

EXPORT int chez_file_notify_wake(watcher *w) {
  char one = 1;
  /* A full pipe already holds a wake. */
  if (write(w->wake[1], &one, 1) < 0 && errno != EAGAIN) return errno;
  return 0;
}

EXPORT long chez_file_notify_read(watcher *w, uint8_t *out, size_t size) {
  return system_read(w, out, size);
}

/* The folders as records with no kind, as many as fit; returns the length
   all of them need, so a caller whose buffer was too small asks again. */
EXPORT size_t chez_file_notify_folders(watcher *w, uint8_t *out, size_t size) {
  pthread_mutex_lock(&w->lock);
  size_t used = 0, needed = 0;
  for (size_t i = 0; i < w->folder_count; i++) {
    folder *f = &w->folders[i];
    size_t length = strlen(f->path);
    needed += 12 + ((length + 3) & ~(size_t)3);
    if (needed <= size) used += put_record(out + used, size - used, f->watch, 0, f->path, length);
  }
  pthread_mutex_unlock(&w->lock);
  return needed;
}

EXPORT int chez_file_notify_error_class(int error) {
  if (error == ENOENT) return ERROR_NOT_FOUND;
  if (error == EACCES || error == EPERM) return ERROR_REFUSED;
  if (error == EMFILE || error == ENFILE || system_limit_error(error)) return ERROR_LIMIT;
  if (error == ENOTSUP) return ERROR_UNSUPPORTED;
  return ERROR_OTHER;
}

EXPORT void chez_file_notify_strerror(int error, char *out, size_t size) {
  snprintf(out, size, "%s", strerror(error));
}
