/* =====================================================
 * Lexer e parser
 * ===================================================== */

#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>

enum {
    K_EOF = 0, K_SEP = 1, K_NAME = 2, K_NUM = 3, K_STR = 4, K_FSTR = 5,
    K_EQEQ = 300, K_NE, K_LE, K_GE, K_POW, K_FDIV, K_WALRUS
};

typedef struct {
    int kind;
    int line;
    Value val;
    ObjStr *name;
    Node *fstr;
} Token;

typedef struct {
    Token *toks;
    int count, cap;
    int pos;
    const char *file;
} Parser;

const char *path_keep(const char *s) {
    return strdup(s);
}

_Noreturn static void syntax(const char *file, int line, const char *msg) {
    zyn_error(EXC_SyntaxError, "%s, linha %d: %s", file, line, msg);
}

static Node *node(Parser *p, int kind, int line) {
    Node *n = calloc(1, sizeof(Node));
    n->kind = kind;
    n->line = line;
    n->file = p->file;
    return n;
}

static void add_item(Node *n, Node *item) {
    n->items = realloc(n->items, sizeof(Node *) * (n->count + 1));
    n->items[n->count++] = item;
}

/* ---------------- lexer ---------------- */

static void push_tok(Parser *p, Token t) {
    if (p->count == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 256;
        p->toks = realloc(p->toks, sizeof(Token) * p->cap);
    }
    p->toks[p->count++] = t;
}

static bool name_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool name_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static void utf8_put(SB *b, uint32_t cp) {
    char out[4];
    int n;
    if (cp < 0x80) { out[0] = cp; n = 1; }
    else if (cp < 0x800) { out[0] = 0xC0 | (cp >> 6); out[1] = 0x80 | (cp & 0x3F); n = 2; }
    else if (cp < 0x10000) {
        out[0] = 0xE0 | (cp >> 12); out[1] = 0x80 | ((cp >> 6) & 0x3F);
        out[2] = 0x80 | (cp & 0x3F); n = 3;
    } else {
        out[0] = 0xF0 | (cp >> 18); out[1] = 0x80 | ((cp >> 12) & 0x3F);
        out[2] = 0x80 | ((cp >> 6) & 0x3F); out[3] = 0x80 | (cp & 0x3F); n = 4;
    }
    sb_add(b, out, n);
}

/* lê uma string a partir da aspa em src[*i]; devolve o conteúdo */
static char *read_string(const char *src, size_t *i, int line, const char *file, size_t *outlen) {
    char q = src[(*i)++];
    SB b;
    sb_init(&b);
    while (1) {
        char c = src[*i];
        if (c == 0 || c == '\n') {
            free(b.data);
            syntax(file, line, "texto sem fechar");
        }
        (*i)++;
        if (c == q) break;
        if (c != '\\') { sb_addc(&b, c); continue; }
        char e = src[(*i)++];
        switch (e) {
        case 'n': sb_addc(&b, '\n'); break;
        case 't': sb_addc(&b, '\t'); break;
        case 'r': sb_addc(&b, '\r'); break;
        case '0': sb_addc(&b, '\0'); break;
        case '\\': sb_addc(&b, '\\'); break;
        case '\'': sb_addc(&b, '\''); break;
        case '"': sb_addc(&b, '"'); break;
        case 'x': case 'u': {
            int digits = e == 'x' ? 2 : 4;
            uint32_t cp = 0;
            for (int k = 0; k < digits; k++) {
                char h = src[(*i)++];
                if (!isxdigit((unsigned char)h)) syntax(file, line, "escape inválido");
                cp = cp * 16 + (isdigit((unsigned char)h) ? h - '0' : (tolower(h) - 'a' + 10));
            }
            utf8_put(&b, cp);
            break;
        }
        default: sb_addc(&b, '\\'); sb_addc(&b, e); break;
        }
    }
    *outlen = b.len;
    if (!b.data) { b.data = malloc(1); b.data[0] = 0; }
    return b.data;
}

static Node *parse_fstring(const char *text, size_t len, const char *file, int line);

static void tokenize(Parser *p, const char *src, int first_line) {
    size_t i = 0;
    int line = first_line;
    char stack[512];
    int sp = 0;

    while (1) {
        char c = src[i];

        if (c == 0 || c == '\n') {
            if (sp == 0 || stack[sp - 1] == '{')
                push_tok(p, (Token){K_SEP, line, NONE_VAL, NULL, NULL});
            if (c == 0) break;
            i++;
            line++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }
        if (c == '#') { while (src[i] && src[i] != '\n') i++; continue; }

        Token t = {0, line, NONE_VAL, NULL, NULL};

        if (c == 'f' && (src[i + 1] == '"' || src[i + 1] == '\'')) {
            i++;
            size_t n;
            char *s = read_string(src, &i, line, p->file, &n);
            t.kind = K_FSTR;
            t.fstr = parse_fstring(s, n, p->file, line);
            free(s);
        } else if (c == '"' || c == '\'') {
            size_t n;
            char *s = read_string(src, &i, line, p->file, &n);
            t.kind = K_STR;
            ObjStr *o = str_new(s, n);
            o->h.permanent = 1;
            t.val = OBJ_VAL(o);
            free(s);
        } else if (isdigit((unsigned char)c)) {
            size_t start = i;
            while (isdigit((unsigned char)src[i])) i++;
            bool is_float = false;
            if (src[i] == '.' && isdigit((unsigned char)src[i + 1])) {
                is_float = true;
                i++;
                while (isdigit((unsigned char)src[i])) i++;
            }
            if ((src[i] == 'e' || src[i] == 'E') &&
                (isdigit((unsigned char)src[i + 1]) ||
                 ((src[i + 1] == '-' || src[i + 1] == '+') && isdigit((unsigned char)src[i + 2])))) {
                is_float = true;
                i += 2;
                while (isdigit((unsigned char)src[i])) i++;
            }
            char buf[64];
            size_t n = i - start < 63 ? i - start : 63;
            memcpy(buf, src + start, n);
            buf[n] = 0;
            t.kind = K_NUM;
            if (is_float) t.val = FLOAT_VAL(strtod(buf, NULL));
            else {
                errno = 0;
                long long x = strtoll(buf, NULL, 10);
                if (errno == ERANGE || i - start > 19)
                    syntax(p->file, line, "número inteiro grande demais");
                t.val = INT_VAL(x);
            }
        } else if (name_start((unsigned char)c)) {
            size_t start = i;
            while (name_char((unsigned char)src[i])) i++;
            t.kind = K_NAME;
            t.name = intern(src + start, i - start);
        } else {
            static const struct { const char *s; int k; } two[] = {
                {"==", K_EQEQ}, {"!=", K_NE}, {"<=", K_LE}, {">=", K_GE},
                {"**", K_POW}, {"//", K_FDIV}, {":=", K_WALRUS}, {NULL, 0}
            };
            int k = 0;
            for (int j = 0; two[j].s; j++)
                if (c == two[j].s[0] && src[i + 1] == two[j].s[1]) { k = two[j].k; break; }
            if (k) {
                i += 2;
                t.kind = k;
            } else if (strchr("{}()[]:,=+-*/%<>", c)) {
                i++;
                t.kind = c;
                if (c == '(' || c == '[' || c == '{') {
                    if (sp < 511) stack[sp++] = c;
                } else if (c == ')' || c == ']' || c == '}') {
                    char open = c == ')' ? '(' : c == ']' ? '[' : '{';
                    if (sp && stack[sp - 1] == open) sp--;
                }
            } else {
                char msg[64];
                snprintf(msg, sizeof msg, "caractere inválido: %c", c);
                syntax(p->file, line, msg);
            }
        }
        push_tok(p, t);
    }
    push_tok(p, (Token){K_EOF, line, NONE_VAL, NULL, NULL});
}

/* ---------------- parser ---------------- */

static inline Token *peekt(Parser *p, int off) {
    int i = p->pos + off;
    if (i >= p->count) i = p->count - 1;
    return &p->toks[i];
}
static inline int peek(Parser *p) { return peekt(p, 0)->kind; }
static inline Token *advance(Parser *p) {
    Token *t = &p->toks[p->pos];
    if (t->kind != K_EOF) p->pos++;
    return t;
}
static bool accept(Parser *p, int k) {
    if (peek(p) == k) { advance(p); return true; }
    return false;
}

static const char *kind_name(int k) {
    static char buf[8];
    switch (k) {
    case K_EOF: return "fim do arquivo";
    case K_SEP: return "quebra de linha";
    case K_NAME: return "nome";
    case K_NUM: return "número";
    case K_STR: case K_FSTR: return "texto";
    case K_EQEQ: return "==";
    case K_NE: return "!=";
    case K_LE: return "<=";
    case K_GE: return ">=";
    case K_POW: return "**";
    case K_FDIV: return "//";
    case K_WALRUS: return ":=";
    }
    buf[0] = (char)k;
    buf[1] = 0;
    return buf;
}

static void expect(Parser *p, int k) {
    if (!accept(p, k)) {
        char msg[96];
        snprintf(msg, sizeof msg, "esperado '%s', encontrado '%s'",
                 kind_name(k), kind_name(peek(p)));
        syntax(p->file, peekt(p, 0)->line, msg);
    }
}

static bool is_word(Parser *p, int off, const char *w) {
    Token *t = peekt(p, off);
    return t->kind == K_NAME && strcmp(t->name->chars, w) == 0;
}

static Node *expression(Parser *p, int min);
static Node *statement(Parser *p);

static void separators(Parser *p) {
    while (peek(p) == K_SEP || peek(p) == ',') advance(p);
}

static void parse_items(Parser *p, Node *into, int end) {
    separators(p);
    while (peek(p) != end && peek(p) != K_EOF) {
        add_item(into, statement(p));
        separators(p);
    }
}

static Node *block(Parser *p) {
    int line = peekt(p, 0)->line;
    expect(p, '{');
    Node *b = node(p, N_BLOCK, line);
    parse_items(p, b, '}');
    expect(p, '}');
    return b;
}

static Node *context_statement(Parser *p, int line) {
    advance(p);
    Node *n = node(p, S_CONTEXT, line);
    Node *first = node(p, N_NAME, line);
    first->name = advance(p)->name;
    add_item(n, first);
    while (peek(p) == ':' && peekt(p, 1)->kind == K_NAME) {
        advance(p);
        Node *part = node(p, N_NAME, line);
        part->name = advance(p)->name;
        add_item(n, part);
    }
    if (is_word(p, 0, "as")) {
        advance(p);
        if (peek(p) != K_NAME) syntax(p->file, line, "esperado nome depois de 'as'");
        n->name = advance(p)->name;
    } else if (is_word(p, 0, "all")) {
        advance(p);
        n->op = 1;
    }
    return n;
}

static bool is_target(Node *n) {
    return n->kind == N_NAME || n->kind == N_ATTR || n->kind == N_INDEX || n->kind == N_LIST;
}

static Node *statement(Parser *p) {
    int line = peekt(p, 0)->line;

    if (is_word(p, 0, "context") && peekt(p, 1)->kind == K_NAME)
        return context_statement(p, line);

    Node *left = expression(p, 0);

    if (peek(p) == '=' || peek(p) == K_WALRUS) {
        int k = advance(p)->kind;
        if (!is_target(left)) syntax(p->file, line, "destino de atribuição inválido");
        Node *s = node(p, k == '=' ? S_ASSIGN : S_UPDATE, line);
        s->a = left;
        s->b = expression(p, 0);
        return s;
    }

    Node *s = node(p, S_EXPR, line);
    s->a = left;
    return s;
}

/* precedência do operador binário no token atual (-1 se não há) */
static int binop(Parser *p, int *op, int *width) {
    Token *t = peekt(p, 0);
    *width = 1;
    switch (t->kind) {
    case '+': *op = OP_ADD; return 4;
    case '-': *op = OP_SUB; return 4;
    case '*': *op = OP_MUL; return 5;
    case '/': *op = OP_DIV; return 5;
    case K_FDIV: *op = OP_FDIV; return 5;
    case '%': *op = OP_MOD; return 5;
    case K_POW: *op = OP_POW; return 6;
    case K_EQEQ: *op = OP_EQ; return 3;
    case K_NE: *op = OP_NE; return 3;
    case '<': *op = OP_LT; return 3;
    case '>': *op = OP_GT; return 3;
    case K_LE: *op = OP_LE; return 3;
    case K_GE: *op = OP_GE; return 3;
    case K_NAME:
        if (is_word(p, 0, "and")) { *op = OP_AND; return 2; }
        if (is_word(p, 0, "or")) { *op = OP_OR; return 1; }
        if (is_word(p, 0, "in")) { *op = OP_IN; return 3; }
        if (is_word(p, 0, "not") && is_word(p, 1, "in")) {
            *op = OP_NOTIN;
            *width = 2;
            return 3;
        }
        return -1;
    }
    return -1;
}

static const struct { const char *name; int sp; } SPECIALS[] = {
    {"fn", SP_FN}, {"class", SP_CLASS}, {"event", SP_EVENT}, {"if", SP_IF},
    {"while", SP_WHILE}, {"for", SP_FOR}, {"return", SP_RETURN},
    {"break", SP_BREAK}, {"continue", SP_CONTINUE}, {"raise", SP_RAISE},
    {"throw", SP_RAISE}, {"try", SP_TRY}, {"globals", SP_GLOBALS},
    {"locals", SP_LOCALS}, {"zyn", SP_ZYN}, {NULL, 0}
};

static Node *prefix(Parser *p);

static Node *expression(Parser *p, int min) {
    Node *left = prefix(p);

    while (1) {
        int k = peek(p);
        int line = peekt(p, 0)->line;

        if (k == '[') {
            advance(p);
            Node *n = node(p, N_INDEX, line);
            n->a = left;
            n->b = expression(p, 0);
            expect(p, ']');
            left = n;
            continue;
        }

        if (k == ':') {
            advance(p);
            if (peek(p) == '{') {
                Node *n = node(p, N_CALL, line);
                n->a = left;
                n->b = block(p);
                if (left->kind == N_NAME)
                    for (int i = 0; SPECIALS[i].name; i++)
                        if (strcmp(left->name->chars, SPECIALS[i].name) == 0)
                            n->special = SPECIALS[i].sp;
                left = n;
            } else if (peek(p) == K_NAME) {
                Node *n = node(p, N_ATTR, line);
                n->a = left;
                n->name = advance(p)->name;
                left = n;
            } else {
                syntax(p->file, line, "esperado bloco ou atributo depois de ':'");
            }
            continue;
        }

        int op, width;
        int prec = binop(p, &op, &width);
        if (prec < 0 || prec < min) break;
        p->pos += width;

        Node *n = node(p, N_BINARY, line);
        n->op = op;
        n->a = left;
        n->b = expression(p, op == OP_POW ? prec : prec + 1);
        left = n;
    }
    return left;
}

static Node *list_or_dict(Parser *p, int line) {
    if (peek(p) == '=' && peekt(p, 1)->kind == ']') {
        advance(p);
        advance(p);
        return node(p, N_DICT, line);
    }

    Node *n = node(p, N_LIST, line);
    int is_dict = -1;

    while (peek(p) != ']') {
        if (peek(p) == K_EOF) syntax(p->file, line, "lista não fechada");

        Node *item = expression(p, 0);
        Node *entry;
        int entry_dict;

        if (accept(p, '=')) {
            Node *key = item;
            if (item->kind == N_NAME) {
                key = node(p, N_LIT, item->line);
                key->lit = OBJ_VAL(item->name);
            }
            entry = node(p, N_PAIR, item->line);
            entry->a = key;
            entry->b = expression(p, 0);
            entry_dict = 1;
        } else {
            entry = item;
            entry_dict = item->kind == N_SPREAD2;
        }

        if (is_dict == -1) is_dict = entry_dict;
        else if (is_dict != entry_dict)
            syntax(p->file, line, "misturou itens de lista e de dicionário");

        add_item(n, entry);
        if (!accept(p, ',')) break;
    }
    expect(p, ']');
    if (is_dict == 1) n->kind = N_DICT;
    return n;
}

static Node *prefix(Parser *p) {
    Token *t = advance(p);
    int line = t->line;

    switch (t->kind) {
    case K_NUM:
    case K_STR: {
        Node *n = node(p, N_LIT, line);
        n->lit = t->val;
        return n;
    }
    case K_FSTR: return t->fstr;
    case K_NAME: {
        const char *s = t->name->chars;
        Node *n = node(p, N_LIT, line);
        if (!strcmp(s, "True")) { n->lit = BOOL_VAL(true); return n; }
        if (!strcmp(s, "False")) { n->lit = BOOL_VAL(false); return n; }
        if (!strcmp(s, "None")) { n->lit = NONE_VAL; return n; }
        if (!strcmp(s, "all")) { n->lit = ALL_VAL; return n; }
        if (!strcmp(s, "not")) {
            n->kind = N_UNARY;
            n->op = OP_NOT;
            n->a = expression(p, 3);
            return n;
        }
        n->kind = N_NAME;
        n->name = t->name;
        return n;
    }
    case '-':
    case '+': {
        Node *n = node(p, N_UNARY, line);
        n->op = t->kind == '-' ? OP_NEG : OP_POS;
        n->a = expression(p, 6);
        return n;
    }
    case '*': {
        Node *n = node(p, N_SPREAD, line);
        n->a = expression(p, 6);
        return n;
    }
    case K_POW: {
        Node *n = node(p, N_SPREAD2, line);
        n->a = expression(p, 6);
        return n;
    }
    case '(': {
        Node *n = node(p, N_GROUP, line);
        n->a = expression(p, 0);
        expect(p, ')');
        return n;
    }
    case '[': return list_or_dict(p, line);
    case '{':
        p->pos--;
        return block(p);
    case K_EOF: syntax(p->file, line, "fim inesperado do código");
    }

    char msg[64];
    snprintf(msg, sizeof msg, "expressão inválida: '%s'", kind_name(t->kind));
    syntax(p->file, line, msg);
}

/* ---------------- f-strings ---------------- */

static int find_pipe(const char *s, size_t n) {
    int depth = 0, last = -1;
    char q = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\') i++;
            else if (c == q) q = 0;
        } else if (c == '"' || c == '\'') q = c;
        else if (c == '{' || c == '(' || c == '[') depth++;
        else if (c == '}' || c == ')' || c == ']') depth--;
        else if (c == '|' && depth == 0) last = (int)i;
    }
    return last;
}

static Node *parse_fstring(const char *text, size_t len, const char *file, int line) {
    Parser dummy = {0};
    dummy.file = file;
    Node *f = node(&dummy, N_FSTR, line);
    SB buf;
    sb_init(&buf);

    for (size_t i = 0; i < len;) {
        char c = text[i];

        if (c == '{' && i + 1 < len && text[i + 1] == '{') { sb_addc(&buf, '{'); i += 2; continue; }
        if (c == '}' && i + 1 < len && text[i + 1] == '}') { sb_addc(&buf, '}'); i += 2; continue; }
        if (c == '}') syntax(file, line, "'}' solto na f-string (use '}}')");

        if (c != '{') { sb_addc(&buf, c); i++; continue; }

        int depth = 1;
        char q = 0;
        size_t j = i + 1;
        while (j < len && depth) {
            char d = text[j];
            if (q) {
                if (d == '\\') j++;
                else if (d == q) q = 0;
            } else if (d == '"' || d == '\'') q = d;
            else if (d == '{') depth++;
            else if (d == '}') depth--;
            j++;
        }
        if (depth) syntax(file, line, "'{' sem fechar na f-string");

        if (buf.len) {
            Node *lit = node(&dummy, N_LIT, line);
            ObjStr *s = str_new(buf.data, buf.len);
            s->h.permanent = 1;
            lit->lit = OBJ_VAL(s);
            add_item(f, lit);
            buf.len = 0;
        }

        const char *inner = text + i + 1;
        size_t ilen = j - 1 - (i + 1);
        Node *fmt = node(&dummy, N_FMT, line);
        int pipe = find_pipe(inner, ilen);
        size_t elen = ilen;

        if (pipe >= 0) {
            const char *spec = inner + pipe + 1;
            size_t slen = ilen - pipe - 1;
            while (slen && (*spec == ' ')) { spec++; slen--; }
            while (slen && spec[slen - 1] == ' ') slen--;
            fmt->name = str_new(spec, slen);
            fmt->name->h.permanent = 1;
            elen = pipe;
        }

        char *expr = strndup(inner, elen);
        Parser sub = {0};
        sub.file = file;
        tokenize(&sub, expr, line);
        free(expr);
        while (peek(&sub) == K_SEP) advance(&sub);
        if (peek(&sub) == K_EOF) syntax(file, line, "expressão vazia na f-string");
        fmt->a = expression(&sub, 0);
        while (peek(&sub) == K_SEP) advance(&sub);
        if (peek(&sub) != K_EOF) syntax(file, line, "expressão inválida na f-string");
        free(sub.toks);

        add_item(f, fmt);
        i = j;
    }

    if (buf.len) {
        Node *lit = node(&dummy, N_LIT, line);
        ObjStr *s = str_new(buf.data, buf.len);
        s->h.permanent = 1;
        lit->lit = OBJ_VAL(s);
        add_item(f, lit);
    }
    free(buf.data);
    return f;
}

/* ---------------- entrada ---------------- */

Node *parse_program(const char *src, const char *file) {
    Parser p = {0};
    p.file = file;
    tokenize(&p, src, 1);

    Node *prog = node(&p, N_BLOCK, 1);
    parse_items(&p, prog, K_EOF);
    if (peek(&p) != K_EOF) {
        char msg[64];
        snprintf(msg, sizeof msg, "'%s' inesperado", kind_name(peek(&p)));
        syntax(file, peekt(&p, 0)->line, msg);
    }
    free(p.toks);
    return prog;
}
