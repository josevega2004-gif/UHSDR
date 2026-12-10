# host test for the Maidenhead helper, plain make on the development machine
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Werror
CFLAGS += -std=gnu11 -I.
LDFLAGS ?=
LDLIBS ?= -lm

BENCH = locinfo_bench
OBJS = main_host.o locinfo.o

.PHONY: all test clean

all: $(BENCH)

$(BENCH): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

test: $(BENCH)
	./$(BENCH)

clean:
	rm -f $(BENCH) *.o
