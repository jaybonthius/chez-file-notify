#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "notify.h"

struct system {
  int inotify;
};

#define MASK                                                                                  \
  (IN_CLOSE_WRITE | IN_MODIFY | IN_CREATE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM |       \
   IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR)

int system_open(watcher *w) {
  w->system = malloc(sizeof *w->system);
  if (!w->system) return ENOMEM;
  w->system->inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (w->system->inotify < 0) {
    int e = errno;
    free(w->system);
    return e;
  }
  return 0;
}

void system_close(watcher *w) {
  close(w->system->inotify);
  free(w->system);
}

int system_descriptor(watcher *w) { return w->system->inotify; }

int system_limit_error(int error) { return error == ENOSPC; }

/* The kernel gives a folder watched again, by any path, the watch it has. */
int system_add(watcher *w, const char *path, int *watch) {
  pthread_mutex_lock(&w->lock);
  int wd = inotify_add_watch(w->system->inotify, path, MASK);
  int e = wd < 0 ? errno : 0;
  if (!e && !find_folder(w, wd)) {
    struct stat s;
    e = stat(path, &s) < 0 ? errno : add_folder(w, wd, path, s.st_dev, s.st_ino, NULL);
    if (e) inotify_rm_watch(w->system->inotify, wd);
  }
  pthread_mutex_unlock(&w->lock);
  if (!e) *watch = wd;
  return e;
}

/* A watch already gone, as one the kernel ended with its folder, is no
   error. The kernel's IN_IGNORED for it then names no folder and is
   dropped. */
int system_remove(watcher *w, int watch) {
  pthread_mutex_lock(&w->lock);
  if (find_folder(w, watch)) {
    remove_folder(w, watch);
    inotify_rm_watch(w->system->inotify, watch);
  }
  pthread_mutex_unlock(&w->lock);
  return 0;
}

static int kind_of(uint32_t mask) {
  if (mask & IN_Q_OVERFLOW) return KIND_OVERFLOW;
  if (mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) return KIND_STOPPED;
  if (mask & (IN_CLOSE_WRITE | IN_MODIFY)) return KIND_CHANGED;
  if (mask & (IN_CREATE | IN_MOVED_TO)) return KIND_CREATED;
  if (mask & (IN_DELETE | IN_MOVED_FROM)) return KIND_DELETED;
  return -1;
}

/* An inotify event takes at least as many bytes as its record, so reading
   no more than out holds never gives more records than fit. */
long system_read(watcher *w, uint8_t *out, size_t size) {
  char *buffer = malloc(size);
  if (!buffer) return -ENOMEM;
  ssize_t n;
  do n = read(w->system->inotify, buffer, size);
  while (n < 0 && errno == EINTR);
  if (n < 0) {
    int e = errno;
    free(buffer);
    return e == EAGAIN ? 0 : -e;
  }
  size_t used = 0;
  pthread_mutex_lock(&w->lock);
  for (ssize_t at = 0; at < n;) {
    struct inotify_event *e = (struct inotify_event *)(buffer + at);
    at += sizeof *e + e->len;
    int kind = kind_of(e->mask);
    if (kind == KIND_OVERFLOW) {
      used += put_record(out + used, size - used, -1, kind, NULL, 0);
    } else if (kind >= 0 && find_folder(w, e->wd)) {
      if (kind == KIND_STOPPED) {
        /* A moved folder stays watched under its new name unless removed,
           and would report its entries under the old one. */
        if (e->mask & IN_MOVE_SELF) inotify_rm_watch(w->system->inotify, e->wd);
        remove_folder(w, e->wd);
        used += put_record(out + used, size - used, e->wd, kind, NULL, 0);
      } else if (e->len) {
        used += put_record(out + used, size - used, e->wd, kind, e->name, strlen(e->name));
      }
    }
  }
  pthread_mutex_unlock(&w->lock);
  free(buffer);
  return (long)used;
}
