SCHEME ?= scheme
CC ?= cc
CAP ?=
OBJ ?= build/obj
LIBDIRS := src::$(OBJ)/src:tests/lib::$(OBJ)/tests/lib
RUN := $(SCHEME) --libdirs $(LIBDIRS) --program
TEST_ENV ?=
TESTS := $(sort $(wildcard tests/*-test.sps))

SHARED_OBJECT := $(OBJ)/src/file-notify/libchez-file-notify.so
CFLAGS ?= -O2
# The shared object keeps the name .so on macOS too, which dlopen takes, so
# the loader and a build line naming the file are the same on every system.
# The deployment target makes a call newer than the README's floor fail the
# build rather than the load.
ifeq ($(shell uname -s),Darwin)
SYSTEM := darwin
SHARED := -dynamiclib -mmacosx-version-min=11.0 -Werror=unguarded-availability
LIBS := -framework CoreServices
else
SYSTEM := linux
SHARED := -fPIC -shared
LIBS :=
endif
SHARED_CFLAGS := -std=gnu11 $(SHARED) -fvisibility=hidden -Wall -Wextra -pthread
SANITIZE_CFLAGS := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
  -fno-sanitize-recover=all
# Chez itself is not built with the sanitizers, so their runtimes are
# preloaded; Chez frees its heap only at exit, so leaks are not reported.
SANITIZE_ENV := ASAN_OPTIONS=detect_leaks=0 \
  LD_PRELOAD=$(shell $(CC) -print-file-name=libasan.so):$(shell $(CC) -print-file-name=libubsan.so)

.PHONY: build test sanitize clean $(TESTS:%=run/%)

# Phony so that Chez, which tracks what each object was built against,
# decides what is stale.
build: $(SHARED_OBJECT)
	$(CAP) $(SCHEME) -q --script build.ss $(OBJ)

$(SHARED_OBJECT): src/file-notify/notify.c src/file-notify/system-$(SYSTEM).c src/file-notify/notify.h
	@mkdir -p $(@D)
	$(CAP) $(CC) $(CFLAGS) $(SHARED_CFLAGS) -o $@ src/file-notify/notify.c \
	  src/file-notify/system-$(SYSTEM).c $(LIBS)

# One process per test file, so a crash or leaked global state stays inside
# its file.
test: $(TESTS:%=run/%)

$(TESTS:%=run/%): run/%: build
	@$(CAP) env $(TEST_ENV) $(RUN) ./$(OBJ)/$(*:.sps=.so)

# A build of its own, so that the ordinary one is never left sanitized.
sanitize:
	@$(MAKE) --no-print-directory test OBJ=build/sanitize CFLAGS="$(SANITIZE_CFLAGS)" \
	  TEST_ENV="$(SANITIZE_ENV)"

clean:
	rm -rf build
