;; Where the system watches folders, a watcher is never refused for that;
;; make test-ios runs this on one that does not.
(import (chezscheme) (file-notify) (check))

(define watches? (not (equal? (getenv "CHEZ_FILE_NOTIFY_WATCHES") "no")))

(define (raised thunk)
  (guard (c [#t c]) (thunk) #f))

(test "a watcher is refused with a condition of its own exactly where nothing can watch"
  (let ([c (raised (lambda () (watcher-close! (open-watcher))))])
    (check-equal? (not watches?)
      (and (file-notify-unsupported? c)
           (i/o-error? c)
           (eq? 'open-watcher (condition-who c))
           (equal? "this system watches no folders" (condition-message c))))))

(test-exit)
