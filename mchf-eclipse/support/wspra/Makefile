# Host bench for the WSPR encoder: builds and runs without a radio attached.

CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -Werror
CFLAGS  += -std=gnu11 -I.
LDADD   ?= -lm

BENCH = wspr_bench
OBJS  = main_host.o wspra.o nhash.o

all: $(BENCH)

$(BENCH): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDADD)

%.o: %.c wspra.h
	$(CC) $(CFLAGS) -c -o $@ $<

nhash.o: nhash.c nhash.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(BENCH)
	./$(BENCH)

clean:
	rm -f $(BENCH) *.o *.d

.PHONY: all test clean
