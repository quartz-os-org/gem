CC ?= cc
CFLAGS ?= -O2
BUILD ?= build
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

.PHONY: all check install
all: $(BUILD)/gem

$(BUILD):
	mkdir -p "$@"

$(BUILD)/gem: gem.c manifest.c registry.c registry.h manifest.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c17 -Wall -Wextra -Wpedantic \
		-D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 $(LDFLAGS) \
		-o "$@" gem.c manifest.c registry.c $(LDLIBS)

check: all
	python3 check.py "$(BUILD)/gem"

install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 0755 "$(BUILD)/gem" "$(DESTDIR)$(BINDIR)/gem"
	install -m 0755 gem-remote "$(DESTDIR)$(BINDIR)/gem-remote"

