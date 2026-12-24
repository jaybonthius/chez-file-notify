;; The binding calls the C a program is linked with, and a file's only
;; where there is none.
(import (chezscheme) (file-notify) (check))

(define (object-base address)
  (let ([info (make-bytevector 32 0)])
    ((foreign-procedure "dladdr" (uptr u8*) int) address info)
    (bytevector-u64-native-ref info 8)))

(define (in-program? name)
  (= (object-base (foreign-entry name)) (object-base (foreign-entry "(cs)load_shared_object"))))

(test "the C is the program's own exactly when it is linked with it"
  (check-equal? (equal? (getenv "CHEZ_FILE_NOTIFY_LINKED") "required") (in-program? "chez_file_notify_open"))
  (let ([w (open-watcher)])
    (check (watcher? w))
    (watcher-close! w)))

(test-exit)
