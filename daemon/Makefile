# Host build (Linux PC) for development and tests.
# The device build is scripts/build.sh (aarch64 cross-compile in a container).

CC ?= cc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Wpedantic -Wshadow
BUILD ?= build

all: $(BUILD)/move-display-d $(BUILD)/test_protocol

$(BUILD):
	mkdir -p $@

$(BUILD)/move-display-d: move-display-d.c protocol.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ move-display-d.c

$(BUILD)/test_protocol: test_protocol.c protocol.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ test_protocol.c

test: all
	$(BUILD)/test_protocol
	python3 ../tools/test_daemon.py $(BUILD)/move-display-d

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
