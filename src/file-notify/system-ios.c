/* iOS has neither inotify nor FSEvents. */
#include <errno.h>

#include "notify.h"

int system_open(watcher *w) {
  (void)w;
  return ENOTSUP;
}

/* No watcher opens, so nothing below is reached. */
void system_close(watcher *w) { (void)w; }

int system_descriptor(watcher *w) {
  (void)w;
  return -1;
}

int system_add(watcher *w, const char *path, int *watch) {
  (void)w;
  (void)path;
  (void)watch;
  return ENOTSUP;
}

int system_remove(watcher *w, int watch) {
  (void)w;
  (void)watch;
  return ENOTSUP;
}

long system_read(watcher *w, uint8_t *out, size_t size) {
  (void)w;
  (void)out;
  (void)size;
  return -ENOTSUP;
}

int system_limit_error(int error) {
  (void)error;
  return 0;
}
