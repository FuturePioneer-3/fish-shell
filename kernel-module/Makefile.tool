CC ?= gcc
CFLAGS := -Wall -O2 -I.

all: kfish_tool

kfish_tool: kfish_tool.c kfish.h
	$(CC) $(CFLAGS) -o $@ kfish_tool.c

clean:
	rm -f kfish_tool
