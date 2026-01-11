BINS = wfs mkfs
CC = gcc
CFLAGS = -Wall -Werror -pedantic -std=gnu18 -g
FUSE_CFLAGS = `pkg-config fuse --cflags --libs`
.PHONY: all
all: $(BINS)

wfs: CFLAGS += $(FUSE_CFLAGS)
mkfs:
.PHONY: clean
clean:
	rm -rf $(BINS)
