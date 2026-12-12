# Uso:
#   make                         compila para este sistema  -> ./zyn
#   make TARGET=aarch64-macos    compila para outro sistema -> dist/zyn-aarch64-macos
#   make release                 compila para todos os sistemas suportados -> dist/
#   make targets                 lista os alvos
#
# Compilar para outros sistemas exige o Zig (https://ziglang.org/download),
# que serve de compilador cruzado. Para usar outro compilador, passe CC=...

CFLAGS ?= -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter
LDLIBS = -lm -lpthread -ldl

SRC = main.c object.c parse.c interp.c builtins.c stdlib.c

# Alvos do "make release" (Windows ainda não é suportado)
TARGETS = x86_64-linux-gnu aarch64-linux-gnu x86_64-macos aarch64-macos

ifeq ($(TARGET),)
OUT = zyn
else
CC = zig cc -target $(TARGET)
OUT = dist/zyn-$(TARGET)
endif

$(OUT): $(SRC) zyn.h
	@mkdir -p $(dir $(OUT))
	$(CC) $(CFLAGS) -o $(OUT) $(SRC) $(LDLIBS)

release:
	@command -v zig >/dev/null || { echo "make release precisa do Zig: https://ziglang.org/download"; exit 1; }
	@for t in $(TARGETS); do \
	  echo "== $$t"; \
	  $(MAKE) --no-print-directory TARGET=$$t || exit 1; \
	done
	@echo; echo "Prontos em dist/:"; ls -1 dist

targets:
	@for t in $(TARGETS); do echo $$t; done

debug: $(SRC) zyn.h
	$(CC) -O0 -g -std=gnu11 -fsanitize=address,undefined -o zyn-debug $(SRC) $(LDLIBS)

install: zyn
	install -m 755 zyn /usr/local/bin/zyn

clean:
	rm -rf zyn zyn-debug dist

.PHONY: release targets install clean debug
