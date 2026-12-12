/* =====================================================
 * Módulos embutidos: json, time, socket
 * "context json" não procura arquivo: usa estas funções.
 * ===================================================== */

#define _GNU_SOURCE
#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <dlfcn.h>

#define NATIVE(name) static Value name(int argc, Value *argv, ObjDict *kw)

/* ---------------- ajudantes ---------------- */

static void need(int argc, int min, int max, const char *name) {
    if (argc < min || (max >= 0 && argc > max))
        zyn_error(EXC_TypeError, "%s: número de argumentos inválido (%d)", name, argc);
}

static bool kwarg(ObjDict *kw, const char *name, Value *out) {
    return kw && kw->t.count && table_get(&kw->t, OBJ_VAL(intern_c(name)), out);
}

static ObjStr *a_str(Value v, const char *fn) {
    if (!IS_OBJ(v, O_STR)) zyn_error(EXC_TypeError, "%s espera texto, recebeu '%s'", fn, type_name(v));
    return AS_STR(v);
}

static int64_t a_int(Value v, const char *fn) {
    if (v.k == V_INT) return v.as.i;
    if (v.k == V_BOOL) return v.as.b;
    zyn_error(EXC_TypeError, "%s espera inteiro, recebeu '%s'", fn, type_name(v));
}

static double a_num(Value v, const char *fn) {
    if (v.k == V_INT) return (double)v.as.i;
    if (v.k == V_FLOAT) return v.as.f;
    if (v.k == V_BOOL) return v.as.b;
    zyn_error(EXC_TypeError, "%s espera número, recebeu '%s'", fn, type_name(v));
}

static void dset(ObjDict *d, const char *key, Value v) {
    table_set(&d->t, OBJ_VAL(intern_c(key)), v);
}

static void defn(ObjEnv *env, const char *name, NativeFn fn) {
    env_set(env, intern_c(name), OBJ_VAL(native_new(name, fn, -1)));
}

/* =====================================================
 * JSON
 * ===================================================== */

#define JSON_MAX_DEPTH 200

static void json_str(SB *sb, ObjStr *s) {
    sb_addc(sb, '"');
    for (uint32_t i = 0; i < s->len; i++) {
        unsigned char c = s->chars[i];
        switch (c) {
        case '"': sb_adds(sb, "\\\""); break;
        case '\\': sb_adds(sb, "\\\\"); break;
        case '\n': sb_adds(sb, "\\n"); break;
        case '\r': sb_adds(sb, "\\r"); break;
        case '\t': sb_adds(sb, "\\t"); break;
        case '\b': sb_adds(sb, "\\b"); break;
        case '\f': sb_adds(sb, "\\f"); break;
        default:
            if (c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\u%04x", c);
                sb_adds(sb, buf);
            } else sb_addc(sb, (char)c);
        }
    }
    sb_addc(sb, '"');
}

static void json_nl(SB *sb, int indent, int level) {
    sb_addc(sb, '\n');
    for (int i = 0; i < indent * level; i++) sb_addc(sb, ' ');
}

static void json_write(SB *sb, Value v, int indent, int level) {
    if (level > JSON_MAX_DEPTH)
        zyn_error(EXC_ValueError, "json: estrutura circular ou funda demais");
    switch (v.k) {
    case V_NONE: sb_adds(sb, "null"); return;
    case V_BOOL: sb_adds(sb, v.as.b ? "true" : "false"); return;
    case V_INT: { char b[32]; snprintf(b, sizeof b, "%lld", (long long)v.as.i); sb_adds(sb, b); return; }
    case V_FLOAT: {
        if (isnan(v.as.f) || isinf(v.as.f)) zyn_error(EXC_ValueError, "json: nan/inf não são válidos");
        ObjStr *r = to_repr(v);
        sb_add(sb, r->chars, r->len);
        return;
    }
    case V_OBJ: break;
    default: zyn_error(EXC_TypeError, "json: '%s' não é serializável", type_name(v));
    }

    switch (v.as.o->kind) {
    case O_STR: json_str(sb, AS_STR(v)); return;
    case O_RANGE:
    case O_LIST: {
        ObjList *l = to_list(v);
        if (!l->len) { sb_adds(sb, "[]"); return; }
        sb_addc(sb, '[');
        for (int64_t i = 0; i < l->len; i++) {
            if (i) sb_adds(sb, indent ? "," : ", ");
            if (indent) json_nl(sb, indent, level + 1);
            json_write(sb, l->items[i], indent, level + 1);
        }
        if (indent) json_nl(sb, indent, level);
        sb_addc(sb, ']');
        return;
    }
    case O_DICT: {
        Table *t = &AS_DICT(v)->t;
        if (!t->count) { sb_adds(sb, "{}"); return; }
        sb_addc(sb, '{');
        bool first = true;
        for (int64_t i = 0; i < t->used; i++) {
            DictEntry *e = &t->entries[i];
            if (e->deleted) continue;
            if (!first) sb_adds(sb, indent ? "," : ", ");
            first = false;
            if (indent) json_nl(sb, indent, level + 1);
            Value k = e->key;
            if (IS_OBJ(k, O_STR)) json_str(sb, AS_STR(k));
            else if (k.k == V_INT || k.k == V_FLOAT || k.k == V_BOOL || k.k == V_NONE) {
                ObjStr *ks = k.k == V_BOOL ? str_c(k.as.b ? "true" : "false")
                           : k.k == V_NONE ? str_c("null") : to_str(k);
                json_str(sb, ks);
            } else zyn_error(EXC_TypeError, "json: chave do tipo '%s' não é válida", type_name(k));
            sb_adds(sb, ": ");
            json_write(sb, e->val, indent, level + 1);
        }
        if (indent) json_nl(sb, indent, level);
        sb_addc(sb, '}');
        return;
    }
    default:
        zyn_error(EXC_TypeError, "json: '%s' não é serializável", type_name(v));
    }
}

NATIVE(json_dumps) {
    need(argc, 1, 2, "dumps");
    int indent = 0;
    Value iv = argc > 1 ? argv[1] : NONE_VAL;
    kwarg(kw, "indent", &iv);
    if (iv.k != V_NONE) {
        indent = (int)a_int(iv, "dumps");
        if (indent < 0 || indent > 16) zyn_error(EXC_ValueError, "dumps: indent deve ficar entre 0 e 16");
    }
    SB sb;
    sb_init(&sb);
    json_write(&sb, argv[0], indent, 0);
    return OBJ_VAL(sb_finish(&sb));
}

typedef struct { const char *s; size_t n, i; int depth; } JP;

_Noreturn static void jfail(JP *p, const char *msg) {
    int line = 1, col = 1;
    for (size_t k = 0; k < p->i && k < p->n; k++) {
        if (p->s[k] == '\n') { line++; col = 1; } else col++;
    }
    zyn_error(EXC_ValueError, "json inválido (linha %d, coluna %d): %s", line, col, msg);
}

static void jws(JP *p) {
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' ||
                           p->s[p->i] == '\n' || p->s[p->i] == '\r')) p->i++;
}

static void utf8_add(SB *b, uint32_t cp) {
    char o[4];
    int n;
    if (cp < 0x80) { o[0] = cp; n = 1; }
    else if (cp < 0x800) { o[0] = 0xC0 | (cp >> 6); o[1] = 0x80 | (cp & 0x3F); n = 2; }
    else if (cp < 0x10000) { o[0] = 0xE0 | (cp >> 12); o[1] = 0x80 | ((cp >> 6) & 0x3F); o[2] = 0x80 | (cp & 0x3F); n = 3; }
    else { o[0] = 0xF0 | (cp >> 18); o[1] = 0x80 | ((cp >> 12) & 0x3F); o[2] = 0x80 | ((cp >> 6) & 0x3F); o[3] = 0x80 | (cp & 0x3F); n = 4; }
    sb_add(b, o, n);
}

static uint32_t hex4(JP *p) {
    if (p->i + 4 > p->n) jfail(p, "escape \\u incompleto");
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        if (!isxdigit((unsigned char)c)) jfail(p, "escape \\u inválido");
        v = v * 16 + (isdigit((unsigned char)c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    return v;
}

static ObjStr *jstring(JP *p) {
    p->i++;   /* aspa de abertura */
    SB sb;
    sb_init(&sb);
    while (1) {
        if (p->i >= p->n) { free(sb.data); jfail(p, "texto sem fechar"); }
        unsigned char c = p->s[p->i++];
        if (c == '"') break;
        if (c < 0x20) { free(sb.data); p->i--; jfail(p, "caractere de controle dentro do texto"); }
        if (c != '\\') { sb_addc(&sb, (char)c); continue; }
        if (p->i >= p->n) { free(sb.data); jfail(p, "escape incompleto"); }
        char e = p->s[p->i++];
        switch (e) {
        case '"': sb_addc(&sb, '"'); break;
        case '\\': sb_addc(&sb, '\\'); break;
        case '/': sb_addc(&sb, '/'); break;
        case 'b': sb_addc(&sb, '\b'); break;
        case 'f': sb_addc(&sb, '\f'); break;
        case 'n': sb_addc(&sb, '\n'); break;
        case 'r': sb_addc(&sb, '\r'); break;
        case 't': sb_addc(&sb, '\t'); break;
        case 'u': {
            uint32_t cp = hex4(p);
            if (cp >= 0xD800 && cp < 0xDC00) {
                if (p->i + 1 < p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                    p->i += 2;
                    uint32_t lo = hex4(p);
                    if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    else { free(sb.data); jfail(p, "par substituto inválido"); }
                } else { free(sb.data); jfail(p, "par substituto incompleto"); }
            }
            utf8_add(&sb, cp);
            break;
        }
        default: free(sb.data); p->i--; jfail(p, "escape inválido");
        }
    }
    return sb_finish(&sb);
}

static Value jvalue(JP *p);

static Value jnumber(JP *p) {
    size_t st = p->i;
    bool is_float = false;
    if (p->s[p->i] == '-') p->i++;
    if (p->i >= p->n || !isdigit((unsigned char)p->s[p->i])) jfail(p, "número inválido");
    if (p->s[p->i] == '0' && p->i + 1 < p->n && isdigit((unsigned char)p->s[p->i + 1]))
        jfail(p, "número com zero à esquerda");
    while (p->i < p->n && isdigit((unsigned char)p->s[p->i])) p->i++;
    if (p->i < p->n && p->s[p->i] == '.') {
        is_float = true;
        p->i++;
        if (p->i >= p->n || !isdigit((unsigned char)p->s[p->i])) jfail(p, "número inválido");
        while (p->i < p->n && isdigit((unsigned char)p->s[p->i])) p->i++;
    }
    if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
        is_float = true;
        p->i++;
        if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) p->i++;
        if (p->i >= p->n || !isdigit((unsigned char)p->s[p->i])) jfail(p, "número inválido");
        while (p->i < p->n && isdigit((unsigned char)p->s[p->i])) p->i++;
    }
    char buf[400];
    size_t len = p->i - st;
    if (len >= sizeof buf) jfail(p, "número grande demais");
    memcpy(buf, p->s + st, len);
    buf[len] = 0;
    if (!is_float) {
        errno = 0;
        long long x = strtoll(buf, NULL, 10);
        if (errno != ERANGE) return INT_VAL(x);
    }
    return FLOAT_VAL(strtod(buf, NULL));
}

static bool jlit(JP *p, const char *w) {
    size_t n = strlen(w);
    if (p->i + n <= p->n && memcmp(p->s + p->i, w, n) == 0) { p->i += n; return true; }
    return false;
}

static Value jvalue(JP *p) {
    jws(p);
    if (p->i >= p->n) jfail(p, "fim inesperado");
    if (++p->depth > JSON_MAX_DEPTH) jfail(p, "aninhamento fundo demais");
    char c = p->s[p->i];
    Value out;

    if (c == '{') {
        p->i++;
        ObjDict *d = dict_new();
        out = OBJ_VAL(d);
        jws(p);
        if (p->i < p->n && p->s[p->i] == '}') p->i++;
        else while (1) {
            jws(p);
            if (p->i >= p->n || p->s[p->i] != '"') jfail(p, "esperado texto como chave");
            Value k = OBJ_VAL(jstring(p));
            jws(p);
            if (p->i >= p->n || p->s[p->i] != ':') jfail(p, "esperado ':'");
            p->i++;
            Value v = jvalue(p);
            table_set(&d->t, k, v);
            jws(p);
            if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
            if (p->i < p->n && p->s[p->i] == '}') { p->i++; break; }
            jfail(p, "esperado ',' ou '}'");
        }
    } else if (c == '[') {
        p->i++;
        ObjList *l = list_new(0);
        out = OBJ_VAL(l);
        jws(p);
        if (p->i < p->n && p->s[p->i] == ']') p->i++;
        else while (1) {
            list_push(l, jvalue(p));
            jws(p);
            if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
            if (p->i < p->n && p->s[p->i] == ']') { p->i++; break; }
            jfail(p, "esperado ',' ou ']'");
        }
    } else if (c == '"') out = OBJ_VAL(jstring(p));
    else if (c == '-' || isdigit((unsigned char)c)) out = jnumber(p);
    else if (jlit(p, "true")) out = BOOL_VAL(true);
    else if (jlit(p, "false")) out = BOOL_VAL(false);
    else if (jlit(p, "null")) out = NONE_VAL;
    else jfail(p, "valor inválido");

    p->depth--;
    return out;
}

static Value json_parse_text(ObjStr *s) {
    JP p = {s->chars, s->len, 0, 0};
    Value v = jvalue(&p);
    jws(&p);
    if (p.i < p.n) jfail(&p, "texto sobrando depois do valor");
    return v;
}

NATIVE(json_loads) {
    (void)kw;
    need(argc, 1, 1, "loads");
    return json_parse_text(a_str(argv[0], "loads"));
}

static FILE *jfile(Value v, const char *fn) {
    if (!IS_OBJ(v, O_FILE)) zyn_error(EXC_TypeError, "%s espera um arquivo aberto com open", fn);
    FILE *fp = ((ObjFile *)v.as.o)->fp;
    if (!fp) zyn_error(EXC_IOError, "arquivo já foi fechado");
    return fp;
}

/* load:{arquivo} -> lê o arquivo aberto e converte */
NATIVE(json_load) {
    (void)kw;
    need(argc, 1, 1, "load");
    FILE *fp = jfile(argv[0], "load");
    SB sb;
    sb_init(&sb);
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) sb_add(&sb, buf, n);
    return json_parse_text(sb_finish(&sb));
}

/* dump:{valor, arquivo, indent = 2} */
NATIVE(json_dump) {
    need(argc, 2, 3, "dump");
    FILE *fp = jfile(argv[1], "dump");
    Value args[2] = {argv[0], argc > 2 ? argv[2] : NONE_VAL};
    ObjStr *s = AS_STR(json_dumps(2, args, kw));
    fwrite(s->chars, 1, s->len, fp);
    return NONE_VAL;
}

/* =====================================================
 * TIME
 * ===================================================== */

NATIVE(time_time) {
    (void)argc; (void)argv; (void)kw;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return FLOAT_VAL(ts.tv_sec + ts.tv_nsec / 1e9);
}

NATIVE(time_monotonic) {
    (void)argc; (void)argv; (void)kw;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return FLOAT_VAL(ts.tv_sec + ts.tv_nsec / 1e9);
}

NATIVE(time_sleep) {
    (void)kw;
    need(argc, 1, 1, "sleep");
    double s = a_num(argv[0], "sleep");
    if (s < 0) zyn_error(EXC_ValueError, "sleep: tempo negativo");
    fflush(stdout);
    struct timespec ts = {(time_t)s, (long)((s - floor(s)) * 1e9)};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
    return NONE_VAL;
}

static bool get_tm(int argc, Value *argv, struct tm *out, bool utc, const char *fn, int idx) {
    time_t t;
    if (argc > idx && argv[idx].k != V_NONE) t = (time_t)a_num(argv[idx], fn);
    else t = time(NULL);
    return (utc ? gmtime_r(&t, out) : localtime_r(&t, out)) != NULL;
}

static Value tm_dict(struct tm *tm) {
    ObjDict *d = dict_new();
    dset(d, "year", INT_VAL(tm->tm_year + 1900));
    dset(d, "month", INT_VAL(tm->tm_mon + 1));
    dset(d, "day", INT_VAL(tm->tm_mday));
    dset(d, "hour", INT_VAL(tm->tm_hour));
    dset(d, "minute", INT_VAL(tm->tm_min));
    dset(d, "second", INT_VAL(tm->tm_sec));
    dset(d, "weekday", INT_VAL((tm->tm_wday + 6) % 7));   /* 0 = segunda */
    dset(d, "yday", INT_VAL(tm->tm_yday + 1));
    return OBJ_VAL(d);
}

NATIVE(time_localtime) {
    (void)kw;
    need(argc, 0, 1, "localtime");
    struct tm tm;
    if (!get_tm(argc, argv, &tm, false, "localtime", 0)) zyn_error(EXC_ValueError, "tempo inválido");
    return tm_dict(&tm);
}

NATIVE(time_gmtime) {
    (void)kw;
    need(argc, 0, 1, "gmtime");
    struct tm tm;
    if (!get_tm(argc, argv, &tm, true, "gmtime", 0)) zyn_error(EXC_ValueError, "tempo inválido");
    return tm_dict(&tm);
}

NATIVE(time_strftime) {
    (void)kw;
    need(argc, 1, 2, "strftime");
    ObjStr *fmt = a_str(argv[0], "strftime");
    struct tm tm;
    if (!get_tm(argc, argv, &tm, false, "strftime", 1)) zyn_error(EXC_ValueError, "tempo inválido");
    if (!fmt->len) return OBJ_VAL(str_c(""));
    size_t cap = fmt->len * 8 + 64;
    char *buf = malloc(cap);
    size_t n = strftime(buf, cap, fmt->chars, &tm);
    ObjStr *r = str_new(buf, n);
    free(buf);
    return OBJ_VAL(r);
}

NATIVE(time_now) {
    (void)argc; (void)argv; (void)kw;
    struct tm tm;
    time_t t = time(NULL);
    localtime_r(&t, &tm);
    char buf[32];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    return OBJ_VAL(str_c(buf));
}

static int64_t dget(Table *t, const char *key, int64_t def, bool required) {
    Value v;
    if (table_get(t, OBJ_VAL(intern_c(key)), &v)) return a_int(v, "mktime");
    if (required) zyn_error(EXC_KeyError, "mktime: falta '%s'", key);
    return def;
}

NATIVE(time_mktime) {
    (void)kw;
    need(argc, 1, 1, "mktime");
    if (!IS_OBJ(argv[0], O_DICT)) zyn_error(EXC_TypeError, "mktime espera um dicionário (veja localtime)");
    Table *t = &AS_DICT(argv[0])->t;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = (int)dget(t, "year", 0, true) - 1900;
    tm.tm_mon = (int)dget(t, "month", 0, true) - 1;
    tm.tm_mday = (int)dget(t, "day", 0, true);
    tm.tm_hour = (int)dget(t, "hour", 0, false);
    tm.tm_min = (int)dget(t, "minute", 0, false);
    tm.tm_sec = (int)dget(t, "second", 0, false);
    tm.tm_isdst = -1;
    return FLOAT_VAL((double)mktime(&tm));
}


/* =====================================================
 * TLS / SSL  (OpenSSL carregado em tempo de execução)
 *
 * Não há dependência em tempo de compilação: a libssl é aberta com
 * dlopen na primeira vez que alguém usa TLS. Assim o interpretador
 * compila em qualquer alvo (inclusive com o Zig) e sem OpenSSL
 * instalado só o TLS fica indisponível.
 * ===================================================== */

typedef struct SSL SSL;
typedef struct SSL_CTX SSL_CTX;

static struct {
    int tried, ok;
    char err[256];
    const void *(*TLS_client_method)(void);
    const void *(*TLS_server_method)(void);
    SSL_CTX *(*SSL_CTX_new)(const void *);
    void (*SSL_CTX_free)(SSL_CTX *);
    void (*SSL_CTX_set_verify)(SSL_CTX *, int, void *);
    int (*SSL_CTX_set_default_verify_paths)(SSL_CTX *);
    int (*SSL_CTX_load_verify_locations)(SSL_CTX *, const char *, const char *);
    int (*SSL_CTX_use_certificate_chain_file)(SSL_CTX *, const char *);
    int (*SSL_CTX_use_PrivateKey_file)(SSL_CTX *, const char *, int);
    int (*SSL_CTX_check_private_key)(const SSL_CTX *);
    long (*SSL_CTX_ctrl)(SSL_CTX *, int, long, void *);
    unsigned long (*SSL_CTX_set_options)(SSL_CTX *, unsigned long);
    SSL *(*SSL_new)(SSL_CTX *);
    void (*SSL_free)(SSL *);
    int (*SSL_set_fd)(SSL *, int);
    int (*SSL_connect)(SSL *);
    int (*SSL_accept)(SSL *);
    int (*SSL_read)(SSL *, void *, int);
    int (*SSL_write)(SSL *, const void *, int);
    int (*SSL_shutdown)(SSL *);
    int (*SSL_get_error)(const SSL *, int);
    long (*SSL_ctrl)(SSL *, int, long, void *);
    int (*SSL_set1_host)(SSL *, const char *);
    void *(*SSL_get0_param)(SSL *);
    int (*X509_VERIFY_PARAM_set1_ip_asc)(void *, const char *);
    long (*SSL_get_verify_result)(const SSL *);
    const char *(*SSL_get_version)(const SSL *);
    const void *(*SSL_get_current_cipher)(const SSL *);
    const char *(*SSL_CIPHER_get_name)(const void *);
    unsigned long (*ERR_get_error)(void);
    void (*ERR_clear_error)(void);
    void (*ERR_error_string_n)(unsigned long, char *, size_t);
    const char *(*X509_verify_cert_error_string)(long);
} T;

#define SSL_ERROR_SSL 1
#define SSL_ERROR_WANT_READ 2
#define SSL_ERROR_WANT_WRITE 3
#define SSL_ERROR_SYSCALL 5
#define SSL_ERROR_ZERO_RETURN 6

static void *tls_sym(void *h1, void *h2, const char *name) {
    void *p = h1 ? dlsym(h1, name) : NULL;
    if (!p && h2) p = dlsym(h2, name);
    return p;
}

static bool tls_load(void) {
    if (T.tried) return T.ok;
    T.tried = 1;
    static const char *ssl_names[] = {
#ifdef __APPLE__
        "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib",
        "/usr/local/opt/openssl@3/lib/libssl.3.dylib",
        "libssl.3.dylib",
#else
        "libssl.so.3", "libssl.so.1.1", "libssl.so",
#endif
        NULL};
    static const char *crypto_names[] = {
#ifdef __APPLE__
        "/opt/homebrew/opt/openssl@3/lib/libcrypto.3.dylib",
        "/usr/local/opt/openssl@3/lib/libcrypto.3.dylib",
        "libcrypto.3.dylib",
#else
        "libcrypto.so.3", "libcrypto.so.1.1", "libcrypto.so",
#endif
        NULL};
    void *hs = NULL, *hc = NULL;
    for (int i = 0; ssl_names[i] && !hs; i++) hs = dlopen(ssl_names[i], RTLD_NOW | RTLD_GLOBAL);
    for (int i = 0; crypto_names[i] && !hc; i++) hc = dlopen(crypto_names[i], RTLD_NOW | RTLD_GLOBAL);
    if (!hs) {
        snprintf(T.err, sizeof T.err, "OpenSSL (libssl) não encontrado neste sistema");
        return false;
    }
#define L(n) do { *(void **)&T.n = tls_sym(hs, hc, #n); \
    if (!T.n) { snprintf(T.err, sizeof T.err, "libssl incompatível: falta %s", #n); return false; } } while (0)
    L(TLS_client_method); L(TLS_server_method); L(SSL_CTX_new); L(SSL_CTX_free);
    L(SSL_CTX_set_verify); L(SSL_CTX_set_default_verify_paths); L(SSL_CTX_load_verify_locations);
    L(SSL_CTX_use_certificate_chain_file); L(SSL_CTX_use_PrivateKey_file); L(SSL_CTX_check_private_key);
    L(SSL_CTX_ctrl); L(SSL_CTX_set_options); L(SSL_new); L(SSL_free); L(SSL_set_fd);
    L(SSL_connect); L(SSL_accept); L(SSL_read); L(SSL_write); L(SSL_shutdown); L(SSL_get_error);
    L(SSL_ctrl); L(SSL_set1_host); L(SSL_get0_param); L(X509_VERIFY_PARAM_set1_ip_asc);
    L(SSL_get_verify_result); L(SSL_get_version); L(SSL_get_current_cipher); L(SSL_CIPHER_get_name);
    L(ERR_get_error); L(ERR_clear_error); L(ERR_error_string_n); L(X509_verify_cert_error_string);
#undef L
    T.ok = 1;
    return true;
}

static void tls_need(void) {
    if (!tls_load()) zyn_error(EXC_IOError, "TLS indisponível: %s", T.err);
}

void tls_release(ObjSocket *s) {
    if (s->ssl) { T.SSL_free(s->ssl); s->ssl = NULL; }
    if (s->ctx) { T.SSL_CTX_free(s->ctx); s->ctx = NULL; }
}

/* mensagem da fila de erros do OpenSSL (e a causa da verificação) */
static void tls_errmsg(SSL *ssl, char *out, size_t n) {
    unsigned long e = T.ERR_get_error();
    char buf[200] = "erro desconhecido";
    if (e) T.ERR_error_string_n(e, buf, sizeof buf);
    const char *colon = strrchr(buf, ':');
    const char *msg = colon ? colon + 1 : buf;
    long vr = ssl ? T.SSL_get_verify_result(ssl) : 0;
    if (vr != 0) snprintf(out, n, "%s (%s)", msg, T.X509_verify_cert_error_string(vr));
    else snprintf(out, n, "%s", msg);
}

/* Interpreta o retorno de uma operação SSL. Devolve 0 se for fim de
 * conexão; levanta IOError nos demais casos de falha. */
static _Noreturn void tls_fail(SSL *ssl, int ret, const char *what) {
    int err = T.SSL_get_error(ssl, ret);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE ||
        (err == SSL_ERROR_SYSCALL && (errno == EAGAIN || errno == EWOULDBLOCK)))
        zyn_error(EXC_IOError, "%s: tempo esgotado", what);
    if (err == SSL_ERROR_SYSCALL && errno)
        zyn_error(EXC_IOError, "%s: %s", what, strerror(errno));
    char m[300];
    tls_errmsg(ssl, m, sizeof m);
    zyn_error(EXC_IOError, "%s: falha TLS: %s", what, m);
}

/* lê até n bytes; 0 = conexão encerrada */
static ssize_t tls_read(ObjSocket *s, void *buf, size_t n) {
    T.ERR_clear_error();
    errno = 0;
    int r = T.SSL_read(s->ssl, buf, n > 0x40000000 ? 0x40000000 : (int)n);
    if (r > 0) return r;
    int err = T.SSL_get_error(s->ssl, r);
    if (err == SSL_ERROR_ZERO_RETURN) return 0;
    if (err == SSL_ERROR_SYSCALL && r == 0 && !errno) return 0;   /* fechou sem close_notify */
    tls_fail(s->ssl, r, "recv");
}

static void tls_write_all(ObjSocket *s, const char *p, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        T.ERR_clear_error();
        size_t chunk = len - sent > 0x40000000 ? 0x40000000 : len - sent;
        int r = T.SSL_write(s->ssl, p + sent, (int)chunk);
        if (r <= 0) tls_fail(s->ssl, r, "send");
        sent += (size_t)r;
    }
}

static SSL_CTX *tls_ctx(bool server) {
    tls_need();
    SSL_CTX *c = T.SSL_CTX_new(server ? T.TLS_server_method() : T.TLS_client_method());
    if (!c) zyn_error(EXC_IOError, "TLS: não foi possível criar o contexto");
    T.SSL_CTX_ctrl(c, 123 /* SET_MIN_PROTO_VERSION */, 0x0303 /* TLS 1.2 */, NULL);
    T.SSL_CTX_set_options(c, 1ul << 7 /* IGNORE_UNEXPECTED_EOF */);
    return c;
}

static bool opt_bool(ObjDict *kw, const char *name, bool def) {
    Value v;
    if (!kwarg(kw, name, &v)) return def;
    return v.k == V_NONE ? def : (a_int(v, name) != 0);
}

/* Handshake de cliente sobre um fd já conectado. */
static void tls_client_wrap(ObjSocket *s, const char *host, ObjDict *kw) {
    bool verify = opt_bool(kw, "verify", true);
    Value cav = NONE_VAL, snv = NONE_VAL;
    kwarg(kw, "ca", &cav);
    kwarg(kw, "servername", &snv);
    SSL_CTX *ctx = tls_ctx(false);
    if (verify) {
        if (cav.k != V_NONE) {
            if (!T.SSL_CTX_load_verify_locations(ctx, a_str(cav, "ca")->chars, NULL)) {
                T.SSL_CTX_free(ctx);
                zyn_error(EXC_IOError, "TLS: não foi possível ler o certificado CA '%s'", AS_STR(cav)->chars);
            }
        } else {
            T.SSL_CTX_set_default_verify_paths(ctx);
        }
        T.SSL_CTX_set_verify(ctx, 1 /* PEER */, NULL);
    } else {
        T.SSL_CTX_set_verify(ctx, 0 /* NONE */, NULL);
    }
    SSL *ssl = T.SSL_new(ctx);
    T.SSL_CTX_free(ctx);          /* o SSL guarda sua própria referência */
    if (!ssl) zyn_error(EXC_IOError, "TLS: falha ao criar a conexão");
    const char *name = snv.k != V_NONE ? a_str(snv, "servername")->chars : host;
    struct in_addr ia4;
    bool is_ip = name && inet_pton(AF_INET, name, &ia4) == 1;
    if (name && *name) {
        if (is_ip) {
            if (verify) T.X509_VERIFY_PARAM_set1_ip_asc(T.SSL_get0_param(ssl), name);
        } else {
            T.SSL_ctrl(ssl, 55 /* SET_TLSEXT_HOSTNAME */, 0, (void *)name);
            if (verify) T.SSL_set1_host(ssl, name);
        }
    }
    T.SSL_set_fd(ssl, s->fd);
    T.ERR_clear_error();
    errno = 0;
    int r = T.SSL_connect(ssl);
    if (r != 1) {
        int err = T.SSL_get_error(ssl, r);
        char m[300];
        if (err == SSL_ERROR_SSL) tls_errmsg(ssl, m, sizeof m);
        else snprintf(m, sizeof m, "%s", (errno == EAGAIN || errno == EWOULDBLOCK) ? "tempo esgotado"
                      : errno ? strerror(errno) : "conexão encerrada pelo servidor");
        T.SSL_free(ssl);
        zyn_error(EXC_IOError, "TLS: handshake falhou: %s", m);
    }
    s->ssl = ssl;
}

/* Contexto de servidor a partir de cert + key (PEM). */
static SSL_CTX *tls_server_ctx(ObjStr *cert, ObjStr *key) {
    SSL_CTX *ctx = tls_ctx(true);
    T.ERR_clear_error();
    if (T.SSL_CTX_use_certificate_chain_file(ctx, cert->chars) != 1) {
        char m[300]; tls_errmsg(NULL, m, sizeof m);
        T.SSL_CTX_free(ctx);
        zyn_error(EXC_IOError, "TLS: não foi possível ler o certificado '%s': %s", cert->chars, m);
    }
    if (T.SSL_CTX_use_PrivateKey_file(ctx, key->chars, 1 /* PEM */) != 1) {
        char m[300]; tls_errmsg(NULL, m, sizeof m);
        T.SSL_CTX_free(ctx);
        zyn_error(EXC_IOError, "TLS: não foi possível ler a chave '%s': %s", key->chars, m);
    }
    if (T.SSL_CTX_check_private_key(ctx) != 1) {
        T.SSL_CTX_free(ctx);
        zyn_error(EXC_IOError, "TLS: a chave não corresponde ao certificado");
    }
    return ctx;
}

/* =====================================================
 * SOCKET  (TCP, IPv4, com TLS opcional)
 * ===================================================== */

_Noreturn static void sock_fail(const char *what) {
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        zyn_error(EXC_IOError, "%s: tempo esgotado", what);
    zyn_error(EXC_IOError, "%s: %s", what, strerror(errno));
}

static ObjSocket *sock_new(int fd) {
    ObjSocket *s = gc_alloc(sizeof(ObjSocket), O_SOCKET);
    s->fd = fd;
    s->ssl = NULL;
    s->ctx = NULL;
    return s;
}

static int sock_fd(Value v) {
    if (!IS_OBJ(v, O_SOCKET)) zyn_error(EXC_TypeError, "esperado um socket");
    int fd = ((ObjSocket *)v.as.o)->fd;
    if (fd < 0) zyn_error(EXC_IOError, "socket já foi fechado");
    return fd;
}

static int new_fd(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) sock_fail("socket");
    return fd;
}

NATIVE(sock_socket) {
    (void)argc; (void)argv; (void)kw;
    return OBJ_VAL(sock_new(new_fd()));
}

static void do_connect(int fd, ObjStr *host, int64_t port) {
    if (port < 0 || port > 65535) zyn_error(EXC_ValueError, "porta inválida: %lld", (long long)port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[16];
    snprintf(ps, sizeof ps, "%d", (int)port);
    int rc = getaddrinfo(host->chars, ps, &hints, &res);
    if (rc != 0) zyn_error(EXC_IOError, "connect: endereço '%s' não encontrado (%s)", host->chars, gai_strerror(rc));
    int r = connect(fd, res->ai_addr, res->ai_addrlen);
    int saved = errno;
    freeaddrinfo(res);
    errno = saved;
    if (r < 0) sock_fail("connect");
}

static void do_bind(int fd, ObjStr *host, int64_t port) {
    if (port < 0 || port > 65535) zyn_error(EXC_ValueError, "porta inválida: %lld", (long long)port);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (!host->len || !strcmp(host->chars, "0.0.0.0")) a.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (!strcmp(host->chars, "localhost")) a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    else if (inet_pton(AF_INET, host->chars, &a.sin_addr) != 1)
        zyn_error(EXC_ValueError, "bind: endereço IPv4 inválido '%s'", host->chars);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) sock_fail("bind");
}

static void reuse(int fd) {
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
}

/* connect:{host, porta, tls=False, verify=True, ca=None, servername=None}
 *   -> socket já conectado (com handshake TLS se tls=True) */
NATIVE(sock_connect_fn) {
    need(argc, 2, 2, "connect");
    int fd = new_fd();
    ObjSocket *s = sock_new(fd);
    ObjStr *host = a_str(argv[0], "connect");
    do_connect(fd, host, a_int(argv[1], "connect"));
    if (opt_bool(kw, "tls", false)) tls_client_wrap(s, host->chars, kw);
    return OBJ_VAL(s);
}

/* server:{porta, host = "0.0.0.0", cert=None, key=None} -> socket ouvindo
 * Com cert e key (arquivos PEM) o servidor fala TLS: accept faz o handshake. */
NATIVE(sock_server_fn) {
    need(argc, 1, 2, "server");
    Value hv = argc > 1 ? argv[1] : OBJ_VAL(str_c("0.0.0.0"));
    kwarg(kw, "host", &hv);
    Value cert = NONE_VAL, key = NONE_VAL;
    kwarg(kw, "cert", &cert);
    kwarg(kw, "key", &key);
    if ((cert.k == V_NONE) != (key.k == V_NONE))
        zyn_error(EXC_ValueError, "server: cert e key devem ser usados juntos");
    SSL_CTX *ctx = NULL;
    if (cert.k != V_NONE) ctx = tls_server_ctx(a_str(cert, "cert"), a_str(key, "key"));
    int fd = new_fd();
    ObjSocket *s = sock_new(fd);
    s->ctx = ctx;
    reuse(fd);
    do_bind(fd, a_str(hv, "server"), a_int(argv[0], "server"));
    if (listen(fd, 128) < 0) sock_fail("listen");
    return OBJ_VAL(s);
}

NATIVE(sock_gethostname) {
    (void)argc; (void)argv; (void)kw;
    char buf[256];
    if (gethostname(buf, sizeof buf) < 0) sock_fail("gethostname");
    buf[sizeof buf - 1] = 0;
    return OBJ_VAL(str_c(buf));
}

/* ---- métodos do socket ---- */

NATIVE(sm_connect) {
    (void)kw;
    need(argc, 3, 3, "connect");
    do_connect(sock_fd(argv[0]), a_str(argv[1], "connect"), a_int(argv[2], "connect"));
    return NONE_VAL;
}

NATIVE(sm_bind) {
    (void)kw;
    need(argc, 3, 3, "bind");
    int fd = sock_fd(argv[0]);
    reuse(fd);
    do_bind(fd, a_str(argv[1], "bind"), a_int(argv[2], "bind"));
    return NONE_VAL;
}

NATIVE(sm_listen) {
    (void)kw;
    need(argc, 1, 2, "listen");
    if (listen(sock_fd(argv[0]), argc > 1 ? (int)a_int(argv[1], "listen") : 128) < 0) sock_fail("listen");
    return NONE_VAL;
}

NATIVE(sm_accept) {
    (void)argc; (void)kw;
    int fd = sock_fd(argv[0]);
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    int c;
    do { c = accept(fd, (struct sockaddr *)&a, &len); } while (c < 0 && errno == EINTR);
    if (c < 0) sock_fail("accept");
    ObjSocket *conn = sock_new(c);
    ObjSocket *lst = (ObjSocket *)argv[0].as.o;
    if (lst->ctx) {
        SSL *ssl = T.SSL_new(lst->ctx);
        if (!ssl) zyn_error(EXC_IOError, "TLS: falha ao criar a conexão");
        T.SSL_set_fd(ssl, c);
        T.ERR_clear_error();
        errno = 0;
        int r = T.SSL_accept(ssl);
        if (r != 1) {
            int err = T.SSL_get_error(ssl, r);
            char m[300];
            if (err == SSL_ERROR_SSL) tls_errmsg(ssl, m, sizeof m);
            else snprintf(m, sizeof m, "%s", (errno == EAGAIN || errno == EWOULDBLOCK) ? "tempo esgotado"
                          : errno ? strerror(errno) : "cliente encerrou a conexão");
            T.SSL_free(ssl);
            zyn_error(EXC_IOError, "TLS: handshake falhou: %s", m);
        }
        conn->ssl = ssl;
    }
    char ip[64], full[96];
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    snprintf(full, sizeof full, "%s:%d", ip, ntohs(a.sin_port));
    ObjList *out = list_new(2);
    list_push(out, OBJ_VAL(conn));
    list_push(out, OBJ_VAL(str_c(full)));
    return OBJ_VAL(out);
}

NATIVE(sm_send) {
    (void)kw;
    need(argc, 2, 2, "send");
    int fd = sock_fd(argv[0]);
    ObjStr *s = a_str(argv[1], "send");
    ObjSocket *so = (ObjSocket *)argv[0].as.o;
    if (so->ssl) { tls_write_all(so, s->chars, s->len); return INT_VAL((int64_t)s->len); }
    size_t sent = 0;
    while (sent < s->len) {
        ssize_t n = send(fd, s->chars + sent, s->len - sent, MSG_NOSIGNAL);
        if (n < 0) { if (errno == EINTR) continue; sock_fail("send"); }
        sent += (size_t)n;
    }
    return INT_VAL((int64_t)sent);
}

NATIVE(sm_recv) {
    (void)kw;
    need(argc, 1, 2, "recv");
    int fd = sock_fd(argv[0]);
    int64_t n = argc > 1 ? a_int(argv[1], "recv") : 4096;
    if (n <= 0 || n > (1 << 26)) zyn_error(EXC_ValueError, "recv: tamanho inválido");
    ObjSocket *so = (ObjSocket *)argv[0].as.o;
    if (so->ssl) {   /* um registro TLS tem no máximo 16 KB; buffer na pilha, sem vazar no erro */
        char tb[16384];
        ssize_t g = tls_read(so, tb, (size_t)n < sizeof tb ? (size_t)n : sizeof tb);
        return OBJ_VAL(str_new(tb, (size_t)g));
    }
    char *buf = malloc((size_t)n);
    ssize_t got;
    do { got = recv(fd, buf, (size_t)n, 0); } while (got < 0 && errno == EINTR);
    if (got < 0) { free(buf); sock_fail("recv"); }
    ObjStr *s = str_new(buf, (size_t)got);
    free(buf);
    return OBJ_VAL(s);
}

/* recvline:{} -> lê até \n (inclusive); "" se a conexão fechou */
NATIVE(sm_recvline) {
    (void)argc; (void)kw;
    int fd = sock_fd(argv[0]);
    SB sb;
    sb_init(&sb);
    while (1) {
        char c;
        ObjSocket *so = (ObjSocket *)argv[0].as.o;
        ssize_t got = so->ssl ? tls_read(so, &c, 1) : recv(fd, &c, 1, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { free(sb.data); sock_fail("recv"); }
        if (got == 0) break;
        sb_addc(&sb, c);
        if (c == '\n' || sb.len > (1 << 24)) break;
    }
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(sm_settimeout) {
    (void)kw;
    need(argc, 2, 2, "settimeout");
    int fd = sock_fd(argv[0]);
    double s = argv[1].k == V_NONE ? 0 : a_num(argv[1], "settimeout");
    if (s < 0) zyn_error(EXC_ValueError, "settimeout: tempo negativo");
    struct timeval tv = {(time_t)s, (suseconds_t)((s - floor(s)) * 1e6)};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return NONE_VAL;
}

NATIVE(sm_close) {
    (void)argc; (void)kw;
    ObjSocket *s = (ObjSocket *)argv[0].as.o;
    if (s->ssl) { T.SSL_shutdown(s->ssl); }
    tls_release(s);
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    return NONE_VAL;
}

/* starttls:{host, verify=True, ca=None, servername=None}
 * Faz o handshake TLS (como cliente) sobre um socket já conectado. */
NATIVE(sm_starttls) {
    need(argc, 1, 2, "starttls");
    sock_fd(argv[0]);
    ObjSocket *s = (ObjSocket *)argv[0].as.o;
    if (s->ssl) zyn_error(EXC_IOError, "starttls: a conexão já usa TLS");
    if (s->ctx) zyn_error(EXC_IOError, "starttls: socket de servidor não pode iniciar TLS de cliente");
    const char *host = NULL;
    Value hv;
    if (argc > 1) host = a_str(argv[1], "starttls")->chars;
    else if (kwarg(kw, "host", &hv)) host = a_str(hv, "starttls")->chars;
    tls_client_wrap(s, host, kw);
    return NONE_VAL;
}

/* tlsinfo:{} -> [versao = "TLSv1.3", cifra = "..."] ou None se não for TLS */
NATIVE(sm_tlsinfo) {
    (void)argc; (void)kw;
    ObjSocket *s = (ObjSocket *)argv[0].as.o;
    if (!s->ssl) return NONE_VAL;
    ObjDict *d = dict_new();
    dset(d, "versao", OBJ_VAL(str_c(T.SSL_get_version(s->ssl))));
    const void *ci = T.SSL_get_current_cipher(s->ssl);
    dset(d, "cifra", OBJ_VAL(str_c(ci ? T.SSL_CIPHER_get_name(ci) : "")));
    return OBJ_VAL(d);
}

/* tls_disponivel:{} -> True se a OpenSSL foi encontrada */
NATIVE(sock_tls_available) {
    (void)argc; (void)argv; (void)kw;
    return BOOL_VAL(tls_load());
}

/* =====================================================
 * Registro dos módulos
 * ===================================================== */

static ObjModule *make_module(const char *name, ObjEnv *env) {
    ObjModule *m = gc_alloc(sizeof(ObjModule), O_MODULE);
    m->name = intern_c(name);
    m->env = env;
    return m;
}

static ObjModule *build_json(void) {
    ObjEnv *e = env_new(g_builtins);
    defn(e, "dumps", json_dumps);
    defn(e, "loads", json_loads);
    defn(e, "dump", json_dump);
    defn(e, "load", json_load);
    return make_module("json", e);
}

static ObjModule *build_time(void) {
    ObjEnv *e = env_new(g_builtins);
    defn(e, "time", time_time);
    defn(e, "monotonic", time_monotonic);
    defn(e, "sleep", time_sleep);
    defn(e, "localtime", time_localtime);
    defn(e, "gmtime", time_gmtime);
    defn(e, "strftime", time_strftime);
    defn(e, "now", time_now);
    defn(e, "mktime", time_mktime);
    return make_module("time", e);
}

static ObjModule *build_socket(void) {
    ObjEnv *e = env_new(g_builtins);
    defn(e, "socket", sock_socket);
    defn(e, "connect", sock_connect_fn);
    defn(e, "server", sock_server_fn);
    defn(e, "gethostname", sock_gethostname);

    register_method(T_SOCKET, "connect", sm_connect);
    register_method(T_SOCKET, "bind", sm_bind);
    register_method(T_SOCKET, "listen", sm_listen);
    register_method(T_SOCKET, "accept", sm_accept);
    register_method(T_SOCKET, "send", sm_send);
    register_method(T_SOCKET, "sendall", sm_send);
    register_method(T_SOCKET, "recv", sm_recv);
    register_method(T_SOCKET, "recvline", sm_recvline);
    register_method(T_SOCKET, "settimeout", sm_settimeout);
    register_method(T_SOCKET, "close", sm_close);
    register_method(T_SOCKET, "starttls", sm_starttls);
    register_method(T_SOCKET, "tlsinfo", sm_tlsinfo);
    defn(e, "tls_available", sock_tls_available);
    return make_module("socket", e);
}

static const struct { const char *name; ObjModule *(*build)(void); } BUILTIN_MODULES[] = {
    {"json", build_json}, {"time", build_time}, {"socket", build_socket}, {NULL, NULL}
};

Value builtin_module(ObjStr *name) {
    for (int i = 0; BUILTIN_MODULES[i].name; i++) {
        if (strcmp(name->chars, BUILTIN_MODULES[i].name) != 0) continue;

        /* um módulo só por execução; fica guardado em g_modules (raiz do GC) */
        ObjStr *key = str_c(name->chars);
        char tag[64];
        snprintf(tag, sizeof tag, "<embutido>:%s", name->chars);
        key = str_c(tag);
        Value cached;
        if (table_get(&g_modules->t, OBJ_VAL(key), &cached)) return cached;
        Value m = OBJ_VAL(BUILTIN_MODULES[i].build());
        table_set(&g_modules->t, OBJ_VAL(key), m);
        return m;
    }
    return NONE_VAL;
}
