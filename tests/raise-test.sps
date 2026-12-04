(import (chezscheme) (file-notify) (check) (support))

;; A program may deliver a quit as a continuable raise from a timer, which
;; lands wherever the timer finds the code. A guard with no clause for it,
;; inside one that has one, re-raises by re-entering the raise's dynamic
;; extent, so a winder inside runs twice.
(define armed #f)

(timer-interrupt-handler
  (lambda ()
    (when armed
      (set! armed #f)
      (raise-continuable 'quit))))

(define (raised-during k thunk)
  (guard (c [(symbol? c) #t])
    (guard (c [(string? c) #f])
      (set! armed #t)
      (set-timer (+ 1 (mod (* k 7919) 997)))
      (thunk)
      (set! armed #f)
      #f)))

(test "a raise that lands inside a call and is re-raised by a guard leaves the memory the call used whole"
  (with-folder
    (lambda (folder)
      (let ([w (open-watcher)])
        (do ([k 0 (+ k 1)]) ((= k 2000))
          (raised-during k
            (lambda ()
              (do ([i 0 (+ i 1)]) ((= i 10))
                (let ([watch (watcher-add! w folder)])
                  (watcher-read w)
                  (watcher-folders w)
                  (watcher-remove! w watch))))))
        (collect (collect-maximum-generation))
        (check (fixnum? (watcher-add! w folder)))
        (check-equal? (list folder) (watcher-folders w))
        (watcher-close! w)))))

(test-exit)
