#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include "notify.h"

/* An event the stream's callback kept: one on a watched folder's own path
   (name NULL), or on an entry of one. */
typedef struct pending {
  int watch;
  char *name;
  FSEventStreamEventFlags flags;
} pending;

/* What the library last saw of an entry it reported. FSEvents keeps
   Created and Modified set on a path's later events, so its flags alone
   cannot tell a change from a creation, nor a write from a chmod. */
typedef struct entry {
  int watch;
  char *name;
  ino_t inode;
  struct timespec modified;
  struct entry *next;
} entry;

#define PENDING_CAPACITY 16384
#define ENTRY_BUCKETS 1024

struct system {
  int events[2];
  dispatch_queue_t queue;
  FSEventStreamRef stream;
  /* Serializes rebuilding the stream; never held with the watcher's lock
     waited on, since stopping a stream waits for its callback. */
  pthread_mutex_t stream_lock;
  /* Guards the entries, which readers and removals change. */
  pthread_mutex_t read_lock;
  int next_watch;
  /* The current event id when a stream started from now, which such a
     stream reports as its latest until its first callback. */
  FSEventStreamEventId started;
  /* Guarded by the watcher's lock. */
  pending ring[PENDING_CAPACITY];
  size_t head, count;
  int overflowed;
  entry *entries[ENTRY_BUCKETS];
};

static const FSEventStreamEventFlags lost =
    kFSEventStreamEventFlagUserDropped | kFSEventStreamEventFlagKernelDropped;

static int set_flags(int fd) {
  int fdflags = fcntl(fd, F_GETFD);
  int flflags = fcntl(fd, F_GETFL);
  if (fdflags < 0 || flflags < 0 || fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0 ||
      fcntl(fd, F_SETFL, flflags | O_NONBLOCK) < 0)
    return errno;
  return 0;
}

int system_open(watcher *w) {
  struct system *s = calloc(1, sizeof *s);
  if (!s) return ENOMEM;
  s->events[0] = s->events[1] = -1;
  int e = pipe(s->events) < 0 ? errno : 0;
  if (!e) e = set_flags(s->events[0]);
  if (!e) e = set_flags(s->events[1]);
  if (e) {
    if (s->events[0] >= 0) close(s->events[0]);
    if (s->events[1] >= 0) close(s->events[1]);
    free(s);
    return e;
  }
  s->queue = dispatch_queue_create("chez-file-notify", DISPATCH_QUEUE_SERIAL);
  pthread_mutex_init(&s->stream_lock, NULL);
  pthread_mutex_init(&s->read_lock, NULL);
  s->next_watch = 1;
  w->system = s;
  return 0;
}

static void nothing(void *context) { (void)context; }

/* Once this returns, no callback of the stream runs or will run. Returns
   the id a stream that goes on from this one starts after: the last event
   it delivered, read once nothing more can come, else where it started. */
static FSEventStreamEventId end_stream(struct system *s) {
  if (!s->stream) return kFSEventStreamEventIdSinceNow;
  FSEventStreamStop(s->stream);
  FSEventStreamInvalidate(s->stream);
  dispatch_sync_f(s->queue, NULL, nothing);
  FSEventStreamEventId latest = FSEventStreamGetLatestEventId(s->stream);
  FSEventStreamRelease(s->stream);
  s->stream = NULL;
  return latest == kFSEventStreamEventIdSinceNow ? s->started : latest;
}

static void free_entries(struct system *s, int watch) {
  for (size_t b = 0; b < ENTRY_BUCKETS; b++) {
    entry **at = &s->entries[b];
    while (*at) {
      entry *e = *at;
      if (watch < 0 || e->watch == watch) {
        *at = e->next;
        free(e->name);
        free(e);
      } else {
        at = &e->next;
      }
    }
  }
}

void system_close(watcher *w) {
  struct system *s = w->system;
  end_stream(s);
  dispatch_release(s->queue);
  close(s->events[0]);
  close(s->events[1]);
  for (size_t i = 0; i < s->count; i++) free(s->ring[(s->head + i) % PENDING_CAPACITY].name);
  free_entries(s, -1);
  pthread_mutex_destroy(&s->stream_lock);
  pthread_mutex_destroy(&s->read_lock);
  free(s);
}

int system_descriptor(watcher *w) { return w->system->events[0]; }

int system_limit_error(int error) {
  (void)error;
  return 0;
}

static int is_under(const char *path, const char *folder) {
  size_t n = strlen(folder);
  return strncmp(path, folder, n) == 0 && (path[n] == '/' || (n == 1 && folder[0] == '/'));
}

static folder *folder_at(watcher *w, const char *path, size_t length) {
  for (size_t i = 0; i < w->folder_count; i++) {
    const char *real = w->folders[i].real_path;
    if (strlen(real) == length && strncmp(real, path, length) == 0) return &w->folders[i];
  }
  return NULL;
}

static void signal_events(struct system *s) {
  char one = 1;
  /* A full pipe already says events are ready. */
  (void)!write(s->events[1], &one, 1);
}

static int keep(struct system *s, int watch, const char *name, FSEventStreamEventFlags flags) {
  if (s->count == PENDING_CAPACITY) {
    s->overflowed = 1;
    return 1;
  }
  char *copy = NULL;
  if (name && !(copy = strdup(name))) {
    s->overflowed = 1;
    return 1;
  }
  s->ring[(s->head + s->count++) % PENDING_CAPACITY] = (pending){watch, copy, flags};
  return 1;
}

/* Runs on the stream's queue, never in Scheme. FSEvents reports a root's
   whole subtree, so only events on a watched folder or on an entry of one
   are kept, and only those wake a reader. */
static void callback(ConstFSEventStreamRef stream, void *info, size_t n, void *event_paths,
                     const FSEventStreamEventFlags flags[], const FSEventStreamEventId ids[]) {
  (void)stream;
  watcher *w = info;
  struct system *s = w->system;
  char **paths = event_paths;
  int kept = 0;
  pthread_mutex_lock(&w->lock);
  for (size_t i = 0; i < n; i++) {
    const char *path = paths[i];
    if (flags[i] & lost) {
      s->overflowed = kept = 1;
      continue;
    }
    if (flags[i] & kFSEventStreamEventFlagMustScanSubDirs) {
      for (size_t k = 0; k < w->folder_count; k++) {
        const char *real = w->folders[k].real_path;
        if (strcmp(real, path) == 0 || is_under(real, path)) s->overflowed = kept = 1;
      }
      continue;
    }
    folder *self = folder_at(w, path, strlen(path));
    if (self && ids[i] > self->since) kept |= keep(s, self->watch, NULL, flags[i]);
    const char *slash = strrchr(path, '/');
    if (slash && slash[1]) {
      folder *parent = folder_at(w, path, slash == path ? 1 : (size_t)(slash - path));
      if (parent && ids[i] > parent->since) kept |= keep(s, parent->watch, slash + 1, flags[i]);
    }
  }
  if (kept) signal_events(s);
  pthread_mutex_unlock(&w->lock);
}

/* FSEvents reports a root's whole subtree, so a folder under another is
   no root of its own. */
static CFArrayRef roots_of(watcher *w) {
  CFMutableArrayRef roots = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
  if (!roots) return NULL;
  for (size_t i = 0; i < w->folder_count; i++) {
    const char *real = w->folders[i].real_path;
    int covered = 0;
    for (size_t k = 0; k < w->folder_count && !covered; k++)
      covered = k != i && is_under(real, w->folders[k].real_path);
    if (covered) continue;
    CFStringRef root = CFStringCreateWithFileSystemRepresentation(NULL, real);
    if (!root) {
      CFRelease(roots);
      return NULL;
    }
    CFArrayAppendValue(roots, root);
    CFRelease(root);
  }
  return roots;
}

/* Goes on from where the old stream ended, so the old folders lose no
   event and see none twice; the history this replays to a folder added
   since is older than the folder and dropped by the callback. The old
   stream is stopped first, so two never overlap. Called with the stream
   lock held and the watcher's lock not held. */
static int rebuild(watcher *w) {
  struct system *s = w->system;
  FSEventStreamEventId since = end_stream(s);
  if (since == kFSEventStreamEventIdSinceNow) s->started = FSEventsGetCurrentEventId();
  pthread_mutex_lock(&w->lock);
  CFArrayRef roots = w->folder_count ? roots_of(w) : NULL;
  int empty = w->folder_count == 0;
  pthread_mutex_unlock(&w->lock);
  if (empty) return 0;
  if (!roots) return ENOMEM;
  FSEventStreamContext context = {0, w, NULL, NULL, NULL};
  s->stream = FSEventStreamCreate(NULL, callback, &context, roots, since, 0.05,
                                  kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer);
  CFRelease(roots);
  if (!s->stream) return EIO;
  FSEventStreamSetDispatchQueue(s->stream, s->queue);
  if (!FSEventStreamStart(s->stream)) {
    FSEventStreamInvalidate(s->stream);
    FSEventStreamRelease(s->stream);
    s->stream = NULL;
    return EIO;
  }
  return 0;
}

int system_add(watcher *w, const char *path, int *watch) {
  struct system *s = w->system;
  int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return errno;
  struct stat st;
  char real[MAXPATHLEN];
  int e = fstat(fd, &st) < 0 || fcntl(fd, F_GETPATH, real) < 0 ? errno : 0;
  close(fd);
  if (e) return e;
  pthread_mutex_lock(&s->stream_lock);
  pthread_mutex_lock(&w->lock);
  folder *known = find_folder_by_identity(w, st.st_dev, st.st_ino);
  int added = 0;
  if (known) {
    *watch = known->watch;
  } else {
    *watch = s->next_watch++;
    e = add_folder(w, *watch, path, st.st_dev, st.st_ino, real);
    added = !e;
    if (added) find_folder(w, *watch)->since = FSEventsGetCurrentEventId();
  }
  pthread_mutex_unlock(&w->lock);
  if (added && (e = rebuild(w))) {
    pthread_mutex_lock(&w->lock);
    remove_folder(w, *watch);
    pthread_mutex_unlock(&w->lock);
    rebuild(w);
  }
  pthread_mutex_unlock(&s->stream_lock);
  return e;
}

int system_remove(watcher *w, int watch) {
  struct system *s = w->system;
  pthread_mutex_lock(&s->stream_lock);
  pthread_mutex_lock(&w->lock);
  int found = find_folder(w, watch) != NULL;
  remove_folder(w, watch);
  pthread_mutex_unlock(&w->lock);
  int e = found ? rebuild(w) : 0;
  pthread_mutex_unlock(&s->stream_lock);
  if (found) {
    pthread_mutex_lock(&s->read_lock);
    free_entries(s, watch);
    pthread_mutex_unlock(&s->read_lock);
  }
  return e;
}

static size_t bucket_of(int watch, const char *name) {
  size_t h = (size_t)watch * 2654435761u;
  for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = h * 31 + *p;
  return h % ENTRY_BUCKETS;
}

static entry **entry_at(struct system *s, int watch, const char *name) {
  entry **at = &s->entries[bucket_of(watch, name)];
  while (*at && !((*at)->watch == watch && strcmp((*at)->name, name) == 0)) at = &(*at)->next;
  return at;
}

static int same_time(struct timespec a, struct timespec b) {
  return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int entry_kind(struct system *s, int watch, const char *folder_path, const char *name,
                      FSEventStreamEventFlags flags) {
  char path[MAXPATHLEN];
  if ((size_t)snprintf(path, sizeof path, "%s/%s", folder_path, name) >= sizeof path) return -1;
  struct stat st;
  int present = lstat(path, &st) == 0;
  entry **at = entry_at(s, watch, name);
  entry *known = *at;
  if (!present) {
    if (known) {
      *at = known->next;
      free(known->name);
      free(known);
      return KIND_DELETED;
    }
    return flags & (kFSEventStreamEventFlagItemRemoved | kFSEventStreamEventFlagItemRenamed |
                    kFSEventStreamEventFlagItemCreated)
               ? KIND_DELETED
               : -1;
  }
  int kind;
  if (!known) {
    if (flags & (kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemRenamed))
      kind = KIND_CREATED;
    else if (flags & kFSEventStreamEventFlagItemModified)
      kind = KIND_CHANGED;
    else
      return -1;
    entry *e = malloc(sizeof *e);
    char *copy = strdup(name);
    if (!e || !copy) {
      free(e);
      free(copy);
      return kind;
    }
    *e = (entry){watch, copy, st.st_ino, st.st_mtimespec, NULL};
    *at = e;
    return kind;
  }
  if (known->inode != st.st_ino)
    kind = KIND_CREATED;
  else if (!same_time(known->modified, st.st_mtimespec))
    kind = KIND_CHANGED;
  else
    return -1;
  known->inode = st.st_ino;
  known->modified = st.st_mtimespec;
  return kind;
}

/* The folder is gone when nothing at its path is the folder watched. */
static int folder_gone(const folder *f) {
  struct stat st;
  return lstat(f->real_path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_dev != f->device ||
         st.st_ino != f->inode;
}

static size_t record_size(const pending *p) {
  return 12 + (p->name ? (strlen(p->name) + 3) & ~(size_t)3 : 0);
}

long system_read(watcher *w, uint8_t *out, size_t size) {
  struct system *s = w->system;
  pthread_mutex_lock(&s->read_lock);
  size_t used = 0, n = 0, room = size;
  pthread_mutex_lock(&w->lock);
  pending *taken = s->count ? malloc(s->count * sizeof *taken) : NULL;
  if (s->count && !taken) {
    pthread_mutex_unlock(&w->lock);
    pthread_mutex_unlock(&s->read_lock);
    return -ENOMEM;
  }
  if (s->overflowed && room >= 12) {
    s->overflowed = 0;
    used += put_record(out, room, -1, KIND_OVERFLOW, NULL, 0);
    room -= 12;
  }
  while (s->count && record_size(&s->ring[s->head]) <= room) {
    taken[n] = s->ring[s->head];
    room -= record_size(&taken[n++]);
    s->head = (s->head + 1) % PENDING_CAPACITY;
    s->count--;
  }
  if (!s->count && !s->overflowed) {
    char drain[256];
    while (read(s->events[0], drain, sizeof drain) > 0) {
    }
  }
  pthread_mutex_unlock(&w->lock);
  for (size_t i = 0; i < n; i++) {
    pending *p = &taken[i];
    char folder_path[MAXPATHLEN];
    int kind = -1;
    pthread_mutex_lock(&w->lock);
    folder *f = find_folder(w, p->watch);
    if (f && !p->name) {
      if (folder_gone(f)) {
        remove_folder(w, p->watch);
        kind = KIND_STOPPED;
      }
    } else if (f) {
      snprintf(folder_path, sizeof folder_path, "%s", f->real_path);
    }
    pthread_mutex_unlock(&w->lock);
    if (kind == KIND_STOPPED) {
      free_entries(s, p->watch);
    } else if (f && p->name) {
      kind = entry_kind(s, p->watch, folder_path, p->name, p->flags);
    }
    if (kind >= 0)
      used += put_record(out + used, size - used, p->watch, kind, p->name,
                         p->name ? strlen(p->name) : 0);
    free(p->name);
  }
  pthread_mutex_unlock(&s->read_lock);
  free(taken);
  return (long)used;
}
