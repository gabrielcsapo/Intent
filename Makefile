# Intent prototype. Needs only a C11 compiler; `intent build` also needs clang.
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE
OUT ?= intent

$(OUT): src/*.c src/intent.h
	$(CC) $(CFLAGS) -o $(OUT) src/*.c -lpthread

demo: $(OUT)
	./$(OUT) demo

test: $(OUT)
	sh tests/run.sh ./$(OUT)

clean:
	rm -f $(OUT)

.PHONY: demo test clean
