# chez-file-notify

Watch folders from threaded Chez Scheme 10.4.1 and read what happens to their entries: one interface, with inotify on Linux and FSEvents on macOS behind it.

iOS has neither. The library loads there, and `open-watcher` raises `&file-notify-unsupported`, a subtype of `&i/o`, so a caller that takes any i/o error as "cannot watch" takes it too.

```scheme
(import (chezscheme) (file-notify))

(define w (open-watcher))
(define notes (watcher-add! w "/home/ada/notes"))

(let loop ()
  (when (watcher-wait w #f)
    (for-each (lambda (e)
                (printf "~a ~a\n" (watcher-event-kind e) (watcher-event-name e)))
              (watcher-read w)))
  (loop))
```

| Form | What it does |
|---|---|
| `(open-watcher)` | a new watcher |
| `(watcher-close! w)` | closes `w`; closing twice does nothing. The system's watcher ends, with every watch, when every watcher made from it is closed |
| `(watcher-add! w folder)` | watches the folder at the path `folder`, a string, and returns its watch, a fixnum. A folder already watched, by this path or another (the same device and inode), gives the watch it has. Raises `&i/o-file-does-not-exist`, `&i/o-file-protection` or `&i/o-filename` with the system's message and the path, and `&file-notify-limit` when the system's limit on watches or descriptors is reached |
| `(watcher-remove! w watch)` | ends the watch, for every caller given it; a watch already ended does nothing |
| `(watcher-folders w)` | the paths of the folders watched, as each was first added |
| `(watcher-wait w seconds)` | waits until events are ready to read or a wake comes, `seconds` at most, or with no limit when `seconds` is `#f`; `#t` when events are ready, else `#f`. Other threads may collect meanwhile |
| `(watcher-wake! w)` | makes a waiting `watcher-wait` return, from any thread; wakes made while none waits end the next wait |
| `(watcher-read w)` | the events ready, oldest first, without waiting: as many as fit in 64 KiB, so a caller reads again until it gets `'()` |
| `watcher-event-watch`, `watcher-event-kind`, `watcher-event-name` | an event's watch (`#f` for an overflow that concerns every watch), its kind, and the name of the entry in the folder, or `#f` for the folder itself |
| `(watcher->shared w)`, `(shared->watcher n)` | an integer that owns one reference to `w`'s system watcher, and a watcher on such an integer: for a thread that may be handed only plain data, which closes its watcher when done |
| `&file-notify-unsupported`, `make-file-notify-unsupported`, `file-notify-unsupported?` | the condition `open-watcher` raises where the system has nothing to watch with; a subtype of `&i/o` |
| `&file-notify-limit`, `make-file-notify-limit`, `file-notify-limit?` | the condition raised when a system limit refuses a watcher or a watch; a subtype of `&i/o`, so a caller that takes any i/o error as "cannot watch, poll instead" takes it too |

Kinds are `created`, `changed`, `deleted`, `stopped` and `overflow`. A watch covers the folder's direct entries and changes to their contents, not subfolders' entries. `stopped` means the watched folder was deleted or moved: the watch has ended, and nothing more comes under its old or its new name. `overflow` means events were lost and the folder must be read again.

Adding and removing watches, reading and waiting may happen on different threads at once, on watchers made from one system watcher. Each thread closes only its own watcher. Memory handed to C is an immobile bytevector the collector frees, so a raise anywhere frees nothing twice.

## The two systems

On Linux a watcher is an inotify instance watching each folder for writes closed, modifications, creations, deletions and moves in and out, and for the folder's own deletion or move; the kernel's own limits apply (`fs.inotify.max_user_watches` and `max_user_instances`), and reaching one raises `&file-notify-limit`. A queue overflow is an `overflow` event.

On macOS a watcher is one FSEvents stream over the folders watched, scheduled on a dispatch queue of its own. It holds no descriptor per folder or per path component, so it has no limit of its own. FSEvents reports a folder's whole subtree, so the library keeps only events on a watched folder or on an entry of one, and only those wake a waiting thread; a folder under another watched folder is not a root of its own. Its events arrive within 0.05 seconds. FSEvents keeps a path's earlier flags on its later events, so the library derives each kind by comparing an entry with what it last saw of it, its inode and modified time: a change of metadata alone, such as a mode, reports nothing; an entry created shortly before the folder was added and then changed may read as `created`. Events lost by the system (`MustScanSubDirs` on a watched folder or above it, `UserDropped`, `KernelDropped`) are an `overflow` event. A folder the user's privacy settings keep the program from reading, as Desktop and Documents can be, is added without error and reports nothing. A child forked without `exec` must not use a watcher: FSEvents objects do not survive a fork.

Not covered, as Emacs's `file-notify`, libuv, Rust's notify and Go's fsnotify cover some of them: changes of attributes alone, pairing the two names of a rename, recursive watches, and watches on a single file (watch its folder and pick out its name). Nothing in the interface blocks adding them.

## Building and testing

```sh
make SCHEME=/path/to/chez-10.4.1/scheme build
make SCHEME=/path/to/chez-10.4.1/scheme test
make SCHEME=/path/to/chez-10.4.1/scheme sanitize
```

It builds and runs on Linux and on macOS 11 or later, with a C compiler as `cc` (on macOS, Xcode's command-line tools, for CoreServices). `make static` builds `build/static/SYSTEM/libchez-file-notify.a`, for a program that links this library's C; `CC`, `AR` and `CFLAGS` choose the compiler, and `SYSTEM=ios` builds iOS's. The program must keep its names where `dlsym` finds them: `-rdynamic` and `--whole-archive` on Linux, `-force_load` and `-framework CoreServices` on macOS, and no `strip` that removes them. `make test-static` links such a Chez and runs the tests on it, and `make test-ios` tests iOS's refusal. `make sanitize` preloads the sanitizer runtimes with `LD_PRELOAD`, which macOS ignores, so it runs on Linux only. Programs import `(file-notify)` with `--libdirs /path/to/chez-file-notify/src::/path/to/chez-file-notify/build/obj/src`; a program that keeps compiled code out of the library's folder builds the shared object beside the source with `make OBJ=. src/file-notify/libchez-file-notify.so`. `CAP` prefixes every build and test process.
