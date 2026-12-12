# Uso:
#   make                         compila para este sistema  -> ./zyn
#   make install                 instala "zyn" (e "zynst", se existir) no PATH
#   make uninstall               remove os dois
#   make TARGET=aarch64-macos    compila para outro sistema -> dist/zyn-aarch64-macos
#   make release                 compila para todos os sistemas suportados -> dist/
#   make targets                 lista os alvos
#
# Onde instala (nesta ordem):
#   make install PREFIX=/caminho   usa $(PREFIX)/bin
#   variável PREFIX do ambiente    o Termux (Android) já define; vai para $PREFIX/bin
#   padrão                         /usr/local/bin  (no Linux/macOS use: sudo make install)
#
# Compilar para outros sistemas exige o Zig (https://ziglang.org/download),
# que serve de compilador cruzado. Para usar outro compilador, passe CC=...

PREFIX ?= /usr/local
BINDIR = $(DESTDIR)$(PREFIX)/bin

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

# Instala o zyn e, se houver um arquivo "zynst" ao lado deste Makefile, o zynst
# também. Se o zynst não começar com "#!", a cópia instalada ganha a linha
# "#!/usr/bin/env python3" no topo (o arquivo original não é alterado).
install: zyn
	@mkdir -p "$(BINDIR)"
	install -m 755 zyn "$(BINDIR)/zyn"
	@echo "instalado: $(BINDIR)/zyn"
	@if [ -f zynst ]; then \
	  if head -c 2 zynst | grep -q '^#!'; then \
	    install -m 755 zynst "$(BINDIR)/zynst"; \
	  else \
	    { echo '#!/usr/bin/env python3'; cat zynst; } > "$(BINDIR)/zynst" && chmod 755 "$(BINDIR)/zynst"; \
	  fi; \
	  echo "instalado: $(BINDIR)/zynst"; \
	fi
	@case ":$$PATH:" in \
	  *":$(BINDIR):"*) ;; \
	  *) echo "AVISO: $(BINDIR) não está no PATH. Adicione ao seu ~/.bashrc:  export PATH=\"$(BINDIR):\$$PATH\"" ;; \
	esac

uninstall:
	rm -f "$(BINDIR)/zyn" "$(BINDIR)/zynst"

clean:
	rm -rf zyn zyn-debug dist

.PHONY: release targets install uninstall clean debug
