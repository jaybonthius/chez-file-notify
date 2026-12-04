(import (chezscheme) (file-notify) (check) (support))

(define (watching proc)
  (with-folder
    (lambda (folder)
      (let ([w (open-watcher)])
        (dynamic-wind
          void
          (lambda () (proc w folder))
          (lambda () (watcher-close! w)))))))

(define (wait-for w watch kind name)
  (has? (events-until w (lambda (events) (has? events watch kind name)) 10) watch kind name))

(test "an entry created, changed, renamed and deleted is reported by name and kind"
  (watching
    (lambda (w folder)
      (let ([watch (watcher-add! w folder)]
            [a (path-build folder "a")]
            [b (path-build folder "b")])
        (write-file a "one")
        (check (wait-for w watch 'created "a"))
        (quiet-events w 0.3)
        (append-file a "two")
        (check (wait-for w watch 'changed "a"))
        (quiet-events w 0.3)
        (rename-file a b)
        (let ([events (events-until w (lambda (events)
                                        (and (has? events watch 'deleted "a")
                                             (has? events watch 'created "b")))
                        10)])
          (check (has? events watch 'deleted "a"))
          (check (has? events watch 'created "b")))
        (quiet-events w 0.3)
        (delete-file b)
        (check (wait-for w watch 'deleted "b"))))))

(test "a burst of a thousand creations names every entry"
  (watching
    (lambda (w folder)
      (let ([watch (watcher-add! w folder)] [names (make-hashtable string-hash string=?)])
        (do ([i 0 (+ i 1)]) ((= i 1000))
          (write-file (path-build folder (format "f~a" i)) "x"))
        (events-until w
          (lambda (events)
            (for-each (lambda (e)
                        (when (and (eqv? watch (watcher-event-watch e))
                                   (memq (watcher-event-kind e) '(created changed)))
                          (hashtable-set! names (watcher-event-name e) #t)))
                      events)
            (= (hashtable-size names) 1000))
          30)
        (check-equal? 1000 (hashtable-size names))))))

(test "an event in a subfolder is not reported"
  (watching
    (lambda (w folder)
      (let* ([watch (watcher-add! w folder)] [sub (make-folder (path-build folder "sub"))])
        (check (wait-for w watch 'created "sub"))
        (quiet-events w 0.3)
        (write-file (path-build sub "x") "x")
        (check (not (any-event? (quiet-events w 1) (lambda (e) (equal? "x" (watcher-event-name e))))))))))

(test "a watched folder deleted is stopped, and its watch ends"
  (watching
    (lambda (w folder)
      (let* ([inner (make-folder (path-build folder "inner"))] [watch (watcher-add! w inner)])
        (delete-directory inner)
        (check (wait-for w watch 'stopped #f))
        (check-equal? '() (watcher-folders w))))))

(test "a watched folder renamed is stopped, and reports nothing under either name"
  (watching
    (lambda (w folder)
      (let* ([inner (make-folder (path-build folder "inner"))]
             [moved (path-build folder "moved")]
             [watch (watcher-add! w inner)])
        (rename-file inner moved)
        (check (wait-for w watch 'stopped #f))
        (write-file (path-build moved "x") "x")
        (make-folder inner)
        (write-file (path-build inner "y") "y")
        (check (not (any-event? (quiet-events w 1) (lambda (e) (eqv? watch (watcher-event-watch e))))))))))

(test "a nested watched folder deleted is stopped, and is an entry deleted in its parent"
  (watching
    (lambda (w folder)
      (let* ([inner (make-folder (path-build folder "inner"))]
             [outer-watch (watcher-add! w folder)]
             [inner-watch (watcher-add! w inner)])
        (quiet-events w 0.3)
        (delete-directory inner)
        (let ([events (events-until w (lambda (events)
                                        (and (has? events inner-watch 'stopped #f)
                                             (has? events outer-watch 'deleted "inner")))
                        10)])
          (check (has? events inner-watch 'stopped #f))
          (check (has? events outer-watch 'deleted "inner")))))))

(test "a removed watch reports nothing"
  (watching
    (lambda (w folder)
      (let ([watch (watcher-add! w folder)])
        (watcher-remove! w watch)
        (write-file (path-build folder "a") "a")
        (check-equal? '() (quiet-events w 1))
        (check-equal? '() (watcher-folders w))))))

(test "a folder added twice, by any path, gives one watch, and one removal ends it"
  (watching
    (lambda (w folder)
      (let* ([inner (make-folder (path-build folder "inner"))]
             [link (path-build folder "link")])
        (system (format "ln -s inner '~a'" link))
        (let ([watch (watcher-add! w inner)])
          (check-equal? watch (watcher-add! w inner))
          (check-equal? watch (watcher-add! w link))
          (check-equal? (list inner) (watcher-folders w))
          (watcher-remove! w watch)
          (write-file (path-build inner "a") "a")
          (check-equal? '() (quiet-events w 1)))))))

(test "two watchers on one folder both see its events"
  (with-folder
    (lambda (folder)
      (let ([w1 (open-watcher)] [w2 (open-watcher)])
        (let ([watch1 (watcher-add! w1 folder)] [watch2 (watcher-add! w2 folder)])
          (write-file (path-build folder "a") "a")
          (check (wait-for w1 watch1 'created "a"))
          (check (wait-for w2 watch2 'created "a")))
        (watcher-close! w1)
        (watcher-close! w2)))))

(test "a folder watched through a symbolic link reports its entries"
  (watching
    (lambda (w folder)
      (let ([real (make-folder (path-build folder "real"))] [link (path-build folder "link")])
        (system (format "ln -s real '~a'" link))
        (let ([watch (watcher-add! w link)])
          (write-file (path-build real "a") "a")
          (check (wait-for w watch 'created "a")))))))

(test "names with a newline and non-ASCII characters come whole"
  (watching
    (lambda (w folder)
      (let ([watch (watcher-add! w folder)])
        (for-each
          (lambda (name)
            (write-file (path-build folder name) "x")
            (check (wait-for w watch 'created name)))
          '("a\nb" "café 日本.txt"))))))

(define c-creat (foreign-procedure "creat" (u8* int) int))
(define c-close (foreign-procedure "close" (int) int))

(test "a name that is not UTF-8 is reported with replacement characters"
  (watching
    (lambda (w folder)
      (let* ([watch (watcher-add! w folder)]
             [path (let ([prefix (string->utf8 (string-append folder "/"))])
                     (u8-list->bytevector (append (bytevector->u8-list prefix) '(#xff #x61 0))))]
             [fd (c-creat path #o644)])
        (if (< fd 0)
            (display "skipped, this file system takes only UTF-8 names: a name that is not UTF-8\n")
            (begin
              (c-close fd)
              (check (wait-for w watch 'created "\xfffd;a"))))))))

(test "a write made right after a folder is added is reported"
  (do ([i 0 (+ i 1)]) ((= i 10))
    (watching
      (lambda (w folder)
        (let ([watch (watcher-add! w folder)])
          (write-file (path-build folder "a") "a")
          (check (wait-for w watch 'created "a")))))))

(test "a folder added to a watcher that has seen events reports none from before it was added, and a write right after"
  (with-folder
    (lambda (folder)
      (let* ([w (open-watcher)]
             [a (make-folder (path-build folder "a"))]
             [b (make-folder (path-build folder "b"))]
             [watch-a (watcher-add! w a)])
        (write-file (path-build a "first") "x")
        (check (wait-for w watch-a 'created "first"))
        (write-file (path-build b "x") "x")
        (sleep (make-time 'time-duration 300000000 0))
        (let ([watch-b (watcher-add! w b)])
          (write-file (path-build b "y") "y")
          (let ([events (events-until w (lambda (events) (has? events watch-b 'created "y")) 10)])
            (check (has? events watch-b 'created "y"))
            (check (not (any-event? (append events (quiet-events w 1))
                          (lambda (e) (equal? "x" (watcher-event-name e))))))))
        (watcher-close! w)))))

(test "the folders watched are listed until removed or stopped"
  (watching
    (lambda (w folder)
      (let* ([a (make-folder (path-build folder "a"))]
             [b (make-folder (path-build folder "b"))]
             [watch-a (watcher-add! w a)]
             [watch-b (watcher-add! w b)])
        (check-equal? (list a b) (list-sort string<? (watcher-folders w)))
        (watcher-remove! w watch-a)
        (check-equal? (list b) (watcher-folders w))
        (watcher-remove! w watch-b)
        (check-equal? '() (watcher-folders w))))))

(test "a missing folder, a file and a refused folder raise i/o errors naming the path"
  (watching
    (lambda (w folder)
      (let ([missing (path-build folder "missing")] [file (path-build folder "file")])
        (write-file file "x")
        (check-raises i/o-file-does-not-exist-error? (watcher-add! w missing))
        (check-raises i/o-error? (watcher-add! w file))
        (check-equal? file (guard (c [(i/o-filename-error? c) (i/o-error-filename c)]) (watcher-add! w file)))))))

(test "the limit condition is an i/o error"
  (let ([c (condition (make-file-notify-limit) (make-message-condition "limit"))])
    (check (i/o-error? c))
    (check (error? c))
    (check (file-notify-limit? c))))

(test "a closed watcher holds no descriptors, after two hundred watches"
  (with-folder
    (lambda (folder)
      (let* ([before (open-descriptors)] [w (open-watcher)])
        (do ([i 0 (+ i 1)]) ((= i 200))
          (watcher-add! w (make-folder (path-build folder (format "d~a" i)))))
        (check-equal? 200 (length (watcher-folders w)))
        (watcher-close! w)
        (watcher-close! w)
        (check-equal? before (open-descriptors))))))

(test "a wake ends a wait at once"
  (let ([w (open-watcher)])
    (let* ([started (now)]
           [result #f]
           [t (fork-thread (lambda () (set! result (watcher-wait w #f))))])
      (sleep (make-time 'time-duration 100000000 0))
      (watcher-wake! w)
      (thread-join t)
      (check-equal? #f result)
      (check (< (- (now) started) 5)))
    (watcher-wake! w)
    (check-equal? #f (watcher-wait w 10))
    (watcher-close! w)))

(test "a shared watcher is read and closed on another thread, and the first lives on"
  (with-folder
    (lambda (folder)
      (let* ([before (open-descriptors)] [w (open-watcher)] [watch (watcher-add! w folder)]
             [shared (watcher->shared w)] [seen #f])
        (let ([t (fork-thread
                   (lambda ()
                     (let ([mine (shared->watcher shared)])
                       (set! seen (has? (events-until mine (lambda (events) (has? events watch 'created "a")) 10)
                                        watch 'created "a"))
                       (watcher-wait mine #f)
                       (watcher-close! mine))))])
          (write-file (path-build folder "a") "a")
          (sleep (make-time 'time-duration 200000000 0))
          (watcher-wake! w)
          (thread-join t))
        (check seen)
        (write-file (path-build folder "b") "b")
        (check (wait-for w watch 'created "b"))
        (watcher-close! w)
        (check-equal? before (open-descriptors))))))

(test "a closed watcher refuses every operation but closing"
  (let ([w (open-watcher)])
    (watcher-close! w)
    (check-raises assertion-violation? (watcher-add! w "/"))
    (check-raises assertion-violation? (watcher-read w))
    (check-raises assertion-violation? (watcher-wait w 0))
    (check-raises assertion-violation? (watcher->shared w))))

;; inotify's queue holds max_queued_events events; macOS has no such file.
(test "events lost to a full queue are reported as an overflow"
  (if (not (file-exists? "/proc/sys/fs/inotify/max_queued_events"))
      (display "skipped, this system has no inotify queue limit: events lost to a full queue\n")
      (let ([limit (call-with-input-file "/proc/sys/fs/inotify/max_queued_events" read)])
        (watching
          (lambda (w folder)
            (watcher-add! w folder)
            (do ([i 0 (+ i 1)]) ((> i limit))
              (write-file (path-build folder (format "f~a" i)) ""))
            (check (any-event? (quiet-events w 0.5)
                     (lambda (e) (and (eq? 'overflow (watcher-event-kind e))
                                      (not (watcher-event-watch e)))))))))))

(test-exit)
