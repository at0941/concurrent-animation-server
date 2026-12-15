CC := gcc
CFLAGS := -Wall -Wextra -Werror -Wvla -std=c11 -g -D_POSIX_C_SOURCE=200809L
CPPFLAGS := -Iinclude -Ilibanimate/include
LDFLAGS := -pthread
LDLIBS :=

SERVER_SRCS := src/animate_server.c src/common.c src/queue.c src/server_state.c src/rpc.c
CLIENT_SRCS := src/animate_client.c src/common.c

SERVER_OBJS := $(SERVER_SRCS:.c=.o)
CLIENT_OBJS := $(CLIENT_SRCS:.c=.o)

COMMON_TEST := tests/common_test
SERVER_TEST := tests/server_test

.PHONY: default build clean libanimate test test-core

default: build

build: animate_server animate_client
	@echo ""
	@echo "Build complete."

libanimate:
	@if [ ! -d libanimate ]; then \
		echo "ERROR: libanimate not found" >&2; \
		echo "Provide libanimate/include/animate/animate.h and libanimate/lib/libanimate.a (see README)" >&2; \
		false; \
	fi

animate_server: $(SERVER_OBJS) | libanimate
	@echo "Building animate_server..."
	@$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SERVER_OBJS) -Llibanimate/lib -lanimate $(LDLIBS)

animate_client: $(CLIENT_OBJS)
	@echo "Building animate_client..."
	@$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(CLIENT_OBJS) $(LDLIBS)

%.o: %.c
	@echo "Compiling $<"
	@$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(COMMON_TEST): tests/common_test.c src/common.c
	@$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/common_test.c src/common.c

$(SERVER_TEST): tests/server_test.c
	@$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/server_test.c

test: default $(COMMON_TEST) $(SERVER_TEST)
	@./tests/run_tests.sh

# Helper and client tests that build without the external rendering library
test-core: animate_client $(COMMON_TEST)
	@./$(COMMON_TEST)

clean:
	@echo "Cleaning build outputs..."
	@rm -f animate_server animate_client $(SERVER_OBJS) $(CLIENT_OBJS)
	@rm -f $(COMMON_TEST) $(SERVER_TEST) server_test.log users_test_backup.txt
	@rm -f FIFO_* *.dat *.mp4 *.log
	@echo "Clean complete."
