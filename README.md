# Zyn

[![Licença: MIT](https://img.shields.io/badge/licen%C3%A7a-MIT-blue.svg)](LICENSE)
![Linguagem: C](https://img.shields.io/badge/escrito%20em-C-555555.svg)
![Plataformas](https://img.shields.io/badge/plataformas-Linux%20%7C%20macOS-lightgrey.svg)

**Zyn** é uma linguagem de programação em português, pequena e expressiva,
com uma ideia central: **tudo é uma chamada com dois-pontos**. Funções,
métodos, `if`, `for`, `try` e até classes seguem a mesma forma:

```
coisa:{argumentos}      # executa
coisa:nome              # acessa um atributo
```

Este repositório contém o interpretador oficial, escrito em C puro: um único
executável, sem dependências para compilar, que roda de 3 a 50 vezes mais
rápido que a versão original em Python.

```
Pessoa = class:{
    init = fn:{{self, nome, idade}, {
        self:nome = nome, self:idade = idade
    }}
    apresentar = fn:{{self}, {
        return:{f"Oi, eu sou {self:nome} e tenho {self:idade} anos."}
    }}
}

ana = Pessoa:{"Ana", 30}
print:{ana:apresentar:{}}

fib = fn:{{n}, {
    if:{n < 2, {return:{n}}}
    return:{fib:{n - 1} + fib:{n - 2}}
}}
print:{fib:{30}}        # 832040, em cerca de 0,2 s
```

## Sumário

- [Instalação](#instalação)
- [Usando](#usando)
- [Um tour pela linguagem](#um-tour-pela-linguagem)
- [Biblioteca embutida](#biblioteca-embutida)
- [Módulos: json, time e socket (com TLS)](#módulos-embutidos)
- [Seus próprios módulos](#seus-próprios-módulos)
- [Velocidade](#velocidade)
- [Como funciona por dentro](#como-funciona-por-dentro)
- [Estrutura do repositório](#estrutura-do-repositório)
- [Depuração](#depuração)
- [Contribuindo](#contribuindo)
- [Licença](#licença)

## Instalação

Você só precisa de um compilador C (gcc ou clang) e do `make`:

```
git clone https://github.com/redbluezin/Zyn.git
cd Zyn
make
sudo make install       # opcional: instala os comandos "zyn" e "zynst" em /usr/local/bin
```

O `make install` coloca o `zyn` (e o `zynst`, o instalador de bibliotecas, que
acompanha o repositório) no `PATH`. Para instalar sem `sudo`, ou em outra
pasta, use `make install PREFIX=$HOME/.local`. Para remover: `make uninstall`.

Funciona em **Linux** e **macOS**. No Windows, use WSL ou MSYS2.

### Compilando para outros sistemas

Com o [Zig](https://ziglang.org/download) instalado (ele serve de compilador
cruzado), dá para gerar binários para outras plataformas:

```
make TARGET=aarch64-macos     # gera dist/zyn-aarch64-macos
make release                  # gera todos os alvos em dist/
make targets                  # lista os alvos
```

Alvos: `x86_64-linux-gnu`, `aarch64-linux-gnu`, `x86_64-macos`,
`aarch64-macos`.

## Usando

```
zyn programa.zyn        # roda um arquivo
zyn                     # abre o REPL (digite exit para sair)
zyn --version           # mostra a versão
```

Um erro não tratado imprime o rastro das chamadas, a mensagem, e termina com
código de saída 1.

## Um tour pela linguagem

### Variáveis e escopo

```
x = 10
[a, b] = [1, 2]                 # desempacotar
[primeiro, *resto] = [1, 2, 3]

total = 0
somar = fn:{{n}, { total := total + n }}   # := altera a variável de fora
```

Dentro de uma função, `=` sempre cria uma variável **local**; use `:=` para
alterar uma variável de fora.

### Tipos e literais

```
42    3.14    "texto"    'texto'    True    False    None
[1, 2, 3]                          # lista
[nome = "Ana", idade = 30]         # dicionário (mantém a ordem)
[=]                                # dicionário vazio
f"{valor | .2f}"                   # f-string com formatação
lista[slice:{1, 3}]                # fatias
```

### Controle de fluxo

```
if:{nota >= 6, {
    print:{"aprovado"}
}, {
    print:{"reprovado"}
}}

for:{i, range:{3}, {print:{i}}}
for:{[chave, valor], dic:items:{}, {print:{chave, valor}}}

while:{n > 0, {
    n = n - 1
    if:{n == 2, {continue:{}}}
}}
```

### Funções

```
saudar = fn:{{nome, saudacao = "Oi", *outros, **opcoes}, {
    return:{f"{saudacao}, {nome}!"}
}}

saudar:{"Ana"}
saudar:{"Bia", saudacao = "Olá"}
saudar:{*lista}  saudar:{**dic}          # espalhar argumentos
```

### Classes e herança

```
Animal = class:{
    init = fn:{{self, nome}, {self:nome = nome}}
    falar = fn:{{self}, {return:{"..."}}}
}

Cachorro = class:{ Animal
    falar = fn:{{self}, {return:{f"{self:nome} diz: au!"}}}
}
```

Métodos especiais: `__str__`, `__repr__`, `__add__` e companhia (com versões
`__r...__`), `__eq__`, `__lt__` e as outras comparações, `__len__`,
`__getitem__`, `__setitem__`, `__contains__`, `__iter__`, `__bool__`,
`__neg__`, `__Call__` (objeto chamável) e os ganchos `__Get__` / `__Set__`
que interceptam qualquer leitura ou escrita de atributo.

### Erros

```
try:{
    {x = int:{"abc"}},
    e = ValueError, {print:{"valor ruim:", e:message}},
    e,              {print:{"outro erro:", e}},
    {print:{"isto roda sempre (finally)"}}
}

raise:{ValueError:{"mensagem"}}
```

Você pode criar seus próprios erros herdando de `Exception`.

### Eventos

```
ao_iniciar = [event:{print:{"a"}}, event:{print:{"b"}}]
ao_iniciar[all]:{}              # executa todos, em ordem
```

## Biblioteca embutida

**Funções:** `print`, `input`, `open`, `exit`, `len`, `range`, `slice`,
`str`, `int`, `float`, `bool`, `list`, `dict`, `type`, `repr`, `isinstance`,
`callable`, `abs`, `min`, `max`, `sum`, `sorted`, `reversed`, `enumerate`,
`zip`, `map`, `filter`, `any`, `every`, `round`, `divmod`, `pow`, `hex`,
`bin`, `chr`, `ord`, `hasattr`, `getattr`, `setattr`, `super`, `hash`, `id`,
`time`, `random`, `randint`.

**Matemática** (também como `math:sqrt` etc.): `sqrt`, `sin`, `cos`, `tan`,
`asin`, `acos`, `atan`, `atan2`, `exp`, `log`, `log2`, `log10`, `fabs`,
`floor`, `ceil`, `trunc`, `hypot`, `degrees`, `radians`, `isnan`, `isinf`,
`gcd`, `factorial` e as constantes `PI`, `E`, `TAU`, `INF`, `NAN`.

**Texto:** `upper`, `lower`, `capitalize`, `strip`, `lstrip`, `rstrip`,
`split`, `splitlines`, `join`, `replace`, `startswith`, `endswith`, `find`,
`count`, `isdigit`, `isalpha`, `isspace`.

**Lista:** `append`, `extend`, `pop`, `insert`, `remove`, `index`, `count`,
`sort`, `reverse`, `copy`, `clear`.

**Dicionário:** `keys`, `values`, `items`, `get`, `pop`, `setdefault`,
`update`, `copy`, `clear`.

**Arquivo:** `read`, `readline`, `readlines`, `write`, `close`.

**Exceções:** `Exception`, `ZynError`, `ValueError`, `TypeError`,
`ZeroDivisionError`, `IndexError`, `KeyError`, `NameError`,
`AttributeError`, `IOError` (apelidos `OSError` e `FileNotFoundError`),
`RecursionError`, `OverflowError`, `SyntaxError`.

## Módulos embutidos

`context json`, `context time` e `context socket` não procuram arquivo: já
vêm dentro do executável, funcionam com `as` e `all`, e têm prioridade sobre
arquivos `.zyn` de mesmo nome.

### json

```
context json
texto = json:dumps:{[nome = "Ana", notas = [9, 8.5]], indent = 2}
dados = json:loads:{texto}
```

Também `dump:{valor, arquivo}` e `load:{arquivo}`. Erros de sintaxe dão
`ValueError` com linha e coluna.

### time

`time`, `monotonic`, `sleep:{segundos}`, `now`, `localtime:{t}`,
`gmtime:{t}` (dicionário com `year`, `month`, `day`, `hour`, `minute`,
`second`, `weekday`, `yday`), `strftime:{formato, t}` e `mktime:{dicionário}`.

### socket (TCP, IPv4, com TLS/SSL)

```
context socket

# servidor
s = socket:server:{8080}
[conn, quem] = s:accept:{}
conn:send:{"oi\n"}
conn:close:{}

# cliente
c = socket:connect:{"127.0.0.1", 8080}
print:{c:recvline:{}}
c:close:{}
```

Métodos: `accept`, `send`, `recv:{n}`, `recvline`, `settimeout:{segundos}`,
`close`. Também há `socket:socket:{}` com `connect`, `bind` e `listen` para
controle manual, e `socket:gethostname:{}`. Textos são binários seguros
(guardam bytes), então qualquer dado pode trafegar.

**TLS / SSL**

```
# cliente HTTPS: verifica o certificado e o nome do servidor por padrão
c = socket:connect:{"example.com", 443, tls = True}
print:{c:tlsinfo:{}}            # [versao = "TLSv1.3", cifra = "..."]

# servidor seguro
s = socket:server:{4443, cert = "cert.pem", key = "key.pem"}
```

Opções do cliente: `verify` (padrão `True`), `ca` (arquivo de autoridade
certificadora própria) e `servername`. Para protocolos que começam em texto
puro e depois "sobem" para TLS, use `s:starttls:{host}`.

A OpenSSL é carregada em tempo de execução (`dlopen`), então **nada muda na
compilação** e o interpretador continua sem dependências para compilar. Sem
a OpenSSL instalada só o TLS fica indisponível, o resto funciona normalmente;
`socket:tls_available:{}` diz se ela foi encontrada. Exemplos em
[`exemplos/servidor_tls.zyn`](exemplos/servidor_tls.zyn) e
[`exemplos/cliente_tls.zyn`](exemplos/cliente_tls.zyn).

## Seus próprios módulos

`context nome` procura `nome.zyn` primeiro em `~/zybin/` (suas bibliotecas,
valem para qualquer projeto) e depois na pasta do arquivo que está rodando.

```
context utils                 # usa como utils:funcao:{}
context utils as u            # apelido
context utils all             # traz tudo para o escopo atual
context pasta:arquivo         # pasta/arquivo.zyn
```

O módulo é executado uma única vez e fica em cache. Dentro dele `__name__` é
o nome do módulo; no arquivo principal, é `"__main__"`.

## Exemplos

A pasta [`exemplos/`](exemplos) tem programas prontos. Comece por
`aprenda.zyn`, um tour guiado por toda a linguagem:

```
./zyn exemplos/aprenda.zyn
```

## Velocidade

Comparado com a versão em Python:

| Programa                           | C      | Python | Ganho |
|------------------------------------|--------|--------|-------|
| `fib:{30}` recursivo               | 0,22 s | 11,2 s | 50x   |
| laço `while` com 3 milhões de voltas | 0,22 s | 4,8 s  | 22x   |
| 300 mil objetos com métodos        | 0,36 s | 2,2 s  | 6x    |
| 200 mil textos e dicionário        | 0,18 s | 0,63 s | 3,5x  |

## Como funciona por dentro

- **Árvore de sintaxe:** o parser gera uma árvore e o interpretador a
  percorre. `return`, `break` e `continue` voltam como códigos de status;
  erros usam `setjmp`/`longjmp`.
- **Coletor de lixo:** mark & sweep conservador. Além das raízes conhecidas,
  a pilha do C é varrida em busca de endereços de objetos, então valores
  temporários nunca são coletados por engano.
- **Funções sem closure:** quando o corpo de uma função não cria `fn`,
  `class`, `event` nem blocos como valor, as variáveis locais ficam na pilha
  do C, sem nenhuma alocação. É isso que deixa a recursão tão rápida.
- **Reaproveitamento de memória:** objetos pequenos liberados voltam para
  listas por tamanho e são reusados.

## Limitações conhecidas

- Inteiros têm 64 bits; passar disso dá `OverflowError`.
- `globals:{}` e `locals:{}` devolvem uma cópia, não o dicionário vivo.
- Não há `eval`/`exec` de Python nem a biblioteca do Python: tudo o que o
  Zyn oferece está listado acima.
- Windows ainda não é suportado nativamente (use WSL ou MSYS2).

## Estrutura do repositório

| Arquivo      | O que faz                                                     |
|--------------|---------------------------------------------------------------|
| `zyn.h`      | Tipos de valores, objetos, nós da árvore e declarações       |
| `object.c`   | Textos, listas, dicionários, ambientes e coletor de lixo     |
| `parse.c`    | Lexer, parser e f-strings                                     |
| `interp.c`   | Avaliação, chamadas, classes, try/raise, context             |
| `builtins.c` | Funções embutidas, métodos, exceções, formatação             |
| `stdlib.c`   | Módulos embutidos: json, time, socket (com TLS)              |
| `main.c`     | Linha de comando e REPL                                      |
| `exemplos/`  | Programas de exemplo                                          |
| `Makefile`   | Compilação, instalação e compilação cruzada                  |

## Depuração

```
make debug                         # compila com AddressSanitizer
ZYN_GCSTRESS=1 ./zyn-debug x.zyn   # coleta lixo a cada 4 KB (acha bugs de memória)
ZYN_NOGC=1 ./zyn x.zyn             # desliga o coletor
```

## Contribuindo

Contribuições são bem-vindas: abra uma *issue* para relatar um problema ou
sugerir algo, ou mande um *pull request*. Antes de enviar, compile com
`make debug` e rode os exemplos com `ZYN_GCSTRESS=1` para garantir que não
há erros de memória.

## Licença

Distribuído sob a licença MIT. Veja o arquivo [LICENSE](LICENSE).

Copyright (c) 2026 ZinonSK
