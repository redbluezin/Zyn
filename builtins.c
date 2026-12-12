/* =====================================================
 * Biblioteca padrão: funções, métodos, exceções, textos
 * ===================================================== */

#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>

ObjClass *EXC_Exception, *EXC_ZynError, *EXC_ValueError, *EXC_TypeError,
    *EXC_ZeroDivisionError, *EXC_IndexError, *EXC_KeyError, *EXC_NameError,
    *EXC_AttributeError, *EXC_IOError, *EXC_RecursionError,
    *EXC_OverflowError, *EXC_SyntaxError;

static Value g_type_natives[T_COUNT];

/* ---------------- ajudantes de argumentos ---------------- */

static void need(int argc, int min, int max, const char *name) {
    if (argc < min || (max >= 0 && argc > max)) {
        if (min == max) zyn_error(EXC_TypeError, "%s espera %d argumento(s), recebeu %d", name, min, argc);
        zyn_error(EXC_TypeError, "%s: número de argumentos inválido (%d)", name, argc);
    }
}

static bool kwarg(ObjDict *kw, const char *name, Value *out) {
    return kw && kw->t.count && table_get(&kw->t, OBJ_VAL(intern_c(name)), out);
}

static ObjStr *arg_str(Value v, const char *fn) {
    if (!IS_OBJ(v, O_STR)) zyn_error(EXC_TypeError, "%s espera texto, recebeu '%s'", fn, type_name(v));
    return AS_STR(v);
}

static int64_t arg_int(Value v, const char *fn) {
    if (v.k == V_INT) return v.as.i;
    if (v.k == V_BOOL) return v.as.b;
    zyn_error(EXC_TypeError, "%s espera inteiro, recebeu '%s'", fn, type_name(v));
}

static double arg_num(Value v, const char *fn) {
    if (v.k == V_INT) return (double)v.as.i;
    if (v.k == V_FLOAT) return v.as.f;
    if (v.k == V_BOOL) return v.as.b;
    zyn_error(EXC_TypeError, "%s espera número, recebeu '%s'", fn, type_name(v));
}

/* ---------------- texto de valores ---------------- */

const char *type_name(Value v) {
    switch (v.k) {
    case V_NONE: return "NoneType";
    case V_BOOL: return "bool";
    case V_INT: return "int";
    case V_FLOAT: return "float";
    case V_ALL: return "all";
    case V_OBJ:
        switch (v.as.o->kind) {
        case O_STR: return "str";
        case O_LIST: return "list";
        case O_DICT: return "dict";
        case O_FUNC: return "function";
        case O_NATIVE: return "builtin";
        case O_BOUND: return "método";
        case O_CLASS: return "classe";
        case O_INSTANCE: {
            ObjClass *c = AS_INST(v)->cls;
            return c->name ? c->name->chars : "objeto";
        }
        case O_BLOCK: return "bloco";
        case O_EVENT: return "evento";
        case O_MODULE: return "context";
        case O_FILE: return "arquivo";
        case O_RANGE: return "range";
        case O_SOCKET: return "socket";
        case O_SELECTION: return "seleção";
        case O_SUPER: return "super";
        default: return "objeto";
        }
    default: return "?";
    }
}

static void float_repr(double f, SB *sb) {
    char buf[64];
    if (isnan(f)) { sb_adds(sb, "nan"); return; }
    if (isinf(f)) { sb_adds(sb, f < 0 ? "-inf" : "inf"); return; }
    if (f == 0) { sb_adds(sb, signbit(f) ? "-0.0" : "0.0"); return; }

    /* menor número de dígitos que volta ao mesmo valor */
    int p;
    for (p = 1; p <= 17; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, f);
        if (strtod(buf, NULL) == f) break;
    }
    int x = (int)floor(log10(fabs(f)));
    char *e = strchr(buf, 'e');
    if (e) x = atoi(e + 1);          /* expoente exato */

    if (x >= -4 && x < 16) {         /* notação normal, como o Python */
        int decimals = p - 1 - x;
        if (decimals < 0) decimals = 0;
        snprintf(buf, sizeof buf, "%.*f", decimals, f);
        sb_adds(sb, buf);
        if (!strchr(buf, '.')) sb_adds(sb, ".0");
        return;
    }
    /* notação científica: 1e+16, 1.5e-07 */
    char mant[40];
    snprintf(mant, sizeof mant, "%.*e", p - 1, f);
    char *ee = strchr(mant, 'e');
    int ex = atoi(ee + 1);
    *ee = 0;
    snprintf(buf, sizeof buf, "%se%c%02d", mant, ex < 0 ? '-' : '+', abs(ex));
    sb_adds(sb, buf);
}

static void repr_into(Value v, SB *sb, int depth);

static void str_repr_into(ObjStr *s, SB *sb) {
    char q = (memchr(s->chars, '\'', s->len) && !memchr(s->chars, '"', s->len)) ? '"' : '\'';
    sb_addc(sb, q);
    for (uint32_t i = 0; i < s->len; i++) {
        unsigned char c = s->chars[i];
        if (c == (unsigned char)q || c == '\\') { sb_addc(sb, '\\'); sb_addc(sb, c); }
        else if (c == '\n') sb_adds(sb, "\\n");
        else if (c == '\t') sb_adds(sb, "\\t");
        else if (c == '\r') sb_adds(sb, "\\r");
        else if (c < 32 || c == 127) {
            char buf[8];
            snprintf(buf, sizeof buf, "\\x%02x", c);
            sb_adds(sb, buf);
        } else sb_addc(sb, c);
    }
    sb_addc(sb, q);
}

static void func_repr(ObjFunc *f, SB *sb) {
    sb_adds(sb, "<fn ");
    if (f->name) sb_adds(sb, f->name->chars);
    sb_addc(sb, '(');
    bool first = true;
    for (int i = 0; i < f->nparams; i++) {
        if (!first) sb_adds(sb, ", ");
        sb_adds(sb, f->pnames[i]->chars);
        first = false;
    }
    if (f->star) { if (!first) sb_adds(sb, ", "); sb_adds(sb, "*"); sb_adds(sb, f->star->chars); first = false; }
    if (f->dstar) { if (!first) sb_adds(sb, ", "); sb_adds(sb, "**"); sb_adds(sb, f->dstar->chars); }
    sb_adds(sb, ")>");
}

static void repr_into(Value v, SB *sb, int depth) {
    char buf[64];
    if (depth > 64) { sb_adds(sb, "..."); return; }
    switch (v.k) {
    case V_NONE: sb_adds(sb, "None"); return;
    case V_BOOL: sb_adds(sb, v.as.b ? "True" : "False"); return;
    case V_INT: snprintf(buf, sizeof buf, "%lld", (long long)v.as.i); sb_adds(sb, buf); return;
    case V_FLOAT: float_repr(v.as.f, sb); return;
    case V_ALL: sb_adds(sb, "all"); return;
    case V_MISSING: sb_adds(sb, "<vazio>"); return;
    }
    Obj *o = v.as.o;
    switch (o->kind) {
    case O_STR: str_repr_into((ObjStr *)o, sb); return;
    case O_LIST: {
        ObjList *l = (ObjList *)o;
        sb_addc(sb, '[');
        for (int64_t i = 0; i < l->len; i++) {
            if (i) sb_adds(sb, ", ");
            repr_into(l->items[i], sb, depth + 1);
        }
        sb_addc(sb, ']');
        return;
    }
    case O_DICT: {
        Table *t = &((ObjDict *)o)->t;
        sb_addc(sb, '{');
        bool first = true;
        for (int64_t i = 0; i < t->used; i++) {
            if (t->entries[i].deleted) continue;
            if (!first) sb_adds(sb, ", ");
            first = false;
            repr_into(t->entries[i].key, sb, depth + 1);
            sb_adds(sb, ": ");
            repr_into(t->entries[i].val, sb, depth + 1);
        }
        sb_addc(sb, '}');
        return;
    }
    case O_FUNC: func_repr((ObjFunc *)o, sb); return;
    case O_NATIVE: {
        ObjNative *n = (ObjNative *)o;
        snprintf(buf, sizeof buf, n->type_tag >= 0 ? "<class '%s'>" : "<builtin %s>", n->name);
        sb_adds(sb, buf);
        return;
    }
    case O_BOUND: {
        sb_adds(sb, "<método ");
        repr_into(((ObjBound *)o)->fn, sb, depth + 1);
        sb_addc(sb, '>');
        return;
    }
    case O_CLASS: {
        ObjClass *c = (ObjClass *)o;
        sb_adds(sb, "<classe");
        if (c->name) { sb_addc(sb, ' '); sb_adds(sb, c->name->chars); }
        sb_addc(sb, '>');
        return;
    }
    case O_INSTANCE: {
        ObjInstance *inst = (ObjInstance *)o;
        Value m;
        if (find_member(inst, intern_c("__repr__"), &m) || find_member(inst, intern_c("__str__"), &m)) {
            Value r = call_value(m, 0, NULL, NULL);
            ObjStr *s = IS_OBJ(r, O_STR) ? AS_STR(r) : to_repr(r);
            sb_add(sb, s->chars, s->len);
            return;
        }
        Value msg;
        if (is_instance(v, OBJ_VAL(EXC_Exception)) &&
            table_get(&inst->attrs->t, OBJ_VAL(intern_c("message")), &msg)) {
            sb_adds(sb, type_name(v));
            sb_addc(sb, '(');
            repr_into(msg, sb, depth + 1);
            sb_addc(sb, ')');
            return;
        }
        sb_addc(sb, '<');
        sb_adds(sb, type_name(v));
        sb_addc(sb, '>');
        return;
    }
    case O_MODULE:
        sb_adds(sb, "<context ");
        sb_adds(sb, ((ObjModule *)o)->name->chars);
        sb_addc(sb, '>');
        return;
    case O_RANGE: {
        ObjRange *r = (ObjRange *)o;
        if (r->step == 1) snprintf(buf, sizeof buf, "range(%lld, %lld)", (long long)r->start, (long long)r->stop);
        else snprintf(buf, sizeof buf, "range(%lld, %lld, %lld)", (long long)r->start,
                      (long long)r->stop, (long long)r->step);
        sb_adds(sb, buf);
        return;
    }
    case O_FILE:
        sb_adds(sb, "<arquivo ");
        sb_adds(sb, ((ObjFile *)o)->path->chars);
        sb_addc(sb, '>');
        return;
    default:
        sb_addc(sb, '<');
        sb_adds(sb, type_name(v));
        sb_addc(sb, '>');
    }
}

ObjStr *to_repr(Value v) {
    SB sb;
    sb_init(&sb);
    repr_into(v, &sb, 0);
    return sb_finish(&sb);
}

ObjStr *to_str(Value v) {
    if (IS_OBJ(v, O_STR)) return AS_STR(v);
    if (IS_OBJ(v, O_INSTANCE)) {
        Value m;
        if (find_member(AS_INST(v), intern_c("__str__"), &m)) {
            Value r = call_value(m, 0, NULL, NULL);
            return IS_OBJ(r, O_STR) ? AS_STR(r) : to_str(r);
        }
        Value msg;
        if (is_instance(v, OBJ_VAL(EXC_Exception)) &&
            table_get(&AS_INST(v)->attrs->t, OBJ_VAL(intern_c("message")), &msg))
            return to_str(msg);
    }
    return to_repr(v);
}

/* ---------------- formatação: f"{x | .2f}" ---------------- */

static int64_t cp_len(const char *s, size_t n) {
    int64_t c = 0;
    for (size_t i = 0; i < n; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
    return c;
}

static void group_thousands(char *num, SB *out) {
    char *dot = strpbrk(num, ".eE");
    size_t intlen = dot ? (size_t)(dot - num) : strlen(num);
    size_t start = (num[0] == '-' || num[0] == '+') ? 1 : 0;
    sb_add(out, num, start);
    size_t digits = intlen - start;
    for (size_t i = 0; i < digits; i++) {
        sb_addc(out, num[start + i]);
        size_t left = digits - i - 1;
        if (left && left % 3 == 0) sb_addc(out, ',');
    }
    sb_adds(out, num + intlen);
}

ObjStr *format_spec(Value v, ObjStr *spec) {
    const char *s = spec->chars;
    char fill = ' ', align = 0, sign = 0, type = 0;
    bool comma = false;
    int width = -1, prec = -1;

    if (s[0] && (s[1] == '<' || s[1] == '>' || s[1] == '^')) { fill = s[0]; align = s[1]; s += 2; }
    else if (s[0] == '<' || s[0] == '>' || s[0] == '^') { align = s[0]; s++; }
    if (*s == '+' || *s == '-' || *s == ' ') sign = *s++;
    if (*s == '0' && isdigit((unsigned char)s[1])) { fill = '0'; if (!align) align = '='; s++; }
    if (isdigit((unsigned char)*s)) { width = (int)strtol(s, (char **)&s, 10); }
    if (*s == ',') { comma = true; s++; }
    if (*s == '.') { s++; prec = (int)strtol(s, (char **)&s, 10); }
    if (*s) type = *s++;
    if (*s) zyn_error(EXC_ValueError, "formato inválido: '%s'", spec->chars);

    char buf[512];
    SB body;
    sb_init(&body);
    bool numeric = v.k == V_INT || v.k == V_FLOAT || v.k == V_BOOL;

    if (type == 'f' || type == 'e' || type == 'g' || type == '%' || (numeric && !type && prec >= 0)) {
        double x = arg_num(v, "formato");
        if (type == '%') x *= 100;
        char t = type == '%' ? 'f' : type ? type : 'g';
        if (prec < 0) prec = 6;
        char fmt[16];
        snprintf(fmt, sizeof fmt, "%%%s.%d%c", sign == '+' ? "+" : sign == ' ' ? " " : "", prec, t);
        snprintf(buf, sizeof buf, fmt, x);
        if (comma) group_thousands(buf, &body); else sb_adds(&body, buf);
        if (type == '%') sb_addc(&body, '%');
    } else if (type == 'd' || type == 'x' || type == 'X' || type == 'b' || type == 'o' || (numeric && v.k != V_FLOAT && !type)) {
        int64_t x = v.k == V_FLOAT ? (int64_t)v.as.f : arg_int(v, "formato");
        if (type == 'b') {
            char tmp[80];
            int n = 0;
            uint64_t u = x < 0 ? -(uint64_t)x : (uint64_t)x;
            do { tmp[n++] = '0' + (u & 1); u >>= 1; } while (u);
            if (x < 0) sb_addc(&body, '-');
            while (n) sb_addc(&body, tmp[--n]);
        } else {
            const char *f = type == 'x' ? "%llx" : type == 'X' ? "%llX" : type == 'o' ? "%llo"
                          : sign == '+' ? "%+lld" : "%lld";
            snprintf(buf, sizeof buf, f, (long long)x);
            if (comma) group_thousands(buf, &body); else sb_adds(&body, buf);
        }
    } else if (v.k == V_FLOAT && !type) {
        ObjStr *r = to_str(v);
        sb_add(&body, r->chars, r->len);
    } else {
        ObjStr *r = to_str(v);
        size_t n = r->len;
        if (prec >= 0) {
            int64_t c = 0;
            size_t i = 0;
            for (; i < r->len; i++) {
                if (((unsigned char)r->chars[i] & 0xC0) != 0x80) { if (c == prec) break; c++; }
            }
            n = i;
        }
        sb_add(&body, r->chars, n);
    }

    if (!body.data) sb_adds(&body, "");
    int64_t len = cp_len(body.data, body.len);
    if (width < 0 || len >= width) return sb_finish(&body);

    if (!align) align = numeric ? '>' : '<';
    int64_t pad = width - len, left = 0, right = 0;
    if (align == '<') right = pad;
    else if (align == '>' || align == '=') left = pad;
    else { left = pad / 2; right = pad - left; }

    SB out;
    sb_init(&out);
    if (align == '=' && (body.data[0] == '-' || body.data[0] == '+')) {
        sb_addc(&out, body.data[0]);
        for (int64_t i = 0; i < left; i++) sb_addc(&out, fill);
        sb_adds(&out, body.data + 1);
    } else {
        for (int64_t i = 0; i < left; i++) sb_addc(&out, fill);
        sb_add(&out, body.data, body.len);
        for (int64_t i = 0; i < right; i++) sb_addc(&out, fill);
    }
    free(body.data);
    return sb_finish(&out);
}

/* ---------------- mensagens de erro ---------------- */

void exc_message(Value exc, char *buf, size_t size) {
    if (IS_OBJ(exc, O_INSTANCE) && is_instance(exc, OBJ_VAL(EXC_Exception))) {
        ObjStr *m = to_str(exc);
        if (m->len) snprintf(buf, size, "%s: %s", type_name(exc), m->chars);
        else snprintf(buf, size, "%s", type_name(exc));
        return;
    }
    ObjStr *r = to_str(exc);
    snprintf(buf, size, "Erro lançado: %s", r->chars);
}

void print_trace(Value exc) {
    fflush(stdout);
    g_try = NULL;   /* erros dentro de __str__ aqui não voltam para cá */
    if (g_trace_len) {
        fprintf(stderr, "Rastro (chamada mais recente por último):\n");
        for (int i = 0; i < g_trace_len; i++)
            fprintf(stderr, "  %s, linha %d\n", g_trace[i].file, g_trace[i].line);
    }
    char buf[2048];
    exc_message(exc, buf, sizeof buf);
    fprintf(stderr, "%s\n", buf);
}

/* ---------------- exceções ---------------- */

static Value exc_init(int argc, Value *argv, ObjDict *kw) {
    (void)kw;
    ObjInstance *self = AS_INST(argv[0]);
    ObjList *args = list_new(argc);
    for (int i = 1; i < argc; i++) list_push(args, argv[i]);
    Value msg = argc > 1 ? OBJ_VAL(to_str(argv[1])) : OBJ_VAL(str_c(""));
    table_set(&self->attrs->t, OBJ_VAL(intern_c("message")), msg);
    table_set(&self->attrs->t, OBJ_VAL(intern_c("args")), OBJ_VAL(args));
    return NONE_VAL;
}

static ObjClass *exc_class(const char *name, ObjClass *base) {
    ObjClass *c = class_new(intern_c(name), env_new(g_builtins));
    if (base)
        for (int64_t i = 0; i < base->mro->len; i++) list_push(c->mro, base->mro->items[i]);
    env_set(g_builtins, intern_c(name), OBJ_VAL(c));
    return c;
}

/* ---------------- ordenação estável ---------------- */

static bool less(Value a, Value b) { return truthy(binary_op(OP_LT, a, b)); }

static void sort_values(ObjList *l, Value key, bool reverse) {
    int64_t n = l->len;
    if (n < 2) return;
    ObjList *keys = list_new(n);
    for (int64_t i = 0; i < n; i++)
        list_push(keys, key.k == V_NONE ? l->items[i] : call_value(key, 1, &l->items[i], NULL));

    int64_t *idx = malloc(sizeof(int64_t) * n), *tmp = malloc(sizeof(int64_t) * n);
    for (int64_t i = 0; i < n; i++) idx[i] = i;

    for (int64_t w = 1; w < n; w *= 2) {
        for (int64_t lo = 0; lo < n; lo += 2 * w) {
            int64_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int64_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                Value a = keys->items[idx[i]], b = keys->items[idx[j]];
                bool take_right = reverse ? less(a, b) : less(b, a);
                tmp[k++] = take_right ? idx[j++] : idx[i++];
            }
            while (i < mid) tmp[k++] = idx[i++];
            while (j < hi) tmp[k++] = idx[j++];
        }
        memcpy(idx, tmp, sizeof(int64_t) * n);
    }

    ObjList *copy = list_new(n);
    for (int64_t i = 0; i < n; i++) list_push(copy, l->items[i]);
    for (int64_t i = 0; i < n; i++) l->items[i] = copy->items[idx[i]];
    free(idx);
    free(tmp);
}

/* ---------------- funções embutidas ---------------- */

#define NATIVE(name) static Value name(int argc, Value *argv, ObjDict *kw)

NATIVE(b_print) {
    Value sepv, endv;
    const char *sep = " ", *end = "\n";
    if (kwarg(kw, "sep", &sepv)) sep = arg_str(sepv, "print")->chars;
    if (kwarg(kw, "end", &endv)) end = arg_str(endv, "print")->chars;
    for (int i = 0; i < argc; i++) {
        if (i) fputs(sep, stdout);
        ObjStr *s = to_str(argv[i]);
        fwrite(s->chars, 1, s->len, stdout);
    }
    fputs(end, stdout);
    return NONE_VAL;
}

NATIVE(b_len) { (void)kw; need(argc, 1, 1, "len"); return INT_VAL(value_len(argv[0])); }

static ObjRange *make_range(int64_t a, int64_t b, int64_t c) {
    ObjRange *r = gc_alloc(sizeof(ObjRange), O_RANGE);
    r->start = a; r->stop = b; r->step = c;
    return r;
}

NATIVE(b_range) {
    (void)kw;
    need(argc, 1, 3, "range");
    int64_t a = 0, b, c = 1;
    if (argc == 1) b = arg_int(argv[0], "range");
    else {
        a = arg_int(argv[0], "range");
        b = arg_int(argv[1], "range");
        if (argc == 3) c = arg_int(argv[2], "range");
    }
    if (c == 0) zyn_error(EXC_ValueError, "range: passo não pode ser zero");
    return OBJ_VAL(make_range(a, b, c));
}

NATIVE(b_slice) {
    (void)kw;
    need(argc, 1, 3, "slice");
    int64_t v[3] = {INT64_MIN, INT64_MIN, 1};
    if (argc == 1) v[1] = argv[0].k == V_NONE ? INT64_MIN : arg_int(argv[0], "slice");
    else
        for (int i = 0; i < argc; i++)
            if (argv[i].k != V_NONE) v[i] = arg_int(argv[i], "slice");
    return OBJ_VAL(make_range(v[0], v[1], v[2]));
}

NATIVE(b_str) { (void)kw; need(argc, 0, 1, "str"); return argc ? OBJ_VAL(to_str(argv[0])) : OBJ_VAL(str_c("")); }
NATIVE(b_repr) { (void)kw; need(argc, 1, 1, "repr"); return OBJ_VAL(to_repr(argv[0])); }
NATIVE(b_bool) { (void)kw; need(argc, 0, 1, "bool"); return BOOL_VAL(argc && truthy(argv[0])); }

NATIVE(b_int) {
    (void)kw;
    need(argc, 0, 2, "int");
    if (!argc) return INT_VAL(0);
    Value v = argv[0];
    if (v.k == V_INT) return v;
    if (v.k == V_BOOL) return INT_VAL(v.as.b);
    if (v.k == V_FLOAT) {
        if (isnan(v.as.f) || isinf(v.as.f) || fabs(v.as.f) > 9.2e18)
            zyn_error(EXC_OverflowError, "não dá para converter %g em inteiro", v.as.f);
        return INT_VAL((int64_t)v.as.f);
    }
    if (IS_OBJ(v, O_STR)) {
        int base = argc > 1 ? (int)arg_int(argv[1], "int") : 10;
        const char *s = AS_STR(v)->chars;
        while (isspace((unsigned char)*s)) s++;
        char *end;
        errno = 0;
        long long x = strtoll(s, &end, base);
        while (isspace((unsigned char)*end)) end++;
        if (end == s || *end || errno)
            zyn_error(EXC_ValueError, "texto inválido para int: '%s'", AS_STR(v)->chars);
        return INT_VAL(x);
    }
    zyn_error(EXC_TypeError, "int não converte '%s'", type_name(v));
}

NATIVE(b_float) {
    (void)kw;
    need(argc, 0, 1, "float");
    if (!argc) return FLOAT_VAL(0);
    Value v = argv[0];
    if (IS_OBJ(v, O_STR)) {
        const char *s = AS_STR(v)->chars;
        char *end;
        double d = strtod(s, &end);
        while (isspace((unsigned char)*end)) end++;
        if (end == s || *end) zyn_error(EXC_ValueError, "texto inválido para float: '%s'", s);
        return FLOAT_VAL(d);
    }
    return FLOAT_VAL(arg_num(v, "float"));
}

NATIVE(b_list) {
    (void)kw;
    need(argc, 0, 1, "list");
    ObjList *out = list_new(0);
    if (argc) {
        ObjList *src = to_list(argv[0]);
        for (int64_t i = 0; i < src->len; i++) list_push(out, src->items[i]);
    }
    return OBJ_VAL(out);
}

NATIVE(b_dict) {
    need(argc, 0, 1, "dict");
    ObjDict *d = dict_new();
    if (argc) {
        if (IS_OBJ(argv[0], O_DICT)) {
            Table *t = &AS_DICT(argv[0])->t;
            for (int64_t i = 0; i < t->used; i++)
                if (!t->entries[i].deleted) table_set(&d->t, t->entries[i].key, t->entries[i].val);
        } else {
            ObjList *pairs = to_list(argv[0]);
            for (int64_t i = 0; i < pairs->len; i++) {
                ObjList *p = to_list(pairs->items[i]);
                if (p->len != 2) zyn_error(EXC_ValueError, "dict espera pares [chave, valor]");
                table_set(&d->t, p->items[0], p->items[1]);
            }
        }
    }
    if (kw)
        for (int64_t i = 0; i < kw->t.used; i++)
            if (!kw->t.entries[i].deleted) table_set(&d->t, kw->t.entries[i].key, kw->t.entries[i].val);
    return OBJ_VAL(d);
}

static int tag_of(Value v) {
    switch (v.k) {
    case V_NONE: return T_NONE;
    case V_BOOL: return T_BOOL;
    case V_INT: return T_INT;
    case V_FLOAT: return T_FLOAT;
    case V_OBJ:
        switch (v.as.o->kind) {
        case O_STR: return T_STR;
        case O_LIST: return T_LIST;
        case O_DICT: return T_DICT;
        case O_RANGE: return T_RANGE;
        case O_FILE: return T_FILE;
        case O_FUNC: case O_NATIVE: case O_BOUND: return T_FUNC;
        default: return -1;
        }
    default: return -1;
    }
}

NATIVE(b_type) {
    (void)kw;
    need(argc, 1, 1, "type");
    if (IS_OBJ(argv[0], O_INSTANCE)) return OBJ_VAL(AS_INST(argv[0])->cls);
    int t = tag_of(argv[0]);
    if (t >= 0) return g_type_natives[t];
    return OBJ_VAL(str_c(type_name(argv[0])));
}

NATIVE(b_not_callable) {
    (void)argc; (void)argv; (void)kw;
    zyn_error(EXC_TypeError, "este tipo não pode ser chamado");
}

NATIVE(b_abs) {
    (void)kw;
    need(argc, 1, 1, "abs");
    Value v = argv[0];
    if (v.k == V_INT) {
        if (v.as.i == INT64_MIN) zyn_error(EXC_OverflowError, "inteiro grande demais");
        return INT_VAL(v.as.i < 0 ? -v.as.i : v.as.i);
    }
    return FLOAT_VAL(fabs(arg_num(v, "abs")));
}

static Value min_max(int argc, Value *argv, ObjDict *kw, int op, const char *name) {
    if (argc == 0) zyn_error(EXC_TypeError, "%s precisa de argumentos", name);
    ObjList *items;
    if (argc == 1) items = to_list(argv[0]);
    else {
        items = list_new(argc);
        for (int i = 0; i < argc; i++) list_push(items, argv[i]);
    }
    if (!items->len) {
        Value d;
        if (kwarg(kw, "default", &d)) return d;
        zyn_error(EXC_ValueError, "%s de sequência vazia", name);
    }
    Value key = NONE_VAL;
    kwarg(kw, "key", &key);
    Value best = items->items[0];
    Value bestk = key.k == V_NONE ? best : call_value(key, 1, &best, NULL);
    for (int64_t i = 1; i < items->len; i++) {
        Value v = items->items[i];
        Value k = key.k == V_NONE ? v : call_value(key, 1, &v, NULL);
        if (truthy(binary_op(op, k, bestk))) { best = v; bestk = k; }
    }
    return best;
}

NATIVE(b_min) { return min_max(argc, argv, kw, OP_LT, "min"); }
NATIVE(b_max) { return min_max(argc, argv, kw, OP_GT, "max"); }

NATIVE(b_sum) {
    need(argc, 1, 2, "sum");
    Value total = argc > 1 ? argv[1] : INT_VAL(0);
    Value s;
    if (kwarg(kw, "start", &s)) total = s;
    ObjList *items = to_list(argv[0]);
    for (int64_t i = 0; i < items->len; i++) total = binary_op(OP_ADD, total, items->items[i]);
    return total;
}

NATIVE(b_sorted) {
    need(argc, 1, 3, "sorted");
    ObjList *src = to_list(argv[0]);
    ObjList *out = list_new(src->len);
    for (int64_t i = 0; i < src->len; i++) list_push(out, src->items[i]);
    Value key = NONE_VAL, rev = BOOL_VAL(false);
    if (argc > 1) rev = argv[1];
    if (argc > 2) key = argv[2];
    kwarg(kw, "key", &key);
    kwarg(kw, "reverse", &rev);
    sort_values(out, key, truthy(rev));
    return OBJ_VAL(out);
}

NATIVE(b_reversed) {
    (void)kw;
    need(argc, 1, 1, "reversed");
    ObjList *src = to_list(argv[0]);
    ObjList *out = list_new(src->len);
    for (int64_t i = src->len - 1; i >= 0; i--) list_push(out, src->items[i]);
    return OBJ_VAL(out);
}

NATIVE(b_enumerate) {
    need(argc, 1, 2, "enumerate");
    int64_t start = argc > 1 ? arg_int(argv[1], "enumerate") : 0;
    Value s;
    if (kwarg(kw, "start", &s)) start = arg_int(s, "enumerate");
    ObjList *src = to_list(argv[0]);
    ObjList *out = list_new(src->len);
    for (int64_t i = 0; i < src->len; i++) {
        ObjList *pair = list_new(2);
        list_push(pair, INT_VAL(start + i));
        list_push(pair, src->items[i]);
        list_push(out, OBJ_VAL(pair));
    }
    return OBJ_VAL(out);
}

NATIVE(b_zip) {
    (void)kw;
    ObjList *lists = list_new(argc);
    int64_t n = argc ? INT64_MAX : 0;
    for (int i = 0; i < argc; i++) {
        ObjList *l = to_list(argv[i]);
        list_push(lists, OBJ_VAL(l));
        if (l->len < n) n = l->len;
    }
    ObjList *out = list_new(n);
    for (int64_t i = 0; i < n; i++) {
        ObjList *row = list_new(argc);
        for (int j = 0; j < argc; j++) list_push(row, AS_LIST(lists->items[j])->items[i]);
        list_push(out, OBJ_VAL(row));
    }
    return OBJ_VAL(out);
}

NATIVE(b_map) {
    (void)kw;
    if (argc < 2) zyn_error(EXC_TypeError, "map espera uma função e um iterável");
    if (argc == 2) {
        ObjList *src = to_list(argv[1]);
        ObjList *out = list_new(src->len);
        for (int64_t i = 0; i < src->len; i++) list_push(out, call_value(argv[0], 1, &src->items[i], NULL));
        return OBJ_VAL(out);
    }
    ObjList *rows = AS_LIST(b_zip(argc - 1, argv + 1, NULL));
    ObjList *out = list_new(rows->len);
    for (int64_t i = 0; i < rows->len; i++) {
        ObjList *r = AS_LIST(rows->items[i]);
        list_push(out, call_value(argv[0], (int)r->len, r->items, NULL));
    }
    return OBJ_VAL(out);
}

NATIVE(b_filter) {
    (void)kw;
    need(argc, 2, 2, "filter");
    ObjList *src = to_list(argv[1]);
    ObjList *out = list_new(0);
    for (int64_t i = 0; i < src->len; i++) {
        Value v = src->items[i];
        bool keep = argv[0].k == V_NONE ? truthy(v) : truthy(call_value(argv[0], 1, &v, NULL));
        if (keep) list_push(out, v);
    }
    return OBJ_VAL(out);
}

NATIVE(b_any) {
    (void)kw;
    need(argc, 1, 1, "any");
    ObjList *l = to_list(argv[0]);
    for (int64_t i = 0; i < l->len; i++) if (truthy(l->items[i])) return BOOL_VAL(true);
    return BOOL_VAL(false);
}

NATIVE(b_every) {
    (void)kw;
    need(argc, 1, 1, "every");
    ObjList *l = to_list(argv[0]);
    for (int64_t i = 0; i < l->len; i++) if (!truthy(l->items[i])) return BOOL_VAL(false);
    return BOOL_VAL(true);
}

NATIVE(b_round) {
    (void)kw;
    need(argc, 1, 2, "round");
    if (argc == 1 || argv[1].k == V_NONE) {
        if (argv[0].k == V_INT) return argv[0];
        double r = nearbyint(arg_num(argv[0], "round"));
        return INT_VAL((int64_t)r);
    }
    int64_t n = arg_int(argv[1], "round");
    if (argv[0].k == V_INT && n >= 0) return argv[0];
    double p = pow(10.0, (double)n);
    return FLOAT_VAL(nearbyint(arg_num(argv[0], "round") * p) / p);
}

NATIVE(b_input) {
    (void)kw;
    need(argc, 0, 1, "input");
    if (argc) { ObjStr *p = to_str(argv[0]); fwrite(p->chars, 1, p->len, stdout); }
    fflush(stdout);
    SB sb;
    sb_init(&sb);
    int c;
    while ((c = fgetc(stdin)) != EOF && c != '\n') sb_addc(&sb, (char)c);
    if (c == EOF && !sb.len) zyn_error(EXC_IOError, "fim da entrada (EOF)");
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(b_isinstance) {
    (void)kw;
    need(argc, 2, 2, "isinstance");
    return BOOL_VAL(is_instance(argv[0], argv[1]));
}

NATIVE(b_callable) {
    (void)kw;
    need(argc, 1, 1, "callable");
    Value v = argv[0];
    if (v.k != V_OBJ) return BOOL_VAL(false);
    switch (v.as.o->kind) {
    case O_FUNC: case O_NATIVE: case O_BOUND: case O_CLASS: case O_EVENT: return BOOL_VAL(true);
    case O_INSTANCE: {
        Value m;
        return BOOL_VAL(find_member(AS_INST(v), intern_c("__Call__"), &m));
    }
    default: return BOOL_VAL(false);
    }
}

/* tenta ler um atributo; devolve false se não existir */
static bool try_get_attr(Value obj, ObjStr *name, Value *out) {
    TryFrame tf;
    tf.prev = g_try;
    tf.depth = g_depth;
    tf.envs = g_stack_envs;
    g_try = &tf;
    if (setjmp(tf.buf) == 0) {
        *out = get_attr(obj, name);
        g_try = tf.prev;
        return true;
    }
    g_try = tf.prev;
    g_depth = tf.depth;
    g_stack_envs = tf.envs;
    if (is_instance(g_exc, OBJ_VAL(EXC_AttributeError))) return false;
    zyn_throw(g_exc);
}

NATIVE(b_hasattr) {
    (void)kw;
    need(argc, 2, 2, "hasattr");
    ObjStr *n = arg_str(argv[1], "hasattr");
    Value v;
    return BOOL_VAL(try_get_attr(argv[0], intern(n->chars, n->len), &v));
}

NATIVE(b_getattr) {
    (void)kw;
    need(argc, 2, 3, "getattr");
    ObjStr *n = arg_str(argv[1], "getattr");
    ObjStr *name = intern(n->chars, n->len);
    if (argc == 2) return get_attr(argv[0], name);
    Value v;
    return try_get_attr(argv[0], name, &v) ? v : argv[2];
}

NATIVE(b_setattr) {
    (void)kw;
    need(argc, 3, 3, "setattr");
    ObjStr *n = arg_str(argv[1], "setattr");
    set_attr(argv[0], intern(n->chars, n->len), argv[2]);
    return NONE_VAL;
}

NATIVE(b_super) {
    (void)kw;
    need(argc, 2, 2, "super");
    if (!IS_OBJ(argv[0], O_CLASS) || !IS_OBJ(argv[1], O_INSTANCE))
        zyn_error(EXC_TypeError, "super espera a classe e o objeto: super:{Classe, self}");
    ObjSuper *s = gc_alloc(sizeof(ObjSuper), O_SUPER);
    s->cls = AS_CLASS(argv[0]);
    s->inst = AS_INST(argv[1]);
    return OBJ_VAL(s);
}

NATIVE(b_chr) {
    (void)kw;
    need(argc, 1, 1, "chr");
    int64_t cp = arg_int(argv[0], "chr");
    if (cp < 0 || cp > 0x10FFFF) zyn_error(EXC_ValueError, "chr fora do intervalo");
    char out[4];
    int n;
    if (cp < 0x80) { out[0] = cp; n = 1; }
    else if (cp < 0x800) { out[0] = 0xC0 | (cp >> 6); out[1] = 0x80 | (cp & 0x3F); n = 2; }
    else if (cp < 0x10000) { out[0] = 0xE0 | (cp >> 12); out[1] = 0x80 | ((cp >> 6) & 0x3F); out[2] = 0x80 | (cp & 0x3F); n = 3; }
    else { out[0] = 0xF0 | (cp >> 18); out[1] = 0x80 | ((cp >> 12) & 0x3F); out[2] = 0x80 | ((cp >> 6) & 0x3F); out[3] = 0x80 | (cp & 0x3F); n = 4; }
    return OBJ_VAL(str_new(out, n));
}

NATIVE(b_ord) {
    (void)kw;
    need(argc, 1, 1, "ord");
    ObjStr *s = arg_str(argv[0], "ord");
    if (cp_len(s->chars, s->len) != 1) zyn_error(EXC_TypeError, "ord espera um único caractere");
    const unsigned char *u = (const unsigned char *)s->chars;
    int64_t cp;
    if (u[0] < 0x80) cp = u[0];
    else if (u[0] < 0xE0) cp = ((u[0] & 0x1F) << 6) | (u[1] & 0x3F);
    else if (u[0] < 0xF0) cp = ((u[0] & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    else cp = ((u[0] & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    return INT_VAL(cp);
}

NATIVE(b_hex) {
    (void)kw;
    need(argc, 1, 1, "hex");
    int64_t x = arg_int(argv[0], "hex");
    char buf[40];
    if (x < 0) snprintf(buf, sizeof buf, "-0x%llx", (unsigned long long)(-(x + 1)) + 1);
    else snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)x);
    return OBJ_VAL(str_c(buf));
}

NATIVE(b_bin) {
    (void)kw;
    need(argc, 1, 1, "bin");
    return OBJ_VAL(format_spec(INT_VAL(arg_int(argv[0], "bin")), intern_c("b")));
}

NATIVE(b_divmod) {
    (void)kw;
    need(argc, 2, 2, "divmod");
    ObjList *l = list_new(2);
    list_push(l, binary_op(OP_FDIV, argv[0], argv[1]));
    list_push(l, binary_op(OP_MOD, argv[0], argv[1]));
    return OBJ_VAL(l);
}

NATIVE(b_pow) {
    (void)kw;
    need(argc, 2, 3, "pow");
    if (argc == 2) return binary_op(OP_POW, argv[0], argv[1]);
    int64_t b = arg_int(argv[0], "pow"), e = arg_int(argv[1], "pow"), m = arg_int(argv[2], "pow");
    if (m == 0) zyn_error(EXC_ValueError, "pow: módulo zero");
    if (e < 0) zyn_error(EXC_ValueError, "pow: expoente negativo com módulo");
    __int128 r = 1, base = ((b % m) + m) % m;
    while (e) { if (e & 1) r = (r * base) % m; base = (base * base) % m; e >>= 1; }
    return INT_VAL((int64_t)r);
}

NATIVE(b_hash) { (void)kw; need(argc, 1, 1, "hash"); return INT_VAL(value_hash(argv[0])); }
NATIVE(b_id) { (void)kw; need(argc, 1, 1, "id"); return INT_VAL(argv[0].k == V_OBJ ? (int64_t)(intptr_t)argv[0].as.o : (int64_t)value_hash(argv[0])); }

NATIVE(b_time) {
    (void)argc; (void)argv; (void)kw;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return FLOAT_VAL(ts.tv_sec + ts.tv_nsec / 1e9);
}

NATIVE(b_random) { (void)argc; (void)argv; (void)kw; return FLOAT_VAL((double)rand() / ((double)RAND_MAX + 1.0)); }

NATIVE(b_randint) {
    (void)kw;
    need(argc, 2, 2, "randint");
    int64_t a = arg_int(argv[0], "randint"), b = arg_int(argv[1], "randint");
    if (b < a) zyn_error(EXC_ValueError, "randint: intervalo vazio");
    return INT_VAL(a + (int64_t)(((double)rand() / ((double)RAND_MAX + 1.0)) * (double)(b - a + 1)));
}

NATIVE(b_exit) {
    (void)kw;
    fflush(stdout);
    exit(argc ? (int)arg_int(argv[0], "exit") : 0);
}

NATIVE(b_open) {
    need(argc, 1, 2, "open");
    ObjStr *path = arg_str(argv[0], "open");
    const char *mode = "r";
    Value m;
    if (argc > 1) mode = arg_str(argv[1], "open")->chars;
    if (kwarg(kw, "mode", &m)) mode = arg_str(m, "open")->chars;
    FILE *fp = fopen(path->chars, mode);
    if (!fp) zyn_error(EXC_IOError, "não consegui abrir '%s': %s", path->chars, strerror(errno));
    ObjFile *f = gc_alloc(sizeof(ObjFile), O_FILE);
    f->fp = fp;
    f->path = path;
    return OBJ_VAL(f);
}

/* ---------------- matemática ---------------- */

#define MATH1(cname, fn) NATIVE(cname) { (void)kw; need(argc, 1, 1, #fn); return FLOAT_VAL(fn(arg_num(argv[0], #fn))); }
MATH1(m_sqrt, sqrt) MATH1(m_sin, sin) MATH1(m_cos, cos) MATH1(m_tan, tan)
MATH1(m_asin, asin) MATH1(m_acos, acos) MATH1(m_atan, atan) MATH1(m_exp, exp)
MATH1(m_log2, log2) MATH1(m_log10, log10) MATH1(m_fabs, fabs)

NATIVE(m_floor) { (void)kw; need(argc, 1, 1, "floor"); return INT_VAL((int64_t)floor(arg_num(argv[0], "floor"))); }
NATIVE(m_ceil) { (void)kw; need(argc, 1, 1, "ceil"); return INT_VAL((int64_t)ceil(arg_num(argv[0], "ceil"))); }
NATIVE(m_trunc) { (void)kw; need(argc, 1, 1, "trunc"); return INT_VAL((int64_t)trunc(arg_num(argv[0], "trunc"))); }
NATIVE(m_atan2) { (void)kw; need(argc, 2, 2, "atan2"); return FLOAT_VAL(atan2(arg_num(argv[0], "atan2"), arg_num(argv[1], "atan2"))); }
NATIVE(m_hypot) { (void)kw; need(argc, 2, 2, "hypot"); return FLOAT_VAL(hypot(arg_num(argv[0], "hypot"), arg_num(argv[1], "hypot"))); }
NATIVE(m_degrees) { (void)kw; need(argc, 1, 1, "degrees"); return FLOAT_VAL(arg_num(argv[0], "degrees") * 180.0 / M_PI); }
NATIVE(m_radians) { (void)kw; need(argc, 1, 1, "radians"); return FLOAT_VAL(arg_num(argv[0], "radians") * M_PI / 180.0); }
NATIVE(m_isnan) { (void)kw; need(argc, 1, 1, "isnan"); return BOOL_VAL(isnan(arg_num(argv[0], "isnan"))); }
NATIVE(m_isinf) { (void)kw; need(argc, 1, 1, "isinf"); return BOOL_VAL(isinf(arg_num(argv[0], "isinf"))); }

NATIVE(m_pow) {
    (void)kw;
    need(argc, 2, 2, "pow");
    return FLOAT_VAL(pow(arg_num(argv[0], "pow"), arg_num(argv[1], "pow")));
}

NATIVE(m_log) {
    (void)kw;
    need(argc, 1, 2, "log");
    double x = arg_num(argv[0], "log");
    if (x <= 0) zyn_error(EXC_ValueError, "log de número não positivo");
    if (argc == 2) return FLOAT_VAL(log(x) / log(arg_num(argv[1], "log")));
    return FLOAT_VAL(log(x));
}

NATIVE(m_gcd) {
    (void)kw;
    need(argc, 2, 2, "gcd");
    int64_t a = llabs(arg_int(argv[0], "gcd")), b = llabs(arg_int(argv[1], "gcd"));
    while (b) { int64_t t = a % b; a = b; b = t; }
    return INT_VAL(a);
}

NATIVE(m_factorial) {
    (void)kw;
    need(argc, 1, 1, "factorial");
    int64_t n = arg_int(argv[0], "factorial"), r = 1;
    if (n < 0) zyn_error(EXC_ValueError, "fatorial de negativo");
    for (int64_t i = 2; i <= n; i++)
        if (__builtin_mul_overflow(r, i, &r)) zyn_error(EXC_OverflowError, "fatorial grande demais");
    return INT_VAL(r);
}

/* ---------------- métodos de texto ---------------- */

#define SELF_STR AS_STR(argv[0])

static ObjStr *case_map(ObjStr *s, bool upper) {
    ObjStr *o = str_new(s->chars, s->len);
    unsigned char *c = (unsigned char *)o->chars;
    for (uint32_t i = 0; i < o->len; i++) {
        if (c[i] < 0x80) c[i] = upper ? toupper(c[i]) : tolower(c[i]);
        else if (c[i] == 0xC3 && i + 1 < o->len) {   /* acentos latinos: à-þ / À-Þ */
            unsigned char d = c[i + 1];
            if (upper && d >= 0xA0 && d <= 0xBE && d != 0xB7) c[i + 1] = d - 0x20;
            if (!upper && d >= 0x80 && d <= 0x9E && d != 0x97) c[i + 1] = d + 0x20;
            i++;
        }
    }
    o->hash = hash_bytes(o->chars, o->len);
    return o;
}

NATIVE(s_upper) { (void)argc; (void)kw; return OBJ_VAL(case_map(SELF_STR, true)); }
NATIVE(s_lower) { (void)argc; (void)kw; return OBJ_VAL(case_map(SELF_STR, false)); }

NATIVE(s_capitalize) {
    (void)argc; (void)kw;
    ObjStr *low = case_map(SELF_STR, false);
    if (!low->len) return OBJ_VAL(low);
    int64_t first = 1;
    while (first < low->len && ((unsigned char)low->chars[first] & 0xC0) == 0x80) first++;
    ObjStr *head = case_map(str_new(low->chars, first), true);
    SB sb;
    sb_init(&sb);
    sb_add(&sb, head->chars, head->len);
    sb_add(&sb, low->chars + first, low->len - first);
    return OBJ_VAL(sb_finish(&sb));
}

static bool in_set(char c, ObjStr *set) {
    if (!set) return isspace((unsigned char)c);
    return memchr(set->chars, c, set->len) != NULL;
}

static Value strip_impl(int argc, Value *argv, bool left, bool right) {
    ObjStr *s = SELF_STR, *set = NULL;
    if (argc > 1 && argv[1].k != V_NONE) set = arg_str(argv[1], "strip");
    int64_t a = 0, b = s->len;
    if (left) while (a < b && in_set(s->chars[a], set)) a++;
    if (right) while (b > a && in_set(s->chars[b - 1], set)) b--;
    return OBJ_VAL(str_new(s->chars + a, b - a));
}

NATIVE(s_strip) { (void)kw; return strip_impl(argc, argv, true, true); }
NATIVE(s_lstrip) { (void)kw; return strip_impl(argc, argv, true, false); }
NATIVE(s_rstrip) { (void)kw; return strip_impl(argc, argv, false, true); }

NATIVE(s_split) {
    ObjStr *s = SELF_STR;
    ObjList *out = list_new(0);
    Value sepv = argc > 1 ? argv[1] : NONE_VAL;
    kwarg(kw, "sep", &sepv);
    int64_t maxsplit = argc > 2 ? arg_int(argv[2], "split") : -1;

    if (sepv.k == V_NONE) {
        uint32_t i = 0;
        while (i < s->len) {
            while (i < s->len && isspace((unsigned char)s->chars[i])) i++;
            if (i >= s->len) break;
            if (maxsplit >= 0 && out->len == maxsplit) {
                uint32_t e = s->len;
                while (e > i && isspace((unsigned char)s->chars[e - 1])) e--;
                list_push(out, OBJ_VAL(str_new(s->chars + i, e - i)));
                break;
            }
            uint32_t j = i;
            while (j < s->len && !isspace((unsigned char)s->chars[j])) j++;
            list_push(out, OBJ_VAL(str_new(s->chars + i, j - i)));
            i = j;
        }
        return OBJ_VAL(out);
    }

    ObjStr *sep = arg_str(sepv, "split");
    if (!sep->len) zyn_error(EXC_ValueError, "separador vazio");
    const char *p = s->chars, *end = s->chars + s->len;
    while (1) {
        const char *q = (maxsplit < 0 || out->len < maxsplit) ? memmem(p, end - p, sep->chars, sep->len) : NULL;
        if (!q) { list_push(out, OBJ_VAL(str_new(p, end - p))); break; }
        list_push(out, OBJ_VAL(str_new(p, q - p)));
        p = q + sep->len;
    }
    return OBJ_VAL(out);
}

NATIVE(s_splitlines) {
    (void)argc; (void)kw;
    ObjStr *s = SELF_STR;
    ObjList *out = list_new(0);
    uint32_t start = 0;
    for (uint32_t i = 0; i < s->len; i++) {
        if (s->chars[i] == '\n') {
            uint32_t e = i;
            if (e > start && s->chars[e - 1] == '\r') e--;
            list_push(out, OBJ_VAL(str_new(s->chars + start, e - start)));
            start = i + 1;
        }
    }
    if (start < s->len) list_push(out, OBJ_VAL(str_new(s->chars + start, s->len - start)));
    return OBJ_VAL(out);
}

NATIVE(s_join) {
    (void)kw;
    need(argc, 2, 2, "join");
    ObjStr *sep = SELF_STR;
    ObjList *items = to_list(argv[1]);
    SB sb;
    sb_init(&sb);
    for (int64_t i = 0; i < items->len; i++) {
        if (i) sb_add(&sb, sep->chars, sep->len);
        ObjStr *s = arg_str(items->items[i], "join");
        sb_add(&sb, s->chars, s->len);
    }
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(s_replace) {
    (void)kw;
    need(argc, 3, 4, "replace");
    ObjStr *s = SELF_STR, *old = arg_str(argv[1], "replace"), *new = arg_str(argv[2], "replace");
    int64_t count = argc > 3 ? arg_int(argv[3], "replace") : -1;
    SB sb;
    sb_init(&sb);
    const char *p = s->chars, *end = s->chars + s->len;
    if (!old->len) return OBJ_VAL(s);
    while (count != 0) {
        const char *q = memmem(p, end - p, old->chars, old->len);
        if (!q) break;
        sb_add(&sb, p, q - p);
        sb_add(&sb, new->chars, new->len);
        p = q + old->len;
        if (count > 0) count--;
    }
    sb_add(&sb, p, end - p);
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(s_startswith) {
    (void)kw;
    need(argc, 2, 2, "startswith");
    ObjStr *s = SELF_STR, *p = arg_str(argv[1], "startswith");
    return BOOL_VAL(p->len <= s->len && memcmp(s->chars, p->chars, p->len) == 0);
}

NATIVE(s_endswith) {
    (void)kw;
    need(argc, 2, 2, "endswith");
    ObjStr *s = SELF_STR, *p = arg_str(argv[1], "endswith");
    return BOOL_VAL(p->len <= s->len && memcmp(s->chars + s->len - p->len, p->chars, p->len) == 0);
}

NATIVE(s_find) {
    (void)kw;
    need(argc, 2, 2, "find");
    ObjStr *s = SELF_STR, *n = arg_str(argv[1], "find");
    const char *q = memmem(s->chars, s->len, n->chars, n->len);
    return INT_VAL(q ? cp_len(s->chars, q - s->chars) : -1);
}

NATIVE(s_count) {
    (void)kw;
    need(argc, 2, 2, "count");
    ObjStr *s = SELF_STR, *n = arg_str(argv[1], "count");
    if (!n->len) return INT_VAL(cp_len(s->chars, s->len) + 1);
    int64_t c = 0;
    const char *p = s->chars, *end = s->chars + s->len, *q;
    while ((q = memmem(p, end - p, n->chars, n->len))) { c++; p = q + n->len; }
    return INT_VAL(c);
}

static Value str_all(Value *argv, int (*pred)(int)) {
    ObjStr *s = SELF_STR;
    if (!s->len) return BOOL_VAL(false);
    for (uint32_t i = 0; i < s->len; i++) {
        unsigned char c = s->chars[i];
        if (c >= 0x80) { if (pred == isalpha) continue; return BOOL_VAL(false); }
        if (!pred(c)) return BOOL_VAL(false);
    }
    return BOOL_VAL(true);
}

NATIVE(s_isdigit) { (void)argc; (void)kw; return str_all(argv, isdigit); }
NATIVE(s_isalpha) { (void)argc; (void)kw; return str_all(argv, isalpha); }
NATIVE(s_isspace) { (void)argc; (void)kw; return str_all(argv, isspace); }

/* ---------------- métodos de lista ---------------- */

#define SELF_LIST AS_LIST(argv[0])

NATIVE(l_append) { (void)kw; need(argc, 2, 2, "append"); list_push(SELF_LIST, argv[1]); return NONE_VAL; }

NATIVE(l_extend) {
    (void)kw;
    need(argc, 2, 2, "extend");
    ObjList *l = SELF_LIST, *src = to_list(argv[1]);
    int64_t n = src->len;
    for (int64_t i = 0; i < n; i++) list_push(l, src->items[i]);
    return NONE_VAL;
}

NATIVE(l_pop) {
    (void)kw;
    need(argc, 1, 2, "pop");
    ObjList *l = SELF_LIST;
    if (!l->len) zyn_error(EXC_IndexError, "pop de lista vazia");
    int64_t i = argc > 1 ? arg_int(argv[1], "pop") : l->len - 1;
    if (i < 0) i += l->len;
    if (i < 0 || i >= l->len) zyn_error(EXC_IndexError, "índice de pop fora do intervalo");
    Value v = l->items[i];
    memmove(l->items + i, l->items + i + 1, sizeof(Value) * (l->len - i - 1));
    l->len--;
    return v;
}

NATIVE(l_insert) {
    (void)kw;
    need(argc, 3, 3, "insert");
    ObjList *l = SELF_LIST;
    int64_t i = arg_int(argv[1], "insert");
    if (i < 0) i += l->len;
    if (i < 0) i = 0;
    if (i > l->len) i = l->len;
    list_push(l, NONE_VAL);
    memmove(l->items + i + 1, l->items + i, sizeof(Value) * (l->len - i - 1));
    l->items[i] = argv[2];
    return NONE_VAL;
}

static int64_t list_index(ObjList *l, Value v) {
    for (int64_t i = 0; i < l->len; i++) if (values_equal(l->items[i], v)) return i;
    return -1;
}

NATIVE(l_remove) {
    (void)kw;
    need(argc, 2, 2, "remove");
    ObjList *l = SELF_LIST;
    int64_t i = list_index(l, argv[1]);
    if (i < 0) zyn_error(EXC_ValueError, "valor não está na lista");
    memmove(l->items + i, l->items + i + 1, sizeof(Value) * (l->len - i - 1));
    l->len--;
    return NONE_VAL;
}

NATIVE(l_index) {
    (void)kw;
    need(argc, 2, 2, "index");
    int64_t i = list_index(SELF_LIST, argv[1]);
    if (i < 0) zyn_error(EXC_ValueError, "valor não está na lista");
    return INT_VAL(i);
}

NATIVE(l_count) {
    (void)kw;
    need(argc, 2, 2, "count");
    ObjList *l = SELF_LIST;
    int64_t c = 0;
    for (int64_t i = 0; i < l->len; i++) c += values_equal(l->items[i], argv[1]);
    return INT_VAL(c);
}

NATIVE(l_sort) {
    Value key = NONE_VAL, rev = BOOL_VAL(false);
    if (argc > 1) rev = argv[1];
    if (argc > 2) key = argv[2];
    kwarg(kw, "key", &key);
    kwarg(kw, "reverse", &rev);
    sort_values(SELF_LIST, key, truthy(rev));
    return NONE_VAL;
}

NATIVE(l_reverse) {
    (void)argc; (void)kw;
    ObjList *l = SELF_LIST;
    for (int64_t i = 0, j = l->len - 1; i < j; i++, j--) { Value t = l->items[i]; l->items[i] = l->items[j]; l->items[j] = t; }
    return NONE_VAL;
}

NATIVE(l_copy) { (void)argc; (void)kw; return b_list(1, argv, NULL); }
NATIVE(l_clear) { (void)argc; (void)kw; SELF_LIST->len = 0; return NONE_VAL; }

/* ---------------- métodos de dicionário ---------------- */

#define SELF_DICT AS_DICT(argv[0])

static Value dict_list(ObjDict *d, int what) {
    Table *t = &d->t;
    ObjList *out = list_new(t->count);
    for (int64_t i = 0; i < t->used; i++) {
        DictEntry *e = &t->entries[i];
        if (e->deleted) continue;
        if (what == 0) list_push(out, e->key);
        else if (what == 1) list_push(out, e->val);
        else {
            ObjList *pair = list_new(2);
            list_push(pair, e->key);
            list_push(pair, e->val);
            list_push(out, OBJ_VAL(pair));
        }
    }
    return OBJ_VAL(out);
}

NATIVE(d_keys) { (void)argc; (void)kw; return dict_list(SELF_DICT, 0); }
NATIVE(d_values) { (void)argc; (void)kw; return dict_list(SELF_DICT, 1); }
NATIVE(d_items) { (void)argc; (void)kw; return dict_list(SELF_DICT, 2); }

NATIVE(d_get) {
    (void)kw;
    need(argc, 2, 3, "get");
    Value v;
    if (table_get(&SELF_DICT->t, argv[1], &v)) return v;
    return argc > 2 ? argv[2] : NONE_VAL;
}

NATIVE(d_pop) {
    (void)kw;
    need(argc, 2, 3, "pop");
    Value v;
    if (table_get(&SELF_DICT->t, argv[1], &v)) { table_del(&SELF_DICT->t, argv[1]); return v; }
    if (argc > 2) return argv[2];
    ObjStr *r = to_repr(argv[1]);
    zyn_error(EXC_KeyError, "chave não encontrada: %s", r->chars);
}

NATIVE(d_setdefault) {
    (void)kw;
    need(argc, 2, 3, "setdefault");
    Value v;
    if (table_get(&SELF_DICT->t, argv[1], &v)) return v;
    Value d = argc > 2 ? argv[2] : NONE_VAL;
    table_set(&SELF_DICT->t, argv[1], d);
    return d;
}

NATIVE(d_update) {
    ObjDict *d = SELF_DICT;
    if (argc > 1) {
        if (!IS_OBJ(argv[1], O_DICT)) zyn_error(EXC_TypeError, "update espera um dicionário");
        Table *t = &AS_DICT(argv[1])->t;
        for (int64_t i = 0; i < t->used; i++)
            if (!t->entries[i].deleted) table_set(&d->t, t->entries[i].key, t->entries[i].val);
    }
    if (kw)
        for (int64_t i = 0; i < kw->t.used; i++)
            if (!kw->t.entries[i].deleted) table_set(&d->t, kw->t.entries[i].key, kw->t.entries[i].val);
    return NONE_VAL;
}

NATIVE(d_copy) { (void)argc; (void)kw; return b_dict(1, argv, NULL); }
NATIVE(d_clear) { (void)argc; (void)kw; table_clear(&SELF_DICT->t); return NONE_VAL; }

/* ---------------- métodos de arquivo ---------------- */

static FILE *file_of(Value v) {
    ObjFile *f = (ObjFile *)v.as.o;
    if (!f->fp) zyn_error(EXC_IOError, "arquivo já foi fechado");
    return f->fp;
}

NATIVE(f_read) {
    (void)argc; (void)kw;
    FILE *fp = file_of(argv[0]);
    SB sb;
    sb_init(&sb);
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) sb_add(&sb, buf, n);
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(f_readline) {
    (void)argc; (void)kw;
    FILE *fp = file_of(argv[0]);
    SB sb;
    sb_init(&sb);
    int c;
    while ((c = fgetc(fp)) != EOF) { sb_addc(&sb, (char)c); if (c == '\n') break; }
    return OBJ_VAL(sb_finish(&sb));
}

NATIVE(f_readlines) {
    (void)kw;
    Value text = f_read(argc, argv, NULL);
    ObjStr *s = AS_STR(text);
    ObjList *out = list_new(0);
    uint32_t start = 0;
    for (uint32_t i = 0; i < s->len; i++)
        if (s->chars[i] == '\n') { list_push(out, OBJ_VAL(str_new(s->chars + start, i - start + 1))); start = i + 1; }
    if (start < s->len) list_push(out, OBJ_VAL(str_new(s->chars + start, s->len - start)));
    return OBJ_VAL(out);
}

NATIVE(f_write) {
    (void)kw;
    need(argc, 2, 2, "write");
    ObjStr *s = to_str(argv[1]);
    fwrite(s->chars, 1, s->len, file_of(argv[0]));
    return INT_VAL(cp_len(s->chars, s->len));
}

NATIVE(f_close) {
    (void)argc; (void)kw;
    ObjFile *f = (ObjFile *)argv[0].as.o;
    if (f->fp) { fclose(f->fp); f->fp = NULL; }
    return NONE_VAL;
}

/* ---------------- registro ---------------- */

static void def(const char *name, NativeFn fn) {
    env_set(g_builtins, intern_c(name), OBJ_VAL(native_new(name, fn, -1)));
}

static void def_type(const char *name, NativeFn fn, int tag) {
    Value v = OBJ_VAL(native_new(name, fn, tag));
    g_type_natives[tag] = v;
    if (name[0] != '<') env_set(g_builtins, intern_c(name), v);
}

static void method(int tag, const char *name, NativeFn fn) {
    if (!g_type_methods[tag]) g_type_methods[tag] = dict_new();
    table_set(&g_type_methods[tag]->t, OBJ_VAL(intern_c(name)), OBJ_VAL(native_new(name, fn, -1)));
}

void register_method(int tag, const char *name, NativeFn fn) { method(tag, name, fn); }

static void defnum(const char *name, double v) { env_set(g_builtins, intern_c(name), FLOAT_VAL(v)); }

void builtins_init(void) {
    g_builtins = env_new(NULL);
    for (int i = 0; i < T_COUNT; i++) g_type_natives[i] = NONE_VAL;
    for (int i = 0; i < T_COUNT; i++) gc_root(&g_type_natives[i]);
    srand((unsigned)time(NULL));

    /* exceções */
    EXC_Exception = exc_class("Exception", NULL);
    env_set(EXC_Exception->env, intern_c("init"), OBJ_VAL(native_new("init", exc_init, -1)));
    EXC_ZynError = exc_class("ZynError", EXC_Exception);
    EXC_ValueError = exc_class("ValueError", EXC_Exception);
    EXC_TypeError = exc_class("TypeError", EXC_Exception);
    EXC_ZeroDivisionError = exc_class("ZeroDivisionError", EXC_Exception);
    EXC_IndexError = exc_class("IndexError", EXC_Exception);
    EXC_KeyError = exc_class("KeyError", EXC_Exception);
    EXC_NameError = exc_class("NameError", EXC_ZynError);
    EXC_AttributeError = exc_class("AttributeError", EXC_ZynError);
    EXC_IOError = exc_class("IOError", EXC_Exception);
    EXC_RecursionError = exc_class("RecursionError", EXC_Exception);
    EXC_OverflowError = exc_class("OverflowError", EXC_Exception);
    EXC_SyntaxError = exc_class("SyntaxError", EXC_ZynError);
    env_set(g_builtins, intern_c("OSError"), OBJ_VAL(EXC_IOError));
    env_set(g_builtins, intern_c("FileNotFoundError"), OBJ_VAL(EXC_IOError));

    /* tipos */
    def_type("int", b_int, T_INT);
    def_type("float", b_float, T_FLOAT);
    def_type("str", b_str, T_STR);
    def_type("bool", b_bool, T_BOOL);
    def_type("list", b_list, T_LIST);
    def_type("dict", b_dict, T_DICT);
    def_type("range", b_range, T_RANGE);
    def_type("<NoneType>", b_not_callable, T_NONE);
    def_type("<function>", b_not_callable, T_FUNC);
    def_type("<arquivo>", b_not_callable, T_FILE);
    ((ObjNative *)g_type_natives[T_NONE].as.o)->name = "NoneType";
    ((ObjNative *)g_type_natives[T_FUNC].as.o)->name = "function";
    ((ObjNative *)g_type_natives[T_FILE].as.o)->name = "arquivo";

    /* funções */
    def("print", b_print); def("len", b_len); def("slice", b_slice);
    def("repr", b_repr); def("type", b_type); def("abs", b_abs);
    def("min", b_min); def("max", b_max); def("sum", b_sum);
    def("sorted", b_sorted); def("reversed", b_reversed);
    def("enumerate", b_enumerate); def("zip", b_zip); def("map", b_map);
    def("filter", b_filter); def("any", b_any); def("every", b_every);
    def("round", b_round); def("input", b_input); def("isinstance", b_isinstance);
    def("callable", b_callable); def("hasattr", b_hasattr); def("getattr", b_getattr);
    def("setattr", b_setattr); def("super", b_super); def("chr", b_chr);
    def("ord", b_ord); def("hex", b_hex); def("bin", b_bin); def("divmod", b_divmod);
    def("pow", b_pow); def("hash", b_hash); def("id", b_id); def("time", b_time);
    def("random", b_random); def("randint", b_randint); def("exit", b_exit);
    def("open", b_open);

    /* matemática */
    def("sqrt", m_sqrt); def("sin", m_sin); def("cos", m_cos); def("tan", m_tan);
    def("asin", m_asin); def("acos", m_acos); def("atan", m_atan); def("atan2", m_atan2);
    def("exp", m_exp); def("log", m_log); def("log2", m_log2); def("log10", m_log10);
    def("fabs", m_fabs); def("floor", m_floor); def("ceil", m_ceil); def("trunc", m_trunc);
    def("hypot", m_hypot); def("degrees", m_degrees); def("radians", m_radians);
    def("isnan", m_isnan); def("isinf", m_isinf); def("gcd", m_gcd); def("factorial", m_factorial);
    defnum("PI", M_PI); defnum("pi", M_PI); defnum("E", M_E); defnum("e", M_E);
    defnum("TAU", 2 * M_PI); defnum("tau", 2 * M_PI);
    defnum("INF", INFINITY); defnum("inf", INFINITY); defnum("NAN", NAN); defnum("nan", NAN);

    /* math como módulo também: math:sqrt:{2} */
    {
        static const char *names[] = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan",
            "atan2", "exp", "log", "log2", "log10", "fabs", "floor", "ceil", "trunc", "hypot",
            "degrees", "radians", "isnan", "isinf", "gcd", "factorial", "pi", "e", "tau",
            "inf", "nan", NULL};
        ObjEnv *menv = env_new(g_builtins);
        for (int i = 0; names[i]; i++) {
            Value v;
            env_get(g_builtins, intern_c(names[i]), &v);
            env_set(menv, intern_c(names[i]), v);
        }
        env_set(menv, intern_c("pow"), OBJ_VAL(native_new("pow", m_pow, -1)));
        ObjModule *m = gc_alloc(sizeof(ObjModule), O_MODULE);
        m->name = intern_c("math");
        m->env = menv;
        env_set(g_builtins, intern_c("math"), OBJ_VAL(m));
    }

    /* métodos de texto */
    method(T_STR, "upper", s_upper); method(T_STR, "lower", s_lower);
    method(T_STR, "capitalize", s_capitalize); method(T_STR, "strip", s_strip);
    method(T_STR, "lstrip", s_lstrip); method(T_STR, "rstrip", s_rstrip);
    method(T_STR, "split", s_split); method(T_STR, "splitlines", s_splitlines);
    method(T_STR, "join", s_join); method(T_STR, "replace", s_replace);
    method(T_STR, "startswith", s_startswith); method(T_STR, "endswith", s_endswith);
    method(T_STR, "find", s_find); method(T_STR, "count", s_count);
    method(T_STR, "isdigit", s_isdigit); method(T_STR, "isalpha", s_isalpha);
    method(T_STR, "isspace", s_isspace);

    /* métodos de lista */
    method(T_LIST, "append", l_append); method(T_LIST, "extend", l_extend);
    method(T_LIST, "pop", l_pop); method(T_LIST, "insert", l_insert);
    method(T_LIST, "remove", l_remove); method(T_LIST, "index", l_index);
    method(T_LIST, "count", l_count); method(T_LIST, "sort", l_sort);
    method(T_LIST, "reverse", l_reverse); method(T_LIST, "copy", l_copy);
    method(T_LIST, "clear", l_clear);

    /* métodos de dicionário */
    method(T_DICT, "keys", d_keys); method(T_DICT, "values", d_values);
    method(T_DICT, "items", d_items); method(T_DICT, "get", d_get);
    method(T_DICT, "pop", d_pop); method(T_DICT, "setdefault", d_setdefault);
    method(T_DICT, "update", d_update); method(T_DICT, "copy", d_copy);
    method(T_DICT, "clear", d_clear);

    /* métodos de arquivo */
    method(T_FILE, "read", f_read); method(T_FILE, "readline", f_readline);
    method(T_FILE, "readlines", f_readlines); method(T_FILE, "write", f_write);
    method(T_FILE, "close", f_close);
}
