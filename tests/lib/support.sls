(library (support)
  (export with-folder write-file append-file now events-until quiet-events has? any-event?
    open-descriptors make-folder)
  (import (chezscheme) (file-notify))

  (define getpid (begin (load-shared-object #f) (foreign-procedure "getpid" () int)))

  (define counter 0)

  (define (remove-tree path)
    (if (and (file-directory? path) (not (file-symbolic-link? path)))
        (begin
          (for-each (lambda (name) (remove-tree (path-build path name))) (directory-list path))
          (delete-directory path))
        (delete-file path)))

  (define (make-folder path)
    (mkdir path)
    path)

  (define (with-folder proc)
    (set! counter (+ counter 1))
    (let ([path (format "~a/file-notify-test-~a-~a" (or (getenv "TMPDIR") "/tmp") (getpid) counter)])
      (make-folder path)
      (dynamic-wind void (lambda () (proc path)) (lambda () (remove-tree path)))))

  (define (write-file path text)
    (call-with-output-file path (lambda (p) (display text p)) 'replace))

  (define (append-file path text)
    (call-with-output-file path (lambda (p) (display text p)) 'append))

  (define (now)
    (let ([t (current-time 'time-monotonic)])
      (+ (time-second t) (/ (time-nanosecond t) 1e9))))

  ;; The events read until done? holds for them or the seconds pass.
  (define (events-until w done? seconds)
    (let ([end (+ (now) seconds)])
      (let loop ([events '()])
        (let ([left (- end (now))])
          (if (or (done? events) (<= left 0))
              events
              (begin
                (watcher-wait w left)
                (loop (append events (watcher-read w)))))))))

  ;; The events read until none come for the given seconds.
  (define (quiet-events w seconds)
    (let loop ([events '()])
      (if (watcher-wait w seconds)
          (loop (append events (watcher-read w)))
          (append events (watcher-read w)))))

  (define (has? events watch kind name)
    (exists (lambda (e)
              (and (eqv? watch (watcher-event-watch e))
                   (eq? kind (watcher-event-kind e))
                   (equal? name (watcher-event-name e))))
            events))

  (define (any-event? events pred) (exists pred events))

  (define (open-descriptors) (length (directory-list "/dev/fd"))))
