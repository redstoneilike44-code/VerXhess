CC ?= gcc
CFLAGS ?= -O2 -Wall

verxhess: verxhess.c params.h
	$(CC) $(CFLAGS) -o verxhess verxhess.c -lm

test: verxhess
	./verxhess test
	./verxhess hashtest
	./verxhess evaltest
	./verxhess magictest

clean:
	rm -f verxhess

.PHONY: test clean
