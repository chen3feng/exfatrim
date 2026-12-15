CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Wpedantic -std=c11
LDFLAGS ?=
FRAMEWORKS = -framework CoreFoundation -framework DiskArbitration
SRC     = src/main.c src/exfat.c src/platform_macos.c src/platform_macos_offline.c
TEST_SRC = tests/test_exfat.c src/exfat.c

all: exfatrim

exfatrim: $(SRC) src/exfatrim.h src/platform.h
	$(CC) $(CFLAGS) -Isrc $(SRC) $(LDFLAGS) $(FRAMEWORKS) -o $@

test_exfat: $(TEST_SRC) src/exfatrim.h
	$(CC) $(CFLAGS) -Isrc $(TEST_SRC) $(LDFLAGS) -o $@

test: test_exfat
	./test_exfat
	./tests/test_image.sh

clean:
	rm -f exfatrim test_exfat

.PHONY: all test clean
