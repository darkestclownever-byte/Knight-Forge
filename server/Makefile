CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wshadow
CFLAGS += -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE
LDFLAGS += -pie -Wl,-z,relro -Wl,-z,now
LDLIBS += -lcurl -lcrypto -lsqlite3

CHESS_ENGINE := ../app/src/main/cpp/chess_engine.c
CHESS_HEADER := ../app/src/main/cpp/chess_engine.h

.PHONY: all test clean
all: chess_server

test: chess_server
	python3 tests/server_smoke_test.py

chess_server: chess_server.c $(CHESS_ENGINE) $(CHESS_HEADER)
	$(CC) $(CFLAGS) chess_server.c $(CHESS_ENGINE) $(LDFLAGS) -pthread $(LDLIBS) -o $@

clean:
	rm -f chess_server
