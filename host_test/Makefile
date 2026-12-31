# Builds the server for the host so it can be tested without hardware.
CFLAGS ?= -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
OPENSSL ?= $(shell brew --prefix openssl@3 2>/dev/null)
ifneq ($(OPENSSL),)
CFLAGS += -I$(OPENSSL)/include
LDFLAGS += -L$(OPENSSL)/lib
endif
SRCS := main.c ../src/ea_server.c ../src/ea_pb.c ../src/ea_platform_host.c ../src/ea_noise.c ../src/ea_crypto_openssl.c

build/host_test: $(SRCS) $(wildcard ../include/*.h ../src/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -I../include -I../src -pthread -o $@ $(SRCS) $(LDFLAGS) -lcrypto

clean:
	rm -rf build

.PHONY: clean
