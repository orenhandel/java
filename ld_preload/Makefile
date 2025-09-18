CC ?= gcc
CFLAGS ?= -O2 -fPIC -Wall -Wextra -Wno-unused-parameter
LDFLAGS ?= -shared -ldl

all: libscaleops_javaopts.so

libscaleops_javaopts.so: preload_2.c
	$(CC) $(CFLAGS) -shared -o $@ $< $(LDFLAGS)

clean:
	rm -f libscaleops_javaopts.so