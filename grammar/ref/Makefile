# intent-ref: the round-1 grammar's reference implementation. Needs only a C11 compiler.
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE
OUT ?= intent-ref

$(OUT): *.c ref.h
	$(CC) $(CFLAGS) -o $(OUT) *.c -lpthread -ldl

# the native build (rule S18): compiles every body to LLVM IR with clang before running it
intent-native: *.c ref.h
	$(CC) $(CFLAGS) -DINTENT_NATIVE -rdynamic -o intent-native *.c -lpthread -ldl

native: intent-native

clean:
	rm -f $(OUT) intent-native

.PHONY: clean native
