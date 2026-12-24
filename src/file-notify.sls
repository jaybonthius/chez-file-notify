(library (file-notify)
  (export open-watcher watcher? watcher-close!
          watcher-add! watcher-remove! watcher-folders
          watcher-wait watcher-wake! watcher-read
          watcher->shared shared->watcher
          watcher-event? watcher-event-watch watcher-event-kind watcher-event-name
          &file-notify-limit make-file-notify-limit file-notify-limit?
          &file-notify-unsupported make-file-notify-unsupported file-notify-unsupported?)
  (import (chezscheme))

  ;; The shared object is built beside this library's compiled object, or,
  ;; for a program that keeps compiled code out of the library's folder,
  ;; beside its source (make OBJ=. src/file-notify/libchez-file-notify.so).
  (define shared-object
    (begin
      (load-shared-object #f)
      (unless (foreign-entry? "chez_file_notify_open")
        (let ([name "file-notify/libchez-file-notify.so"])
          (let loop ([directories (library-directories)])
            (cond
              [(null? directories)
               (errorf 'file-notify "~a is in none of the library directories ~s" name
                 (library-directories))]
              [(find file-exists? (list (path-build (cdar directories) name) (path-build (caar directories) name)))
               => load-shared-object]
              [else (loop (cdr directories))]))))))

  (define-condition-type &file-notify-limit &i/o
    make-file-notify-limit file-notify-limit?)

  (define-condition-type &file-notify-unsupported &i/o
    make-file-notify-unsupported file-notify-unsupported?)

  ;; Every call that takes Scheme memory takes an immobile bytevector, so a
  ;; collection on another thread never moves what C reads or writes, and
  ;; the collector frees it, whatever unwinds the call.
  (define c-open (foreign-procedure "chez_file_notify_open" (uptr) uptr))
  (define c-share (foreign-procedure "chez_file_notify_share" (uptr) void))
  (define c-close (foreign-procedure "chez_file_notify_close" (uptr) void))
  ;; Adding and removing rebuild macOS's stream, which can take a while, so
  ;; other threads may collect meanwhile.
  (define c-add (foreign-procedure __collect_safe "chez_file_notify_add" (uptr uptr uptr) int))
  (define c-remove (foreign-procedure __collect_safe "chez_file_notify_remove" (uptr int) int))
  (define c-wait (foreign-procedure __collect_safe "chez_file_notify_wait" (uptr int) int))
  (define c-wake (foreign-procedure "chez_file_notify_wake" (uptr) int))
  (define c-read (foreign-procedure "chez_file_notify_read" (uptr uptr size_t) long))
  (define c-folders (foreign-procedure "chez_file_notify_folders" (uptr uptr size_t) size_t))
  (define c-error-class (foreign-procedure "chez_file_notify_error_class" (int) int))
  (define c-strerror (foreign-procedure "chez_file_notify_strerror" (int uptr size_t) void))

  (define kinds '#(created changed deleted stopped overflow))
  (define read-size 65536)

  (define (address bv) (object->reference-address bv))

  (define (int-cell) (make-immobile-bytevector 4 0))
  (define (int-cell-ref bv) (bytevector-s32-native-ref bv 0))

  (define (c-string->string bv)
    (let loop ([n 0])
      (if (fx= 0 (bytevector-u8-ref bv n))
          (utf8->string (let ([s (make-bytevector n)]) (bytevector-copy! bv 0 s 0 n) s))
          (loop (fx+ n 1)))))

  (define (message errno)
    (let ([bv (make-immobile-bytevector 256 0)])
      (c-strerror errno (address bv) 256)
      (c-string->string bv)))

  (define error-classes '#(other not-found refused limit unsupported))

  (define (error-class errno) (vector-ref error-classes (c-error-class errno)))

  (define (system-error who errno irritants)
    (let ([class (error-class errno)])
      (raise (condition (case class
                          [(limit) (make-file-notify-limit)]
                          [(unsupported) (make-file-notify-unsupported)]
                          [else (make-error)])
                        (make-who-condition who)
                        (make-message-condition
                          (if (eq? class 'unsupported) "this system watches no folders" (message errno)))
                        (make-irritants-condition irritants)))))

  (define (path-error who path errno)
    (raise (condition (case (error-class errno)
                        [(not-found) (make-i/o-file-does-not-exist-error path)]
                        [(refused) (make-i/o-file-protection-error path)]
                        [(limit) (make-file-notify-limit)]
                        [else (make-i/o-filename-error path)])
                      (make-who-condition who) (make-message-condition (message errno))
                      (make-irritants-condition (list path)))))

  (define-record-type (watcher make-watcher watcher?)
    (sealed #t)
    (fields (mutable pointer)))

  (define-record-type watcher-event
    (sealed #t)
    (fields watch kind name))

  (define (check-open who w)
    (unless (watcher? w)
      (assertion-violation who "not a watcher" w))
    (when (eqv? (watcher-pointer w) 0)
      (assertion-violation who "the watcher is closed" w)))

  (define (open-watcher)
    (let* ([error (int-cell)] [pointer (c-open (address error))])
      (when (eqv? pointer 0)
        (system-error 'open-watcher (int-cell-ref error) '()))
      (make-watcher pointer)))

  (define (watcher-close! w)
    (unless (watcher? w)
      (assertion-violation 'watcher-close! "not a watcher" w))
    (let ([pointer (watcher-pointer w)])
      (unless (eqv? pointer 0)
        (watcher-pointer-set! w 0)
        (c-close pointer))))

  (define (watcher->shared w)
    (check-open 'watcher->shared w)
    (c-share (watcher-pointer w))
    (watcher-pointer w))

  (define (shared->watcher n)
    (unless (and (integer? n) (exact? n) (positive? n))
      (assertion-violation 'shared->watcher "not a shared watcher" n))
    (make-watcher n))

  (define (watcher-add! w folder)
    (check-open 'watcher-add! w)
    (unless (string? folder)
      (assertion-violation 'watcher-add! "not a string" folder))
    (let* ([utf8 (string->utf8 folder)]
           [path (make-immobile-bytevector (fx+ (bytevector-length utf8) 1) 0)]
           [watch (int-cell)])
      (bytevector-copy! utf8 0 path 0 (bytevector-length utf8))
      (let ([errno (c-add (watcher-pointer w) (address path) (address watch))])
        (keep-live path)
        (keep-live watch)
        (unless (fx= errno 0) (path-error 'watcher-add! folder errno))
        (int-cell-ref watch))))

  (define (watcher-remove! w watch)
    (check-open 'watcher-remove! w)
    (unless (fixnum? watch)
      (assertion-violation 'watcher-remove! "not a watch" watch))
    (let ([errno (c-remove (watcher-pointer w) watch)])
      (unless (fx= errno 0) (system-error 'watcher-remove! errno (list watch)))))

  (define (seconds->milliseconds seconds)
    (exact (min #x7FFFFFFF (ceiling (* seconds 1000)))))

  (define (watcher-wait w seconds)
    (check-open 'watcher-wait w)
    (unless (or (not seconds) (and (real? seconds) (>= seconds 0)))
      (assertion-violation 'watcher-wait "not a number of seconds" seconds))
    (let ([n (c-wait (watcher-pointer w) (if seconds (seconds->milliseconds seconds) -1))])
      (when (fx< n 0) (system-error 'watcher-wait (fx- n) '()))
      (fx= n 1)))

  (define (watcher-wake! w)
    (check-open 'watcher-wake! w)
    (let ([errno (c-wake (watcher-pointer w))])
      (unless (fx= errno 0) (system-error 'watcher-wake! errno '()))))

  (define (records bv size make)
    (let loop ([at 0] [acc '()])
      (if (fx>= at size)
          (reverse acc)
          (let ([watch (bytevector-s32-native-ref bv at)]
                [kind (bytevector-s32-native-ref bv (fx+ at 4))]
                [length (bytevector-s32-native-ref bv (fx+ at 8))])
            (let ([name (and (fx>= length 0)
                             (let ([s (make-bytevector length)])
                               (bytevector-copy! bv (fx+ at 12) s 0 length)
                               (utf8->string s)))])
              (loop (fx+ at 12 (if name (fxand (fx+ length 3) (fxnot 3)) 0))
                    (cons (make watch kind name) acc)))))))

  (define (watcher-read w)
    (check-open 'watcher-read w)
    (let* ([buffer (make-immobile-bytevector read-size)]
           [n (c-read (watcher-pointer w) (address buffer) read-size)])
      (when (< n 0) (system-error 'watcher-read (- n) '()))
      (records buffer n
        (lambda (watch kind name)
          (make-watcher-event (and (fx>= watch 0) watch) (vector-ref kinds kind) name)))))

  (define (watcher-folders w)
    (check-open 'watcher-folders w)
    (let loop ([size 4096])
      (let* ([buffer (make-immobile-bytevector size)]
             [needed (c-folders (watcher-pointer w) (address buffer) size)])
        (if (> needed size)
            (loop needed)
            (records buffer needed (lambda (watch kind name) name))))))

  (record-writer (record-type-descriptor watcher)
    (lambda (w p wr) (fprintf p "#<watcher ~x>" (watcher-pointer w)))))
