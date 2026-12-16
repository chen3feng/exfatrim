CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Wpedantic -std=c11
WARN_STRICT = -Werror -Wshadow -Wconversion -Wsign-conversion
LDFLAGS ?=
FRAMEWORKS = -framework CoreFoundation -framework DiskArbitration
SRC     = src/main.c src/exfat.c src/platform_macos.c src/platform_macos_offline.c
TEST_SRC = tests/test_exfat.c src/exfat.c
CLANG_FORMAT ?= clang-format
VERSION ?= 0.1.1
VERSION_DEF = -DEXFATRIM_VERSION=\"$(VERSION)\"

all: exfatrim

exfatrim: $(SRC) src/exfatrim.h src/platform.h
	$(CC) $(CFLAGS) $(VERSION_DEF) -Isrc $(SRC) $(LDFLAGS) $(FRAMEWORKS) -o $@

test_exfat: $(TEST_SRC) src/exfatrim.h
	$(CC) $(CFLAGS) -Isrc $(TEST_SRC) $(LDFLAGS) -o $@

test: test_exfat
	./test_exfat
	./tests/test_image.sh

# Static checks: formatting, strict warnings, shell syntax.
check-format:
	$(CLANG_FORMAT) --dry-run -Werror src/*.c src/*.h tests/test_exfat.c

check-warnings:
	$(CC) -std=c11 -Wall -Wextra -Wpedantic $(WARN_STRICT) -Isrc \
		-fsyntax-only $(SRC) $(TEST_SRC)

check-shell:
	sh -n tests/test_image.sh

check: check-format check-warnings check-shell

clean:
	rm -f exfatrim test_exfat

.PHONY: all test check check-format check-warnings check-shell clean
