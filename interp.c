/* =====================================================
 * Interpretador: avalia a árvore do programa
 * ===================================================== */

#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <unistd.h>
#include <libgen.h>

TryFrame *g_try = NULL;
Value g_exc;
Value g_ret;
Loc g_stack[MAX_DEPTH + 2];
int g_depth = 0;
ObjEnv *g_stack_envs = NULL;
Loc g_trace[64];
int g_trace_len = 0;
ObjEnv *g_builtins = NULL;
ObjDict *g_modules = NULL;
ObjDict *g_type_methods[T_COUNT];

static ObjStr *S_init, *S_file, *S_name, *S_Get, *S_Set, *S_Call,
    *S_getitem, *S_setitem, *S_contains, *S_len, *S_iter, *S_bool,
    *S_neg, *S_message, *S_dunder_name;

void interp_mark_roots(void (*mark)(Value)) {
    mark(g_exc);
    mark(g_ret);
    if (g_builtins) mark(OBJ_VAL(g_builtins));
    if (g_modules) mark(OBJ_VAL(g_modules));
    for (int i = 0; i < T_COUNT; i++)
        if (g_type_methods[i]) mark(OBJ_VAL(g_type_methods[i]));
    for (ObjEnv *e = g_stack_envs; e; e = e->stack_next) {
        for (int64_t i = 0; i < e->t.used; i++) {
            if (e->t.entries[i].deleted) continue;
            mark(e->t.entries[i].key);
            mark(e->t.entries[i].val);
        }
        if (e->parent) mark(OBJ_VAL(e->parent));
    }
}

static void interp_names(void) {
    S_init = intern_c("init");
    S_file = intern_c("__file__");
    S_name = intern_c("__name__");
    S_dunder_name = S_name;
    S_Get = intern_c("__Get__");
    S_Set = intern_c("__Set__");
    S_Call = intern_c("__Call__");
    S_getitem = intern_c("__getitem__");
    S_setitem = intern_c("__setitem__");
    S_contains = intern_c("__contains__");
    S_len = intern_c("__len__");
    S_iter = intern_c("__iter__");
    S_bool = intern_c("__bool__");
    S_neg = intern_c("__neg__");
    S_message = intern_c("message");
}

/* ---------------- erros ---------------- */

_Noreturn void zyn_throw(Value exc) {
    int n = g_depth + 1;
    int start = n > 64 ? n - 64 : 0;
    g_trace_len = 0;
    for (int i = start; i < n; i++)
        if (g_stack[i].file) g_trace[g_trace_len++] = g_stack[i];

    g_exc = exc;
    if (!g_try) {
        print_trace(exc);
        exit(1);
    }
    longjmp(g_try->buf, 1);
}

_Noreturn void zyn_error(ObjClass *cls, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    ObjInstance *inst = instance_new(cls);
    ObjStr *msg = str_c(buf);
    table_set(&inst->attrs->t, OBJ_VAL(S_message), OBJ_VAL(msg));
    ObjList *args = list_new(1);
    list_push(args, OBJ_VAL(msg));
    table_set(&inst->attrs->t, OBJ_VAL(intern_c("args")), OBJ_VAL(args));
    zyn_throw(OBJ_VAL(inst));
}

/* ---------------- utilidades ---------------- */

static inline bool is_num(Value v) { return v.k == V_INT || v.k == V_FLOAT || v.k == V_BOOL; }
static inline double as_f(Value v) {
    return v.k == V_FLOAT ? v.as.f : v.k == V_INT ? (double)v.as.i : (double)v.as.b;
}
static inline int64_t as_i(Value v) { return v.k == V_INT ? v.as.i : (int64_t)v.as.b; }

bool truthy(Value v) {
    switch (v.k) {
    case V_NONE: return false;
    case V_BOOL: return v.as.b;
    case V_INT: return v.as.i != 0;
    case V_FLOAT: return v.as.f != 0.0;
    case V_OBJ:
        switch (v.as.o->kind) {
        case O_STR: return AS_STR(v)->len > 0;
        case O_LIST: return AS_LIST(v)->len > 0;
        case O_DICT: return AS_DICT(v)->t.count > 0;
        case O_RANGE: return value_len(v) > 0;
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(v), S_bool, &m)) return truthy(call_value(m, 0, NULL, NULL));
            if (find_member(AS_INST(v), S_len, &m)) return truthy(call_value(m, 0, NULL, NULL));
            return true;
        }
        default: return true;
        }
    default: return true;
    }
}

static int64_t range_len(ObjRange *r) {
    if (r->step > 0 && r->start < r->stop) return (r->stop - r->start + r->step - 1) / r->step;
    if (r->step < 0 && r->start > r->stop) return (r->start - r->stop - r->step - 1) / (-r->step);
    return 0;
}

/* número de caracteres (code points) de um texto UTF-8 */
static int64_t utf8_len(ObjStr *s) {
    int64_t n = 0;
    for (uint32_t i = 0; i < s->len; i++)
        if (((unsigned char)s->chars[i] & 0xC0) != 0x80) n++;
    return n;
}

/* posição em bytes do caractere idx */
static int64_t utf8_offset(ObjStr *s, int64_t idx) {
    int64_t n = 0;
    for (uint32_t i = 0; i < s->len; i++) {
        if (((unsigned char)s->chars[i] & 0xC0) != 0x80) {
            if (n == idx) return i;
            n++;
        }
    }
    return s->len;
}

static ObjStr *utf8_char(ObjStr *s, int64_t idx) {
    int64_t off = utf8_offset(s, idx);
    int64_t end = off + 1;
    while (end < s->len && ((unsigned char)s->chars[end] & 0xC0) == 0x80) end++;
    return str_new(s->chars + off, end - off);
}

int64_t value_len(Value v) {
    if (v.k == V_OBJ) {
        switch (v.as.o->kind) {
        case O_STR: return utf8_len(AS_STR(v));
        case O_LIST: return AS_LIST(v)->len;
        case O_DICT: return AS_DICT(v)->t.count;
        case O_RANGE: return range_len((ObjRange *)v.as.o);
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(v), S_len, &m)) {
                Value r = call_value(m, 0, NULL, NULL);
                if (r.k != V_INT) zyn_error(EXC_TypeError, "__len__ deve devolver um inteiro");
                return r.as.i;
            }
        }
        default: break;
        }
    }
    zyn_error(EXC_TypeError, "'%s' não tem tamanho", type_name(v));
}

ObjList *to_list(Value v) {
    if (v.k == V_OBJ) {
        switch (v.as.o->kind) {
        case O_LIST: return AS_LIST(v);
        case O_STR: {
            ObjStr *s = AS_STR(v);
            ObjList *l = list_new(s->len);
            for (uint32_t i = 0; i < s->len;) {
                uint32_t j = i + 1;
                while (j < s->len && ((unsigned char)s->chars[j] & 0xC0) == 0x80) j++;
                list_push(l, OBJ_VAL(str_new(s->chars + i, j - i)));
                i = j;
            }
            return l;
        }
        case O_DICT: {
            Table *t = &AS_DICT(v)->t;
            ObjList *l = list_new(t->count);
            for (int64_t i = 0; i < t->used; i++)
                if (!t->entries[i].deleted) list_push(l, t->entries[i].key);
            return l;
        }
        case O_RANGE: {
            ObjRange *r = (ObjRange *)v.as.o;
            int64_t n = range_len(r);
            ObjList *l = list_new(n);
            for (int64_t i = 0; i < n; i++) list_push(l, INT_VAL(r->start + i * r->step));
            return l;
        }
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(v), S_iter, &m)) return to_list(call_value(m, 0, NULL, NULL));
            break;
        }
        default: break;
        }
    }
    zyn_error(EXC_TypeError, "'%s' não é iterável", type_name(v));
}

/* ---------------- atributos ---------------- */

bool class_lookup(ObjClass *cls, ObjStr *name, Value *out) {
    ObjList *mro = cls->mro;
    for (int64_t i = 0; i < mro->len; i++) {
        ObjClass *c = AS_CLASS(mro->items[i]);
        if (table_get_str(&c->env->t, name, out)) return true;
    }
    return false;
}

static Value bind_if_method(Value self, Value v) {
    if (IS_OBJ(v, O_FUNC) || IS_OBJ(v, O_NATIVE)) return OBJ_VAL(bound_new(self, v));
    return v;
}

bool find_member(ObjInstance *inst, ObjStr *name, Value *out) {
    if (table_get(&inst->attrs->t, OBJ_VAL(name), out)) return true;
    Value v;
    if (class_lookup(inst->cls, name, &v)) {
        *out = bind_if_method(OBJ_VAL(inst), v);
        return true;
    }
    return false;
}

/* chama um hook (__Get__/__Set__) desligando-o enquanto roda */
static Value call_hook(ObjInstance *inst, uint8_t bit, Value hook, int argc, Value *argv) {
    TryFrame tf;
    tf.prev = g_try;
    tf.depth = g_depth;
    tf.envs = g_stack_envs;
    g_try = &tf;
    inst->hooks |= bit;
    if (setjmp(tf.buf) == 0) {
        Value r = call_value(hook, argc, argv, NULL);
        g_try = tf.prev;
        inst->hooks &= ~bit;
        return r;
    }
    g_try = tf.prev;
    g_depth = tf.depth;
    g_stack_envs = tf.envs;
    inst->hooks &= ~bit;
    zyn_throw(g_exc);
}

static Value type_method(Value obj, int tag, ObjStr *name) {
    Value m;
    if (tag >= 0 && g_type_methods[tag] && table_get_str(&g_type_methods[tag]->t, name, &m))
        return OBJ_VAL(bound_new(obj, m));
    zyn_error(EXC_AttributeError, "'%s' não possui atributo '%s'", type_name(obj), name->chars);
}

static int value_tag(Value v) {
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
        case O_SOCKET: return T_SOCKET;
        case O_FUNC: case O_NATIVE: case O_BOUND: return T_FUNC;
        default: return -1;
        }
    default: return -1;
    }
}

Value get_attr(Value obj, ObjStr *name) {
    if (obj.k == V_OBJ) {
        switch (obj.as.o->kind) {
        case O_INSTANCE: {
            ObjInstance *inst = AS_INST(obj);
            Value v;
            if (name != S_Get && !(inst->hooks & 1) && find_member(inst, S_Get, &v)) {
                Value arg = OBJ_VAL(name);
                return call_hook(inst, 1, v, 1, &arg);
            }
            if (find_member(inst, name, &v)) return v;
            zyn_error(EXC_AttributeError, "<%s>: atributo '%s' não existe",
                      inst->cls->name ? inst->cls->name->chars : "objeto", name->chars);
        }
        case O_CLASS: {
            Value v;
            if (class_lookup(AS_CLASS(obj), name, &v)) return v;
            if (name == S_dunder_name)
                return AS_CLASS(obj)->name ? OBJ_VAL(AS_CLASS(obj)->name) : NONE_VAL;
            zyn_error(EXC_AttributeError, "classe não possui atributo '%s'", name->chars);
        }
        case O_MODULE: {
            Value v;
            ObjModule *m = (ObjModule *)obj.as.o;
            if (table_get_str(&m->env->t, name, &v)) return v;
            zyn_error(EXC_AttributeError, "context '%s' não possui '%s'", m->name->chars, name->chars);
        }
        case O_SUPER: {
            ObjSuper *s = (ObjSuper *)obj.as.o;
            ObjList *mro = s->inst->cls->mro;
            bool after = false;
            for (int64_t i = 0; i < mro->len; i++) {
                ObjClass *c = AS_CLASS(mro->items[i]);
                if (!after) { after = c == s->cls; continue; }
                Value v;
                if (table_get_str(&c->env->t, name, &v)) return bind_if_method(OBJ_VAL(s->inst), v);
            }
            zyn_error(EXC_AttributeError, "super: '%s' não encontrado", name->chars);
        }
        case O_DICT: {
            Value v;
            if (table_get(&AS_DICT(obj)->t, OBJ_VAL(name), &v)) return v;
            return type_method(obj, T_DICT, name);
        }
        case O_FUNC:
            if (name == S_dunder_name) {
                ObjFunc *f = (ObjFunc *)obj.as.o;
                return f->name ? OBJ_VAL(f->name) : NONE_VAL;
            }
            break;
        default: break;
        }
    }
    return type_method(obj, value_tag(obj), name);
}

void set_attr(Value obj, ObjStr *name, Value v) {
    if (obj.k == V_OBJ) {
        switch (obj.as.o->kind) {
        case O_INSTANCE: {
            ObjInstance *inst = AS_INST(obj);
            Value hook;
            if (name != S_Set && !(inst->hooks & 2) && find_member(inst, S_Set, &hook)) {
                Value args[2] = {OBJ_VAL(name), v};
                call_hook(inst, 2, hook, 2, args);
                return;
            }
            table_set(&inst->attrs->t, OBJ_VAL(name), v);
            return;
        }
        case O_CLASS: env_set(AS_CLASS(obj)->env, name, v); return;
        case O_MODULE: env_set(((ObjModule *)obj.as.o)->env, name, v); return;
        case O_DICT: table_set(&AS_DICT(obj)->t, OBJ_VAL(name), v); return;
        default: break;
        }
    }
    zyn_error(EXC_AttributeError, "não é possível definir '%s' em '%s'", name->chars, type_name(obj));
}

/* ---------------- índices ---------------- */

static int64_t norm_index(int64_t i, int64_t len, const char *what) {
    if (i < 0) i += len;
    if (i < 0 || i >= len) zyn_error(EXC_IndexError, "índice de %s fora do intervalo", what);
    return i;
}

/* lista[slice:{a, b}] e texto[slice:{a, b}] */
static void slice_bounds(ObjRange *r, int64_t len, int64_t *start, int64_t *stop, int64_t *step) {
    *step = r->step;
    if (*step == 0) zyn_error(EXC_ValueError, "passo do slice não pode ser zero");
    int64_t s = r->start, e = r->stop;
    if (*step > 0) {
        if (s == INT64_MIN) s = 0;
        if (e == INT64_MIN) e = len;
        if (s < 0) s += len;
        if (e < 0) e += len;
        if (s < 0) s = 0;
        if (e > len) e = len;
        if (s > len) s = len;
    } else {
        if (s == INT64_MIN) s = len - 1;
        if (e == INT64_MIN) e = -1;
        else if (e < 0) e += len;
        if (s < 0) s += len;
        if (s >= len) s = len - 1;
    }
    *start = s;
    *stop = e;
}

Value index_get(Value obj, Value idx) {
    if (obj.k == V_OBJ) {
        switch (obj.as.o->kind) {
        case O_LIST: {
            ObjList *l = AS_LIST(obj);
            if (idx.k == V_INT) return l->items[norm_index(idx.as.i, l->len, "lista")];
            if (IS_OBJ(idx, O_RANGE)) {
                int64_t a, b, st;
                slice_bounds((ObjRange *)idx.as.o, l->len, &a, &b, &st);
                ObjList *out = list_new(0);
                for (int64_t i = a; st > 0 ? i < b : i > b; i += st) list_push(out, l->items[i]);
                return OBJ_VAL(out);
            }
            break;
        }
        case O_STR: {
            ObjStr *s = AS_STR(obj);
            int64_t len = utf8_len(s);
            if (idx.k == V_INT) return OBJ_VAL(utf8_char(s, norm_index(idx.as.i, len, "texto")));
            if (IS_OBJ(idx, O_RANGE)) {
                int64_t a, b, st;
                slice_bounds((ObjRange *)idx.as.o, len, &a, &b, &st);
                SB sb;
                sb_init(&sb);
                if (st == 1 && len == s->len) {
                    if (b > a) sb_add(&sb, s->chars + a, b - a);
                } else {
                    for (int64_t i = a; st > 0 ? i < b : i > b; i += st) {
                        ObjStr *c = utf8_char(s, i);
                        sb_add(&sb, c->chars, c->len);
                    }
                }
                return OBJ_VAL(sb_finish(&sb));
            }
            break;
        }
        case O_DICT: {
            Value v;
            if (table_get(&AS_DICT(obj)->t, idx, &v)) return v;
            ObjStr *r = to_repr(idx);
            zyn_error(EXC_KeyError, "chave não encontrada: %s", r->chars);
        }
        case O_RANGE: {
            ObjRange *r = (ObjRange *)obj.as.o;
            if (idx.k == V_INT)
                return INT_VAL(r->start + norm_index(idx.as.i, range_len(r), "range") * r->step);
            break;
        }
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(obj), S_getitem, &m)) return call_value(m, 1, &idx, NULL);
            break;
        }
        default: break;
        }
    }
    zyn_error(EXC_TypeError, "'%s' não pode ser indexado por '%s'", type_name(obj), type_name(idx));
}

void index_set(Value obj, Value idx, Value v) {
    if (obj.k == V_OBJ) {
        switch (obj.as.o->kind) {
        case O_LIST: {
            ObjList *l = AS_LIST(obj);
            if (idx.k != V_INT) break;
            int64_t i = idx.as.i;
            if (i < 0) i = norm_index(i, l->len, "lista");
            while (i >= l->len) list_push(l, NONE_VAL);   /* a lista cresce sozinha */
            l->items[i] = v;
            return;
        }
        case O_DICT: table_set(&AS_DICT(obj)->t, idx, v); return;
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(obj), S_setitem, &m)) {
                Value args[2] = {idx, v};
                call_value(m, 2, args, NULL);
                return;
            }
            break;
        }
        default: break;
        }
    }
    zyn_error(EXC_TypeError, "'%s' não aceita atribuição por índice", type_name(obj));
}

/* ---------------- operadores ---------------- */

static const char *OP_NAMES[] = {"+", "-", "*", "/", "//", "%", "**", "==", "!=",
                                 "<", ">", "<=", ">=", "in", "not in"};
static const char *OP_DUNDER[] = {"__add__", "__sub__", "__mul__", "__truediv__",
                                  "__floordiv__", "__mod__", "__pow__", "__eq__", "__ne__",
                                  "__lt__", "__gt__", "__le__", "__ge__"};
static const char *OP_RDUNDER[] = {"__radd__", "__rsub__", "__rmul__", "__rtruediv__",
                                   "__rfloordiv__", "__rmod__", "__rpow__"};

_Noreturn static void op_error(int op, Value a, Value b) {
    zyn_error(EXC_TypeError, "operação '%s' não suportada entre '%s' e '%s'",
              OP_NAMES[op], type_name(a), type_name(b));
}

static int compare(Value a, Value b, int op);

static Value int_pow(int64_t base, int64_t exp) {
    int64_t result = 1;
    while (exp > 0) {
        if (exp & 1)
            if (__builtin_mul_overflow(result, base, &result))
                zyn_error(EXC_OverflowError, "inteiro grande demais");
        exp >>= 1;
        if (exp && __builtin_mul_overflow(base, base, &base))
            zyn_error(EXC_OverflowError, "inteiro grande demais");
    }
    return INT_VAL(result);
}

static Value num_op(int op, Value a, Value b) {
    if (a.k != V_FLOAT && b.k != V_FLOAT) {
        int64_t x = as_i(a), y = as_i(b), r;
        switch (op) {
        case OP_ADD: if (__builtin_add_overflow(x, y, &r)) goto overflow; return INT_VAL(r);
        case OP_SUB: if (__builtin_sub_overflow(x, y, &r)) goto overflow; return INT_VAL(r);
        case OP_MUL: if (__builtin_mul_overflow(x, y, &r)) goto overflow; return INT_VAL(r);
        case OP_DIV:
            if (y == 0) zyn_error(EXC_ZeroDivisionError, "divisão por zero");
            return FLOAT_VAL((double)x / (double)y);
        case OP_FDIV: {
            if (y == 0) zyn_error(EXC_ZeroDivisionError, "divisão inteira por zero");
            if (x == INT64_MIN && y == -1) goto overflow;
            int64_t q = x / y;
            if ((x % y != 0) && ((x < 0) != (y < 0))) q--;
            return INT_VAL(q);
        }
        case OP_MOD: {
            if (y == 0) zyn_error(EXC_ZeroDivisionError, "resto de divisão por zero");
            if (y == -1) return INT_VAL(0);
            int64_t m = x % y;
            if (m != 0 && ((m < 0) != (y < 0))) m += y;
            return INT_VAL(m);
        }
        case OP_POW:
            if (y >= 0) return int_pow(x, y);
            if (x == 0) zyn_error(EXC_ZeroDivisionError, "0 elevado a negativo");
            return FLOAT_VAL(pow((double)x, (double)y));
        }
    overflow:
        zyn_error(EXC_OverflowError, "inteiro grande demais (limite de 64 bits)");
    }

    double x = as_f(a), y = as_f(b);
    switch (op) {
    case OP_ADD: return FLOAT_VAL(x + y);
    case OP_SUB: return FLOAT_VAL(x - y);
    case OP_MUL: return FLOAT_VAL(x * y);
    case OP_DIV:
        if (y == 0) zyn_error(EXC_ZeroDivisionError, "divisão por zero");
        return FLOAT_VAL(x / y);
    case OP_FDIV:
        if (y == 0) zyn_error(EXC_ZeroDivisionError, "divisão inteira por zero");
        return FLOAT_VAL(floor(x / y));
    case OP_MOD: {
        if (y == 0) zyn_error(EXC_ZeroDivisionError, "resto de divisão por zero");
        double m = fmod(x, y);
        if (m != 0 && ((m < 0) != (y < 0))) m += y;
        return FLOAT_VAL(m);
    }
    case OP_POW:
        if (x == 0 && y < 0) zyn_error(EXC_ZeroDivisionError, "0 elevado a negativo");
        return FLOAT_VAL(pow(x, y));
    }
    return NONE_VAL;
}

static bool contains(Value container, Value item) {
    if (container.k == V_OBJ) {
        switch (container.as.o->kind) {
        case O_STR: {
            if (!IS_OBJ(item, O_STR)) zyn_error(EXC_TypeError, "'in <texto>' precisa de texto à esquerda");
            ObjStr *h = AS_STR(container), *n = AS_STR(item);
            if (n->len == 0) return true;
            return memmem(h->chars, h->len, n->chars, n->len) != NULL;
        }
        case O_LIST: {
            ObjList *l = AS_LIST(container);
            for (int64_t i = 0; i < l->len; i++)
                if (values_equal(l->items[i], item)) return true;
            return false;
        }
        case O_DICT: return table_get(&AS_DICT(container)->t, item, NULL);
        case O_RANGE: {
            if (item.k != V_INT) return false;
            ObjRange *r = (ObjRange *)container.as.o;
            int64_t x = item.as.i;
            if (r->step > 0 ? (x < r->start || x >= r->stop) : (x > r->start || x <= r->stop)) return false;
            return (x - r->start) % r->step == 0;
        }
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(container), S_contains, &m))
                return truthy(call_value(m, 1, &item, NULL));
            break;
        }
        default: break;
        }
    }
    ObjList *l = to_list(container);
    for (int64_t i = 0; i < l->len; i++)
        if (values_equal(l->items[i], item)) return true;
    return false;
}

/* tenta o método especial do objeto (a esquerda) ou o reverso (a direita) */
static bool try_dunder(int op, Value a, Value b, Value *out) {
    if (op > OP_GE) return false;
    Value m;
    if (IS_OBJ(a, O_INSTANCE) && find_member(AS_INST(a), intern_c(OP_DUNDER[op]), &m)) {
        *out = call_value(m, 1, &b, NULL);
        return true;
    }
    if (op <= OP_POW && IS_OBJ(b, O_INSTANCE) &&
        find_member(AS_INST(b), intern_c(OP_RDUNDER[op]), &m)) {
        *out = call_value(m, 1, &a, NULL);
        return true;
    }
    return false;
}

Value binary_op(int op, Value a, Value b) {
    if (is_num(a) && is_num(b)) {
        if (op <= OP_POW) return num_op(op, a, b);
        if (op == OP_EQ) return BOOL_VAL(values_equal(a, b));
        if (op == OP_NE) return BOOL_VAL(!values_equal(a, b));
        if (op <= OP_GE) {
            bool r;
            if (a.k != V_FLOAT && b.k != V_FLOAT) {
                int64_t x = as_i(a), y = as_i(b);
                r = op == OP_LT ? x < y : op == OP_GT ? x > y : op == OP_LE ? x <= y : x >= y;
            } else {
                double x = as_f(a), y = as_f(b);
                r = op == OP_LT ? x < y : op == OP_GT ? x > y : op == OP_LE ? x <= y : x >= y;
            }
            return BOOL_VAL(r);
        }
    }

    Value r;
    if ((IS_OBJ(a, O_INSTANCE) || IS_OBJ(b, O_INSTANCE)) && try_dunder(op, a, b, &r)) return r;

    switch (op) {
    case OP_ADD:
        if (IS_OBJ(a, O_STR) && IS_OBJ(b, O_STR)) {
            ObjStr *x = AS_STR(a), *y = AS_STR(b);
            SB sb;
            sb_init(&sb);
            sb_add(&sb, x->chars, x->len);
            sb_add(&sb, y->chars, y->len);
            return OBJ_VAL(sb_finish(&sb));
        }
        if (IS_OBJ(a, O_LIST) && IS_OBJ(b, O_LIST)) {
            ObjList *x = AS_LIST(a), *y = AS_LIST(b);
            ObjList *l = list_new(x->len + y->len);
            for (int64_t i = 0; i < x->len; i++) list_push(l, x->items[i]);
            for (int64_t i = 0; i < y->len; i++) list_push(l, y->items[i]);
            return OBJ_VAL(l);
        }
        break;
    case OP_MUL: {
        Value seq = a, n = b;
        if (a.k == V_INT) { seq = b; n = a; }
        if (n.k == V_INT && IS_OBJ(seq, O_STR)) {
            ObjStr *s = AS_STR(seq);
            SB sb;
            sb_init(&sb);
            for (int64_t i = 0; i < n.as.i; i++) sb_add(&sb, s->chars, s->len);
            return OBJ_VAL(sb_finish(&sb));
        }
        if (n.k == V_INT && IS_OBJ(seq, O_LIST)) {
            ObjList *s = AS_LIST(seq);
            ObjList *l = list_new(0);
            for (int64_t i = 0; i < n.as.i; i++)
                for (int64_t j = 0; j < s->len; j++) list_push(l, s->items[j]);
            return OBJ_VAL(l);
        }
        break;
    }
    case OP_EQ: return BOOL_VAL(values_equal(a, b));
    case OP_NE: return BOOL_VAL(!values_equal(a, b));
    case OP_LT: case OP_GT: case OP_LE: case OP_GE: {
        int c = compare(a, b, op);
        return BOOL_VAL(op == OP_LT ? c < 0 : op == OP_GT ? c > 0 : op == OP_LE ? c <= 0 : c >= 0);
    }
    case OP_IN: return BOOL_VAL(contains(b, a));
    case OP_NOTIN: return BOOL_VAL(!contains(b, a));
    }
    op_error(op, a, b);
}

static int compare(Value a, Value b, int op) {
    if (is_num(a) && is_num(b)) {
        double x = as_f(a), y = as_f(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (IS_OBJ(a, O_STR) && IS_OBJ(b, O_STR)) {
        ObjStr *x = AS_STR(a), *y = AS_STR(b);
        uint32_t n = x->len < y->len ? x->len : y->len;
        int c = memcmp(x->chars, y->chars, n);
        if (c) return c < 0 ? -1 : 1;
        return x->len < y->len ? -1 : x->len > y->len ? 1 : 0;
    }
    if (IS_OBJ(a, O_LIST) && IS_OBJ(b, O_LIST)) {
        ObjList *x = AS_LIST(a), *y = AS_LIST(b);
        for (int64_t i = 0; i < x->len && i < y->len; i++) {
            if (values_equal(x->items[i], y->items[i])) continue;
            return compare(x->items[i], y->items[i], op);
        }
        return x->len < y->len ? -1 : x->len > y->len ? 1 : 0;
    }
    op_error(op, a, b);
}

/* ---------------- chamadas ---------------- */

static bool node_escapes(Node *n);

static bool stmts_escape(Node **items, int count) {
    for (int i = 0; i < count; i++)
        if (node_escapes(items[i])) return true;
    return false;
}

/* true se avaliar este trecho pode guardar uma referência ao ambiente
   (closures, blocos como valor, classes, eventos, zyn:{...}) */
static bool node_escapes(Node *n) {
    if (!n) return false;
    switch (n->kind) {
    case N_BLOCK: return true;
    case N_CALL:
        switch (n->special) {
        case SP_FN: case SP_CLASS: case SP_EVENT: case SP_ZYN: return true;
        case SP_IF: case SP_WHILE: case SP_FOR: case SP_TRY:
            for (int i = 0; i < n->b->count; i++) {
                Node *s = n->b->items[i];
                if (s->kind == S_EXPR && s->a->kind == N_BLOCK) {
                    if (stmts_escape(s->a->items, s->a->count)) return true;
                } else if (node_escapes(s)) return true;
            }
            return false;
        default:
            return node_escapes(n->a) || stmts_escape(n->b->items, n->b->count);
        }
    default:
        return node_escapes(n->a) || node_escapes(n->b) || stmts_escape(n->items, n->count);
    }
}

static Value invoke_func(ObjFunc *f, int argc, Value *argv, ObjDict *kw) {
    if (g_depth >= MAX_DEPTH) zyn_error(EXC_RecursionError, "recursão profunda demais");

    Node *body = f->body;
    if (!body->op) body->op = stmts_escape(body->items, body->count) ? 2 : 1;

    ObjEnv stack_env;
    ObjEnv *local;
    if (body->op == 1) {
        /* ambiente na pilha do C: nenhuma alocação */
        memset(&stack_env, 0, sizeof stack_env);
        stack_env.h.kind = O_ENV;
        stack_env.t.inline_buf = stack_env.slots;
        stack_env.parent = f->closure;
        stack_env.stack_next = g_stack_envs;
        g_stack_envs = &stack_env;
        local = &stack_env;
    } else {
        local = env_new(f->closure);
    }
    int used = 0;
    int64_t kw_used = 0;
    const char *fname = f->name ? f->name->chars : "fn";

    for (int i = 0; i < f->nparams; i++) {
        ObjStr *name = f->pnames[i];
        Value v;
        bool in_kw = kw && kw->t.count && table_get(&kw->t, OBJ_VAL(name), &v);

        if (!f->kwonly[i] && used < argc) {
            if (in_kw) zyn_error(EXC_TypeError, "%s: '%s' recebido duas vezes", fname, name->chars);
            v = argv[used++];
        } else if (in_kw) {
            kw_used++;
        } else if (f->defaults->items[i].k != V_MISSING) {
            v = f->defaults->items[i];
        } else {
            zyn_error(EXC_TypeError, "%s: falta o argumento '%s'", fname, name->chars);
        }
        env_set(local, name, v);
    }

    if (used < argc) {
        if (!f->star) {
            int positional = 0;
            for (int i = 0; i < f->nparams; i++) positional += !f->kwonly[i];
            zyn_error(EXC_TypeError, "%s: esperados até %d argumentos, recebidos %d",
                      fname, positional, argc);
        }
    }
    if (f->star) {
        ObjList *rest = list_new(argc - used);
        for (int i = used; i < argc; i++) list_push(rest, argv[i]);
        env_set(local, f->star, OBJ_VAL(rest));
    }

    if (kw && kw->t.count > kw_used) {
        ObjDict *extra = f->dstar ? dict_new() : NULL;
        for (int64_t i = 0; i < kw->t.used; i++) {
            DictEntry *e = &kw->t.entries[i];
            if (e->deleted) continue;
            bool known = false;
            for (int j = 0; j < f->nparams; j++)
                if (values_equal(e->key, OBJ_VAL(f->pnames[j]))) { known = true; break; }
            if (known) continue;
            if (!extra)
                zyn_error(EXC_TypeError, "%s: argumento desconhecido '%s'", fname,
                          IS_OBJ(e->key, O_STR) ? AS_STR(e->key)->chars : "?");
            table_set(&extra->t, e->key, e->val);
        }
        if (extra) env_set(local, f->dstar, OBJ_VAL(extra));
    } else if (f->dstar) {
        env_set(local, f->dstar, OBJ_VAL(dict_new()));
    }

    g_depth++;
    g_stack[g_depth].file = NULL;
    Status st = exec_block(f->body, local);
    g_depth--;

    if (local == &stack_env) {
        g_stack_envs = stack_env.stack_next;
        table_free(&stack_env.t);
    }

    if (st == ST_RETURN) {
        Value r = g_ret;
        g_ret = NONE_VAL;
        return r;
    }
    if (st == ST_BREAK) zyn_error(EXC_ZynError, "break fora de um laço");
    if (st == ST_CONTINUE) zyn_error(EXC_ZynError, "continue fora de um laço");
    return NONE_VAL;
}

Value instantiate(ObjClass *cls, int argc, Value *argv, ObjDict *kw) {
    ObjInstance *inst = instance_new(cls);
    Value init;
    if (class_lookup(cls, S_init, &init)) {
        Value bound = OBJ_VAL(bound_new(OBJ_VAL(inst), init));
        call_value(bound, argc, argv, kw);
    } else if (argc || (kw && kw->t.count)) {
        zyn_error(EXC_TypeError, "a classe %s não aceita argumentos",
                  cls->name ? cls->name->chars : "");
    }
    return OBJ_VAL(inst);
}

static Value run_event(ObjBlock *ev) {
    g_depth++;
    g_stack[g_depth].file = NULL;
    Status st = exec_block(ev->block, ev->env);
    g_depth--;
    if (st == ST_RETURN) {
        Value r = g_ret;
        g_ret = NONE_VAL;
        return r;
    }
    return NONE_VAL;
}

Value call_value(Value f, int argc, Value *argv, ObjDict *kw) {
    if (f.k == V_OBJ) {
        switch (f.as.o->kind) {
        case O_FUNC: return invoke_func((ObjFunc *)f.as.o, argc, argv, kw);
        case O_NATIVE: return ((ObjNative *)f.as.o)->fn(argc, argv, kw);
        case O_BOUND: {
            ObjBound *b = (ObjBound *)f.as.o;
            if (argc < 32) {
                Value tmp[33];
                tmp[0] = b->self;
                for (int i = 0; i < argc; i++) tmp[i + 1] = argv[i];
                return call_value(b->fn, argc + 1, tmp, kw);
            }
            ObjList *tmp = list_new(argc + 1);
            list_push(tmp, b->self);
            for (int i = 0; i < argc; i++) list_push(tmp, argv[i]);
            return call_value(b->fn, (int)tmp->len, tmp->items, kw);
        }
        case O_CLASS: return instantiate(AS_CLASS(f), argc, argv, kw);
        case O_EVENT:
            if (argc) zyn_error(EXC_TypeError, "evento não recebe argumentos");
            return run_event((ObjBlock *)f.as.o);
        case O_INSTANCE: {
            Value m;
            if (find_member(AS_INST(f), S_Call, &m)) return call_value(m, argc, argv, kw);
            zyn_error(EXC_TypeError, "objeto não possui __Call__");
        }
        default: break;
        }
    }
    zyn_error(EXC_TypeError, "'%s' não pode ser executado", type_name(f));
}

/* ---------------- avaliação ---------------- */

static void eval_args(Node *block, ObjEnv *env, ObjList *args, ObjDict **kw) {
    for (int i = 0; i < block->count; i++) {
        Node *s = block->items[i];
        if (s->kind == S_EXPR) {
            Node *e = s->a;
            if (e->kind == N_SPREAD) {
                ObjList *l = to_list(eval(e->a, env));
                for (int64_t j = 0; j < l->len; j++) list_push(args, l->items[j]);
            } else if (e->kind == N_SPREAD2) {
                Value d = eval(e->a, env);
                if (!IS_OBJ(d, O_DICT)) zyn_error(EXC_TypeError, "** precisa de um dicionário");
                if (!*kw) *kw = dict_new();
                Table *t = &AS_DICT(d)->t;
                for (int64_t j = 0; j < t->used; j++)
                    if (!t->entries[j].deleted) table_set(&(*kw)->t, t->entries[j].key, t->entries[j].val);
            } else {
                list_push(args, eval(e, env));
            }
        } else if (s->kind == S_ASSIGN && s->a->kind == N_NAME) {
            if (!*kw) *kw = dict_new();
            table_set(&(*kw)->t, OBJ_VAL(s->a->name), eval(s->b, env));
        } else {
            zyn_error(EXC_SyntaxError, "argumento inválido");
        }
    }
}

static Value eval_special(Node *n, ObjEnv *env);
static Status exec_special(Node *n, ObjEnv *env);

static Value eval_call(Node *n, ObjEnv *env) {
    if (n->special) return eval_special(n, env);

    Value target = eval(n->a, env);

    /* caminho rápido: até 8 argumentos simples, guardados na pilha */
    if (n->b->count <= 8 && !IS_OBJ(target, O_SELECTION)) {
        Value fast[8];
        int argc = 0;
        bool simple = true;
        for (int i = 0; i < n->b->count; i++) {
            Node *s = n->b->items[i];
            if (s->kind != S_EXPR || s->a->kind == N_SPREAD || s->a->kind == N_SPREAD2) {
                simple = false;
                break;
            }
        }
        if (simple) {
            for (int i = 0; i < n->b->count; i++) fast[argc++] = eval(n->b->items[i]->a, env);
            return call_value(target, argc, fast, NULL);
        }
    }

    ObjList *args = list_new(n->b->count);
    ObjDict *kw = NULL;
    eval_args(n->b, env, args, &kw);

    if (IS_OBJ(target, O_SELECTION)) {
        Value c = ((ObjSelection *)target.as.o)->container;
        ObjList *items;
        if (IS_OBJ(c, O_DICT)) {
            Table *t = &AS_DICT(c)->t;
            items = list_new(t->count);
            for (int64_t i = 0; i < t->used; i++)
                if (!t->entries[i].deleted) list_push(items, t->entries[i].val);
        } else {
            items = to_list(c);
        }
        for (int64_t i = 0; i < items->len; i++)
            if (IS_OBJ(items->items[i], O_EVENT)) run_event((ObjBlock *)items->items[i].as.o);
        return NONE_VAL;
    }

    return call_value(target, (int)args->len, args->items, kw);
}

Value eval(Node *n, ObjEnv *env) {
    switch (n->kind) {
    case N_NAME: {
        Value v;
        if (env_get(env, n->name, &v)) return v;
        zyn_error(EXC_NameError, "'%s' não definido", n->name->chars);
    }
    case N_LIT: return n->lit;
    case N_CALL: return eval_call(n, env);
    case N_BINARY: {
        Value a = eval(n->a, env);
        if (n->op == OP_AND) return truthy(a) ? eval(n->b, env) : a;
        if (n->op == OP_OR) return truthy(a) ? a : eval(n->b, env);
        Value b = eval(n->b, env);
        if (a.k == V_INT && b.k == V_INT) {
            int64_t x = a.as.i, y = b.as.i, r;
            switch (n->op) {
            case OP_ADD: if (!__builtin_add_overflow(x, y, &r)) return INT_VAL(r); break;
            case OP_SUB: if (!__builtin_sub_overflow(x, y, &r)) return INT_VAL(r); break;
            case OP_LT: return BOOL_VAL(x < y);
            case OP_GT: return BOOL_VAL(x > y);
            case OP_LE: return BOOL_VAL(x <= y);
            case OP_GE: return BOOL_VAL(x >= y);
            case OP_EQ: return BOOL_VAL(x == y);
            case OP_NE: return BOOL_VAL(x != y);
            }
        }
        return binary_op(n->op, a, b);
    }
    case N_ATTR: return get_attr(eval(n->a, env), n->name);
    case N_INDEX: {
        Value obj = eval(n->a, env);
        Value idx = eval(n->b, env);
        if (idx.k == V_ALL) {
            ObjSelection *s = gc_alloc(sizeof(ObjSelection), O_SELECTION);
            s->container = obj;
            return OBJ_VAL(s);
        }
        return index_get(obj, idx);
    }
    case N_GROUP: return eval(n->a, env);
    case N_UNARY: {
        Value v = eval(n->a, env);
        if (n->op == OP_NOT) return BOOL_VAL(!truthy(v));
        if (n->op == OP_NEG) {
            if (v.k == V_INT) {
                if (v.as.i == INT64_MIN) zyn_error(EXC_OverflowError, "inteiro grande demais");
                return INT_VAL(-v.as.i);
            }
            if (v.k == V_BOOL) return INT_VAL(-(int64_t)v.as.b);
            if (v.k == V_FLOAT) return FLOAT_VAL(-v.as.f);
            Value m;
            if (IS_OBJ(v, O_INSTANCE) && find_member(AS_INST(v), S_neg, &m))
                return call_value(m, 0, NULL, NULL);
            zyn_error(EXC_TypeError, "'-' não suportado para '%s'", type_name(v));
        }
        if (v.k == V_BOOL) return INT_VAL(v.as.b);
        if (!is_num(v)) zyn_error(EXC_TypeError, "'+' não suportado para '%s'", type_name(v));
        return v;
    }
    case N_BLOCK: {
        ObjBlock *b = gc_alloc(sizeof(ObjBlock), O_BLOCK);
        b->block = n;
        b->env = env;
        return OBJ_VAL(b);
    }
    case N_LIST: {
        ObjList *l = list_new(n->count);
        for (int i = 0; i < n->count; i++) {
            Node *it = n->items[i];
            if (it->kind == N_SPREAD) {
                ObjList *src = to_list(eval(it->a, env));
                for (int64_t j = 0; j < src->len; j++) list_push(l, src->items[j]);
            } else {
                list_push(l, eval(it, env));
            }
        }
        return OBJ_VAL(l);
    }
    case N_DICT: {
        ObjDict *d = dict_new();
        for (int i = 0; i < n->count; i++) {
            Node *it = n->items[i];
            if (it->kind == N_SPREAD2) {
                Value src = eval(it->a, env);
                if (!IS_OBJ(src, O_DICT)) zyn_error(EXC_TypeError, "** precisa de um dicionário");
                Table *t = &AS_DICT(src)->t;
                for (int64_t j = 0; j < t->used; j++)
                    if (!t->entries[j].deleted) table_set(&d->t, t->entries[j].key, t->entries[j].val);
            } else {
                Value k = eval(it->a, env);
                Value v = eval(it->b, env);
                table_set(&d->t, k, v);
            }
        }
        return OBJ_VAL(d);
    }
    case N_FSTR: {
        SB sb;
        sb_init(&sb);
        ObjList *parts = list_new(n->count);   /* mantém os pedaços vivos */
        for (int i = 0; i < n->count; i++) {
            Node *it = n->items[i];
            ObjStr *s;
            if (it->kind == N_LIT) s = AS_STR(it->lit);
            else {
                Value v = eval(it->a, env);
                s = it->name ? format_spec(v, it->name) : to_str(v);
            }
            list_push(parts, OBJ_VAL(s));
        }
        for (int64_t i = 0; i < parts->len; i++)
            sb_add(&sb, AS_STR(parts->items[i])->chars, AS_STR(parts->items[i])->len);
        return OBJ_VAL(sb_finish(&sb));
    }
    case N_SPREAD:
    case N_SPREAD2:
        zyn_error(EXC_SyntaxError, "'*' só pode ser usado em listas, chamadas e parâmetros");
    default:
        zyn_error(EXC_ZynError, "nó desconhecido");
    }
}

/* ---------------- atribuição ---------------- */

static void assign(Node *t, Value v, ObjEnv *env) {
    switch (t->kind) {
    case N_NAME:
        if (IS_OBJ(v, O_FUNC) && !((ObjFunc *)v.as.o)->name) ((ObjFunc *)v.as.o)->name = t->name;
        if (IS_OBJ(v, O_CLASS) && !AS_CLASS(v)->name) AS_CLASS(v)->name = t->name;
        env_set(env, t->name, v);
        return;
    case N_ATTR: set_attr(eval(t->a, env), t->name, v); return;
    case N_INDEX: {
        Value obj = eval(t->a, env);
        Value idx = eval(t->b, env);
        if (idx.k == V_ALL) zyn_error(EXC_ZynError, "não é possível atribuir usando all");
        index_set(obj, idx, v);
        return;
    }
    case N_LIST: {
        ObjList *vals = to_list(v);
        int star = -1;
        for (int i = 0; i < t->count; i++)
            if (t->items[i]->kind == N_SPREAD) {
                if (star >= 0) zyn_error(EXC_SyntaxError, "só pode haver um * na atribuição");
                star = i;
            }
        if (star < 0) {
            if (vals->len != t->count)
                zyn_error(EXC_ValueError, "esperados %d valores, recebidos %lld",
                          t->count, (long long)vals->len);
            for (int i = 0; i < t->count; i++) assign(t->items[i], vals->items[i], env);
            return;
        }
        int after = t->count - star - 1;
        if (vals->len < star + after) zyn_error(EXC_ValueError, "valores insuficientes para desempacotar");
        for (int i = 0; i < star; i++) assign(t->items[i], vals->items[i], env);
        ObjList *mid = list_new(0);
        int64_t end = vals->len - after;
        for (int64_t i = star; i < end; i++) list_push(mid, vals->items[i]);
        assign(t->items[star]->a, OBJ_VAL(mid), env);
        for (int i = 0; i < after; i++) assign(t->items[star + 1 + i], vals->items[end + i], env);
        return;
    }
    default: zyn_error(EXC_SyntaxError, "destino de atribuição inválido");
    }
}

/* x := v  -> altera onde já existe (nunca nos builtins) */
static void env_update(ObjEnv *env, ObjStr *name, Value v) {
    for (ObjEnv *e = env; e && e->parent; e = e->parent) {
        Value old;
        if (table_get_str(&e->t, name, &old)) { env_set(e, name, v); return; }
    }
    env_set(env, name, v);
}

/* ---------------- context (import de .zyn) ---------------- */

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    size_t got = fread(buf, 1, n, f);
    buf[got] = 0;
    fclose(f);
    if (len) *len = got;
    return buf;
}

static void exec_program(const char *src, const char *path, ObjEnv *env) {
    char *copy = strdup(path);
    const char *file = path_keep(basename(copy));
    free(copy);
    Node *prog = parse_program(src, file);
    Status st = exec_block(prog, env);
    if (st == ST_RETURN) zyn_error(EXC_ZynError, "return fora de uma função");
    if (st == ST_BREAK) zyn_error(EXC_ZynError, "break fora de um laço");
    if (st == ST_CONTINUE) zyn_error(EXC_ZynError, "continue fora de um laço");
}

static Value import_module(Node *s, ObjEnv *env) {
    /* módulos embutidos (json, time, socket): não procuram arquivo */
    if (s->count == 1) {
        Value bm = builtin_module(s->items[0]->name);
        if (bm.k != V_NONE) return bm;
    }
    char rel[1024] = "";
    char dotted[1024] = "";
    for (int i = 0; i < s->count; i++) {
        if (i) { strcat(rel, "/"); strcat(dotted, ":"); }
        strncat(rel, s->items[i]->name->chars, 900 - strlen(rel));
        strncat(dotted, s->items[i]->name->chars, 900 - strlen(dotted));
    }
    strcat(rel, ".zyn");

    char here[1024];
    Value fv;
    if (env_get(env, S_file, &fv) && IS_OBJ(fv, O_STR)) {
        char *copy = strdup(AS_STR(fv)->chars);
        snprintf(here, sizeof here, "%s", dirname(copy));
        free(copy);
    } else if (!getcwd(here, sizeof here)) {
        strcpy(here, ".");
    }

    const char *home = getenv("HOME");
    char zybin[1024], path[4096], found[4096] = "";
    snprintf(zybin, sizeof zybin, "%s/zybin", home ? home : ".");

    const char *folders[2] = {zybin, here};
    for (int i = 0; i < 2 && !found[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", folders[i], rel);
        FILE *f = fopen(path, "r");
        if (f) {
            fclose(f);
            if (!realpath(path, found)) snprintf(found, sizeof found, "%s", path);
        }
    }
    if (!found[0])
        zyn_error(EXC_ZynError, "context '%s' não encontrado (procurado em %s e em %s)",
                  dotted, zybin, here);

    ObjStr *key = str_c(found);
    Value cached;
    if (table_get(&g_modules->t, OBJ_VAL(key), &cached)) return cached;

    ObjEnv *menv = env_new(g_builtins);
    env_set(menv, S_file, OBJ_VAL(key));
    env_set(menv, S_name, OBJ_VAL(str_c(dotted)));
    ObjModule *m = gc_alloc(sizeof(ObjModule), O_MODULE);
    m->name = str_c(dotted);
    m->env = menv;
    table_set(&g_modules->t, OBJ_VAL(key), OBJ_VAL(m));   /* antes de rodar: import circular */

    char *src = read_file(found, NULL);
    if (!src) zyn_error(EXC_IOError, "não consegui ler '%s'", found);

    TryFrame tf;
    tf.prev = g_try;
    tf.depth = g_depth;
    tf.envs = g_stack_envs;
    g_try = &tf;
    if (setjmp(tf.buf) == 0) {
        g_depth++;
        g_stack[g_depth].file = NULL;
        exec_program(src, found, menv);
        g_depth--;
        g_try = tf.prev;
        free(src);
        return OBJ_VAL(m);
    }
    g_try = tf.prev;
    free(src);
    table_del(&g_modules->t, OBJ_VAL(key));
    /* mantém o rastro do erro como estava */
    Value exc = g_exc;
    int n = g_trace_len;
    Loc saved[64];
    memcpy(saved, g_trace, sizeof saved);
    g_exc = exc;
    g_depth = tf.depth;
    g_stack_envs = tf.envs;
    if (!g_try) { print_trace(exc); exit(1); }
    memcpy(g_trace, saved, sizeof saved);
    g_trace_len = n;
    longjmp(g_try->buf, 1);
}

static void exec_context(Node *s, ObjEnv *env) {
    Value mv = import_module(s, env);
    ObjModule *m = (ObjModule *)mv.as.o;
    if (s->op == 1) {
        Table *t = &m->env->t;
        for (int64_t i = 0; i < t->used; i++) {
            DictEntry *e = &t->entries[i];
            if (e->deleted) continue;
            ObjStr *k = AS_STR(e->key);
            if (k->chars[0] != '_') env_set(env, k, e->val);
        }
    } else {
        env_set(env, s->name ? s->name : s->items[s->count - 1]->name, mv);
    }
}

/* ---------------- instruções ---------------- */

static Status exec_stmt(Node *s, ObjEnv *env) {
    switch (s->kind) {
    case S_EXPR:
        if (s->a->kind == N_CALL && s->a->special) {
            switch (s->a->special) {
            case SP_IF: case SP_WHILE: case SP_FOR: case SP_RETURN:
            case SP_BREAK: case SP_CONTINUE: case SP_TRY:
                return exec_special(s->a, env);
            }
        }
        eval(s->a, env);
        return ST_OK;
    case S_ASSIGN: {
        Value v = eval(s->b, env);
        assign(s->a, v, env);
        return ST_OK;
    }
    case S_UPDATE: {
        Value v = eval(s->b, env);
        if (s->a->kind == N_NAME) env_update(env, s->a->name, v);
        else assign(s->a, v, env);
        return ST_OK;
    }
    case S_CONTEXT:
        exec_context(s, env);
        return ST_OK;
    }
    return ST_OK;
}

static Status exec_stmts(Node **items, int count, ObjEnv *env) {
    Loc *loc = &g_stack[g_depth];
    for (int i = 0; i < count; i++) {
        Node *s = items[i];
        loc->file = s->file;
        loc->line = s->line;
        Status st = exec_stmt(s, env);
        if (st != ST_OK) return st;
    }
    return ST_OK;
}

Status exec_block(Node *block, ObjEnv *env) {
    return exec_stmts(block->items, block->count, env);
}

/* ---------------- formas especiais ---------------- */

/* resolve um argumento que deve ser um bloco */
static void get_block(Node *call, int i, ObjEnv *env, const char *what, Node **block, ObjEnv **benv) {
    Node *s = call->b->items[i];
    if (s->kind != S_EXPR) zyn_error(EXC_SyntaxError, "%s: argumento %d inválido", what, i + 1);
    if (s->a->kind == N_BLOCK) {
        *block = s->a;
        *benv = env;
        return;
    }
    Value v = eval(s->a, env);
    if (!IS_OBJ(v, O_BLOCK)) zyn_error(EXC_TypeError, "corpo de %s deve ser um bloco", what);
    *block = ((ObjBlock *)v.as.o)->block;
    *benv = ((ObjBlock *)v.as.o)->env;
}

static Node *arg_expr(Node *call, int i, const char *what) {
    Node *s = call->b->items[i];
    if (s->kind != S_EXPR) zyn_error(EXC_SyntaxError, "%s: argumento %d inválido", what, i + 1);
    return s->a;
}

static Status exec_if(Node *n, ObjEnv *env) {
    int c = n->b->count;
    if (c != 2 && c != 3) zyn_error(EXC_SyntaxError, "if espera 2 ou 3 argumentos");
    Node *blk;
    ObjEnv *benv;
    if (truthy(eval(arg_expr(n, 0, "if"), env))) {
        get_block(n, 1, env, "if", &blk, &benv);
        return exec_block(blk, benv);
    }
    if (c == 3) {
        Node *other = arg_expr(n, 2, "if");
        if (other->kind == N_CALL && other->special == SP_IF) return exec_if(other, env);
        if (other->kind == N_BLOCK) return exec_block(other, env);
        Value v = eval(other, env);
        if (IS_OBJ(v, O_BLOCK)) return exec_block(((ObjBlock *)v.as.o)->block, ((ObjBlock *)v.as.o)->env);
    }
    return ST_OK;
}

static Status exec_while(Node *n, ObjEnv *env) {
    if (n->b->count != 2) zyn_error(EXC_SyntaxError, "while espera condição e corpo");
    Node *cond = arg_expr(n, 0, "while");
    Node *blk;
    ObjEnv *benv;
    get_block(n, 1, env, "while", &blk, &benv);
    while (truthy(eval(cond, env))) {
        Status st = exec_block(blk, benv);
        if (st == ST_BREAK) break;
        if (st == ST_RETURN) return st;
    }
    return ST_OK;
}

static Status exec_for(Node *n, ObjEnv *env) {
    if (n->b->count != 3) zyn_error(EXC_SyntaxError, "for espera variável, iterável e corpo");
    Node *var = arg_expr(n, 0, "for");
    if (var->kind != N_NAME && var->kind != N_LIST) zyn_error(EXC_SyntaxError, "variável inválida no for");
    Value it = eval(arg_expr(n, 1, "for"), env);
    Node *blk;
    ObjEnv *benv;
    get_block(n, 2, env, "for", &blk, &benv);

    #define FOR_BODY(VAL) do { \
        Value _v = (VAL); \
        if (var->kind == N_NAME) env_set(env, var->name, _v); else assign(var, _v, env); \
        Status st = exec_block(blk, benv); \
        if (st == ST_BREAK) return ST_OK; \
        if (st == ST_RETURN) return st; \
    } while (0)

    if (IS_OBJ(it, O_RANGE)) {
        ObjRange *r = (ObjRange *)it.as.o;
        int64_t len = range_len(r);
        for (int64_t i = 0; i < len; i++) FOR_BODY(INT_VAL(r->start + i * r->step));
        return ST_OK;
    }
    if (IS_OBJ(it, O_LIST)) {
        ObjList *l = AS_LIST(it);
        for (int64_t i = 0; i < l->len; i++) FOR_BODY(l->items[i]);
        return ST_OK;
    }
    ObjList *l = to_list(it);
    if (IS_OBJ(it, O_DICT)) l = to_list(it);   /* cópia das chaves */
    for (int64_t i = 0; i < l->len; i++) FOR_BODY(l->items[i]);
    #undef FOR_BODY
    return ST_OK;
}

static bool error_matches(Value exc, Value kind) {
    if (IS_OBJ(kind, O_LIST)) {
        ObjList *l = AS_LIST(kind);
        for (int64_t i = 0; i < l->len; i++)
            if (error_matches(exc, l->items[i])) return true;
        return false;
    }
    return is_instance(exc, kind);
}

static Status run_final(Node *final, ObjEnv *fenv, Status st) {
    if (!final) return st;
    Status f = exec_block(final, fenv);
    return f != ST_OK ? f : st;
}

/* try:{ {corpo}, e = Tipo, {trata}, e, {trata}, {finally} } */
static Status exec_try(Node *n, ObjEnv *env) {
    int c = n->b->count;
    if (c < 1) zyn_error(EXC_SyntaxError, "try espera um corpo");
    Node **items = n->b->items;

    Node *body;
    ObjEnv *benv;
    get_block(n, 0, env, "try", &body, &benv);

    int nh = c - 1;
    Node *final = NULL;
    ObjEnv *fenv = env;
    if (nh % 2 == 1) {
        get_block(n, c - 1, env, "try (finally)", &final, &fenv);
        nh--;
    }
    for (int i = 1; i < 1 + nh; i += 2) {
        Node *catcher = items[i];
        bool ok = (catcher->kind == S_EXPR && catcher->a->kind == N_NAME) ||
                  (catcher->kind == S_ASSIGN && catcher->a->kind == N_NAME);
        if (!ok) zyn_error(EXC_SyntaxError, "try: esperado 'erro' ou 'erro = Tipo'");
    }

    TryFrame tf;
    tf.prev = g_try;
    tf.depth = g_depth;
    tf.envs = g_stack_envs;
    g_try = &tf;
    volatile Status st;
    if (setjmp(tf.buf) == 0) {
        st = exec_block(body, benv);
        g_try = tf.prev;
        return run_final(final, fenv, st);
    }
    g_try = tf.prev;
    g_depth = tf.depth;
    g_stack_envs = tf.envs;
    Value exc = g_exc;

    for (int i = 1; i < 1 + nh; i += 2) {
        Node *catcher = items[i];
        if (catcher->kind == S_ASSIGN && !error_matches(exc, eval(catcher->b, env))) continue;

        env_set(env, catcher->a->name, exc);
        Node *hb;
        ObjEnv *henv;
        get_block(n, i + 1, env, "try", &hb, &henv);

        if (!final) return exec_block(hb, henv);

        /* o finally precisa rodar mesmo se o tratamento falhar */
        TryFrame tf2;
        tf2.prev = g_try;
        tf2.depth = g_depth;
        tf2.envs = g_stack_envs;
        g_try = &tf2;
        if (setjmp(tf2.buf) == 0) {
            Status hs = exec_block(hb, henv);
            g_try = tf2.prev;
            return run_final(final, fenv, hs);
        }
        g_try = tf2.prev;
        g_depth = tf2.depth;
        g_stack_envs = tf2.envs;
        Value exc2 = g_exc;
        Loc saved[64];
        int sn = g_trace_len;
        memcpy(saved, g_trace, sizeof saved);
        run_final(final, fenv, ST_OK);
        g_exc = exc2;
        memcpy(g_trace, saved, sizeof saved);
        g_trace_len = sn;
        if (!g_try) { print_trace(exc2); exit(1); }
        longjmp(g_try->buf, 1);
    }

    /* ninguém tratou: roda o finally e repassa o erro */
    Loc saved[64];
    int sn = g_trace_len;
    memcpy(saved, g_trace, sizeof saved);
    run_final(final, fenv, ST_OK);
    g_exc = exc;
    memcpy(g_trace, saved, sizeof saved);
    g_trace_len = sn;
    if (!g_try) { print_trace(exc); exit(1); }
    longjmp(g_try->buf, 1);
}

static Status exec_special(Node *n, ObjEnv *env) {
    switch (n->special) {
    case SP_IF: return exec_if(n, env);
    case SP_WHILE: return exec_while(n, env);
    case SP_FOR: return exec_for(n, env);
    case SP_TRY: return exec_try(n, env);
    case SP_BREAK: return ST_BREAK;
    case SP_CONTINUE: return ST_CONTINUE;
    case SP_RETURN:
        if (n->b->count > 1) zyn_error(EXC_SyntaxError, "return aceita um argumento");
        g_ret = n->b->count ? eval(arg_expr(n, 0, "return"), env) : NONE_VAL;
        return ST_RETURN;
    }
    return ST_OK;
}

static Value make_function(Node *n, ObjEnv *env) {
    if (n->b->count != 2) zyn_error(EXC_SyntaxError, "fn espera parâmetros e corpo");
    Node *pblock = arg_expr(n, 0, "fn");
    if (pblock->kind != N_BLOCK) zyn_error(EXC_SyntaxError, "parâmetros de fn devem ser um bloco");
    Node *body;
    ObjEnv *benv;
    get_block(n, 1, env, "fn", &body, &benv);

    ObjFunc *f = gc_alloc(sizeof(ObjFunc), O_FUNC);
    f->body = body;
    f->closure = env;
    f->defaults = list_new(pblock->count);
    f->pnames = calloc(pblock->count + 1, sizeof(ObjStr *));
    f->kwonly = calloc(pblock->count + 1, sizeof(bool));

    for (int i = 0; i < pblock->count; i++) {
        Node *s = pblock->items[i];
        Node *e = s->a;
        bool keyword_only = f->star != NULL;
        if (f->dstar) zyn_error(EXC_SyntaxError, "nada pode vir depois de **parâmetro");

        ObjStr *name = NULL;
        Value def = MISSING_VAL;

        if (s->kind == S_EXPR && e->kind == N_NAME) {
            name = e->name;
            if (!keyword_only && f->nparams && f->defaults->items[f->nparams - 1].k != V_MISSING &&
                !f->kwonly[f->nparams - 1])
                zyn_error(EXC_SyntaxError, "parâmetro '%s' sem padrão depois de parâmetro com padrão",
                          name->chars);
        } else if (s->kind == S_ASSIGN && e->kind == N_NAME) {
            name = e->name;
            def = eval(s->b, env);
        } else if (s->kind == S_EXPR && e->kind == N_SPREAD && e->a->kind == N_NAME) {
            if (f->star) zyn_error(EXC_SyntaxError, "só pode haver um *parâmetro");
            f->star = e->a->name;
            continue;
        } else if (s->kind == S_EXPR && e->kind == N_SPREAD2 && e->a->kind == N_NAME) {
            f->dstar = e->a->name;
            continue;
        } else {
            zyn_error(EXC_SyntaxError, "parâmetro inválido");
        }

        for (int j = 0; j < f->nparams; j++)
            if (f->pnames[j] == name) zyn_error(EXC_SyntaxError, "parâmetro duplicado '%s'", name->chars);
        f->pnames[f->nparams] = name;
        f->kwonly[f->nparams] = keyword_only;
        list_push(f->defaults, def);
        f->nparams++;
    }
    return OBJ_VAL(f);
}

static Value make_class(Node *n, ObjEnv *env) {
    ObjEnv *cenv = env_new(env);
    ObjClass *cls = class_new(NULL, cenv);
    int start = 0;

    /* nomes de classes no começo do corpo = classes-mãe */
    while (start < n->b->count) {
        Node *s = n->b->items[start];
        if (s->kind != S_EXPR || (s->a->kind != N_NAME && s->a->kind != N_ATTR)) break;
        Value base;
        if (s->a->kind == N_NAME) {
            if (!env_get(env, s->a->name, &base)) break;
        } else {
            base = eval(s->a, env);
        }
        if (!IS_OBJ(base, O_CLASS)) break;
        ObjList *bm = AS_CLASS(base)->mro;
        for (int64_t i = 0; i < bm->len; i++) {
            bool seen = false;
            for (int64_t j = 0; j < cls->mro->len; j++)
                if (cls->mro->items[j].as.o == bm->items[i].as.o) seen = true;
            if (!seen) list_push(cls->mro, bm->items[i]);
        }
        start++;
    }

    Status st = exec_stmts(n->b->items + start, n->b->count - start, cenv);
    if (st != ST_OK) zyn_error(EXC_SyntaxError, "return/break não podem ser usados no corpo da classe");
    return OBJ_VAL(cls);
}

static ObjDict *env_snapshot(ObjEnv *e) {
    ObjDict *d = dict_new();
    for (int64_t i = 0; i < e->t.used; i++)
        if (!e->t.entries[i].deleted) table_set(&d->t, e->t.entries[i].key, e->t.entries[i].val);
    return d;
}

static Value eval_special(Node *n, ObjEnv *env) {
    switch (n->special) {
    case SP_FN: return make_function(n, env);
    case SP_CLASS: return make_class(n, env);
    case SP_EVENT: {
        ObjBlock *ev = gc_alloc(sizeof(ObjBlock), O_EVENT);
        ev->block = n->b;
        ev->env = env;
        return OBJ_VAL(ev);
    }
    case SP_RAISE: {
        if (n->b->count != 1) zyn_error(EXC_SyntaxError, "raise espera um valor");
        Value v = eval(arg_expr(n, 0, "raise"), env);
        if (IS_OBJ(v, O_CLASS)) v = instantiate(AS_CLASS(v), 0, NULL, NULL);
        zyn_throw(v);
    }
    case SP_GLOBALS: {
        ObjEnv *e = env;
        while (e->parent && e->parent->parent) e = e->parent;
        return OBJ_VAL(env_snapshot(e));
    }
    case SP_LOCALS: return OBJ_VAL(env_snapshot(env));
    case SP_ZYN: {
        if (n->b->count != 1) zyn_error(EXC_SyntaxError, "zyn espera o código como texto");
        Value src = eval(arg_expr(n, 0, "zyn"), env);
        if (!IS_OBJ(src, O_STR)) zyn_error(EXC_TypeError, "zyn espera um texto");
        exec_program(AS_STR(src)->chars, "<zyn>", env);
        return NONE_VAL;
    }
    default: {
        /* if/while/for/try usados como valor */
        Status st = exec_special(n, env);
        if (st == ST_RETURN) zyn_error(EXC_SyntaxError, "return só pode ser usado como instrução");
        if (st != ST_OK) zyn_error(EXC_SyntaxError, "break/continue só podem ser usados como instrução");
        return NONE_VAL;
    }
    }
}

/* ---------------- isinstance ---------------- */

bool is_instance(Value v, Value type) {
    if (IS_OBJ(type, O_LIST)) {
        ObjList *l = AS_LIST(type);
        for (int64_t i = 0; i < l->len; i++)
            if (is_instance(v, l->items[i])) return true;
        return false;
    }
    if (IS_OBJ(type, O_CLASS)) {
        if (!IS_OBJ(v, O_INSTANCE)) return false;
        ObjList *mro = AS_INST(v)->cls->mro;
        for (int64_t i = 0; i < mro->len; i++)
            if (mro->items[i].as.o == type.as.o) return true;
        return false;
    }
    if (IS_OBJ(type, O_NATIVE) && ((ObjNative *)type.as.o)->type_tag >= 0) {
        int tag = ((ObjNative *)type.as.o)->type_tag;
        int vt = value_tag(v);
        return vt == tag || (tag == T_INT && vt == T_BOOL);
    }
    zyn_error(EXC_TypeError, "isinstance: o segundo argumento deve ser um tipo ou classe");
}

/* ---------------- execução ---------------- */

ObjEnv *new_runtime(const char *file) {
    if (!g_builtins) {
        interp_names();
        g_exc = NONE_VAL;
        g_ret = NONE_VAL;
        builtins_init();
        g_modules = dict_new();
    }
    ObjEnv *env = env_new(g_builtins);
    env_set(env, S_name, OBJ_VAL(str_c("__main__")));
    if (file) {
        char full[4096];
        if (!realpath(file, full)) snprintf(full, sizeof full, "%s", file);
        env_set(env, S_file, OBJ_VAL(str_c(full)));
    }
    return env;
}

bool run_source_ok(const char *src, const char *file, ObjEnv *env) {
    TryFrame tf;
    tf.prev = NULL;
    tf.depth = 0;
    tf.envs = NULL;
    g_try = &tf;
    g_depth = 0;
    if (setjmp(tf.buf) == 0) {
        exec_program(src, file, env);
        g_try = NULL;
        return true;
    }
    g_try = NULL;
    g_depth = 0;
    print_trace(g_exc);
    g_exc = NONE_VAL;
    return false;
}

void run_source(const char *src, const char *file, ObjEnv *env) {
    run_source_ok(src, file, env);
}

char *zyn_read_file(const char *path) { return read_file(path, NULL); }
