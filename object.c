/* =====================================================
 * Objetos, tabelas hash e coletor de lixo
 * ===================================================== */

#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------- coletor de lixo ----------------
 * Mark & sweep conservador: além das raízes conhecidas, a pilha
 * do C é varrida em busca de qualquer palavra que seja o endereço
 * de um objeto vivo. Assim temporários em variáveis locais do C
 * ficam protegidos sem precisar registrá-los um a um. */

static Obj *g_objects = NULL;
static size_t g_bytes = 0;
static size_t g_next_gc = 16 * 1024 * 1024;
static void *g_stack_base = NULL;
static bool g_gc_enabled = true;
static bool g_gc_stress = false;

/* palavras da pilha candidatas a ponteiro (montado só durante a coleta) */
static uintptr_t *g_cand = NULL;
static size_t g_cand_cap = 0;

/* listas de reaproveitamento por tamanho (múltiplos de 16 bytes) */
#define FREE_CLASSES 16
static Obj *g_free[FREE_CLASSES];

#define MAX_ROOTS 256
static Value *g_roots[MAX_ROOTS];
static int g_nroots = 0;

static Obj **g_gray = NULL;
static size_t g_gray_len = 0, g_gray_cap = 0;

static inline size_t ptr_hash(void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (size_t)x;
}

static void cand_add(uintptr_t w) {
    if (w < 4096 || (w & 7)) return;          /* não parece ponteiro de objeto */
    size_t mask = g_cand_cap - 1, i = ptr_hash((void *)w) & mask;
    while (g_cand[i]) {
        if (g_cand[i] == w) return;
        i = (i + 1) & mask;
    }
    g_cand[i] = w;
}

static bool cand_has(uintptr_t w) {
    size_t mask = g_cand_cap - 1, i = ptr_hash((void *)w) & mask;
    while (g_cand[i]) {
        if (g_cand[i] == w) return true;
        i = (i + 1) & mask;
    }
    return false;
}

void gc_init(void *stack_base) {
    g_stack_base = stack_base;
    if (getenv("ZYN_NOGC")) g_gc_enabled = false;
    if (getenv("ZYN_GCSTRESS")) { g_gc_stress = true; g_next_gc = 4096; }
}

void gc_root(Value *v) {
    if (g_nroots < MAX_ROOTS) g_roots[g_nroots++] = v;
}

void *gc_alloc(size_t size, OKind kind) {
    if (g_gc_enabled && g_bytes > g_next_gc) gc_collect();

    size_t cls = (size + 15) / 16;
    Obj *o;
    if (cls < FREE_CLASSES && g_free[cls]) {
        o = g_free[cls];
        g_free[cls] = o->next;
        memset(o, 0, cls * 16);
    } else {
        o = calloc(1, cls < FREE_CLASSES ? cls * 16 : size);
        if (!o) { fprintf(stderr, "Zyn: sem memória\n"); exit(1); }
    }

    o->size = (uint32_t)size;
    o->kind = kind;
    o->next = g_objects;
    g_objects = o;
    g_bytes += size;
    return o;
}

static void gray(Obj *o) {
    if (!o || o->marked) return;
    o->marked = 1;
    if (g_gray_len == g_gray_cap) {
        g_gray_cap = g_gray_cap ? g_gray_cap * 2 : 1024;
        g_gray = realloc(g_gray, g_gray_cap * sizeof(Obj *));
    }
    g_gray[g_gray_len++] = o;
}

static inline void gray_val(Value v) {
    if (v.k == V_OBJ) gray(v.as.o);
}

static void gray_table(Table *t) {
    for (int64_t i = 0; i < t->used; i++) {
        if (t->entries[i].deleted) continue;
        gray_val(t->entries[i].key);
        gray_val(t->entries[i].val);
    }
}

static void blacken(Obj *o) {
    switch (o->kind) {
    case O_LIST: {
        ObjList *l = (ObjList *)o;
        for (int64_t i = 0; i < l->len; i++) gray_val(l->items[i]);
        break;
    }
    case O_DICT: gray_table(&((ObjDict *)o)->t); break;
    case O_ENV:
        gray_table(&((ObjEnv *)o)->t);
        gray((Obj *)((ObjEnv *)o)->parent);
        break;
    case O_FUNC: {
        ObjFunc *f = (ObjFunc *)o;
        gray((Obj *)f->name);
        for (int i = 0; i < f->nparams; i++) gray((Obj *)f->pnames[i]);
        gray((Obj *)f->defaults);
        gray((Obj *)f->star);
        gray((Obj *)f->dstar);
        gray((Obj *)f->closure);
        break;
    }
    case O_BOUND:
        gray_val(((ObjBound *)o)->self);
        gray_val(((ObjBound *)o)->fn);
        break;
    case O_CLASS: {
        ObjClass *c = (ObjClass *)o;
        gray((Obj *)c->name);
        gray((Obj *)c->env);
        gray((Obj *)c->mro);
        break;
    }
    case O_INSTANCE:
        gray((Obj *)((ObjInstance *)o)->cls);
        gray((Obj *)((ObjInstance *)o)->attrs);
        break;
    case O_BLOCK:
    case O_EVENT:
        gray((Obj *)((ObjBlock *)o)->env);
        break;
    case O_MODULE:
        gray((Obj *)((ObjModule *)o)->name);
        gray((Obj *)((ObjModule *)o)->env);
        break;
    case O_FILE: gray((Obj *)((ObjFile *)o)->path); break;
    case O_SELECTION: gray_val(((ObjSelection *)o)->container); break;
    case O_SUPER:
        gray((Obj *)((ObjSuper *)o)->cls);
        gray((Obj *)((ObjSuper *)o)->inst);
        break;
    default: break;
    }
}

static void free_obj(Obj *o) {
    switch (o->kind) {
    case O_LIST: free(((ObjList *)o)->items); break;
    case O_DICT: table_free(&((ObjDict *)o)->t); break;
    case O_ENV: table_free(&((ObjEnv *)o)->t); break;
    case O_FUNC:
        free(((ObjFunc *)o)->pnames);
        free(((ObjFunc *)o)->kwonly);
        break;
    case O_FILE:
        if (((ObjFile *)o)->fp) fclose(((ObjFile *)o)->fp);
        break;
    case O_SOCKET:
        tls_release((ObjSocket *)o);
        if (((ObjSocket *)o)->fd >= 0) close(((ObjSocket *)o)->fd);
        break;
    default: break;
    }
    size_t cls = (o->size + 15) / 16;
    if (cls < FREE_CLASSES) {
        o->next = g_free[cls];
        g_free[cls] = o;
    } else {
        free(o);
    }
}

__attribute__((noinline, no_sanitize_address)) static void scan_stack(void) {
    jmp_buf regs;               /* força registradores para a pilha */
    setjmp(regs);
    char *lo = (char *)__builtin_frame_address(0), *hi = (char *)g_stack_base;
    if (lo > hi) { char *t = lo; lo = hi; hi = t; }
    lo = (char *)((uintptr_t)lo & ~(uintptr_t)(sizeof(void *) - 1));

    size_t words = (hi - lo) / sizeof(void *) + sizeof(jmp_buf) / (sizeof(void *));
    size_t cap = 1024;
    while (cap < words * 2) cap <<= 1;
    if (cap > g_cand_cap) {
        free(g_cand);
        g_cand = malloc(cap * sizeof(uintptr_t));
        g_cand_cap = cap;
    }
    memset(g_cand, 0, g_cand_cap * sizeof(uintptr_t));

    for (char *p = lo; p + sizeof(void *) <= hi; p += sizeof(void *))
        cand_add(*(uintptr_t *)p);
    for (size_t i = 0; i < sizeof(jmp_buf) / (sizeof(void *)); i++)
        cand_add(((uintptr_t *)&regs)[i]);

    /* um passeio pelos objetos: marca os permanentes e os achados na pilha */
    for (Obj *o = g_objects; o; o = o->next)
        if (o->permanent || cand_has((uintptr_t)o)) gray(o);
}

extern void interp_mark_roots(void (*mark)(Value));

static void mark_value_cb(Value v) { gray_val(v); }

void gc_collect(void) {
    /* raízes */
    for (int i = 0; i < g_nroots; i++) gray_val(*g_roots[i]);
    interp_mark_roots(mark_value_cb);
    scan_stack();

    while (g_gray_len) blacken(g_gray[--g_gray_len]);

    /* varredura */
    Obj **link = &g_objects;
    size_t live = 0;
    while (*link) {
        Obj *o = *link;
        if (o->marked) {
            o->marked = 0;
            live++;
            link = &o->next;
        } else {
            *link = o->next;
            free_obj(o);
        }
    }

    /* estimativa simples do que sobrou */
    g_bytes = live * 64;
    g_next_gc = g_bytes * 2 > 16 * 1024 * 1024 ? g_bytes * 2 : 16 * 1024 * 1024;
    if (g_gc_stress) { g_bytes = 0; g_next_gc = 4096; }
}

/* ---------------- texto ---------------- */

uint32_t hash_bytes(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

ObjStr *str_new(const char *s, size_t len) {
    ObjStr *o = gc_alloc(sizeof(ObjStr) + len + 1, O_STR);
    memcpy(o->chars, s, len);
    o->chars[len] = 0;
    o->len = (uint32_t)len;
    o->hash = hash_bytes(s, len);
    return o;
}

ObjStr *str_c(const char *s) { return str_new(s, strlen(s)); }

static ObjStr **g_intern = NULL;
static size_t g_intern_cap = 0, g_intern_count = 0;

static void intern_grow(void) {
    size_t cap = g_intern_cap ? g_intern_cap * 2 : 1024;
    ObjStr **n = calloc(cap, sizeof(ObjStr *));
    for (size_t i = 0; i < g_intern_cap; i++) {
        ObjStr *s = g_intern[i];
        if (!s) continue;
        size_t j = s->hash & (cap - 1);
        while (n[j]) j = (j + 1) & (cap - 1);
        n[j] = s;
    }
    free(g_intern);
    g_intern = n;
    g_intern_cap = cap;
}

ObjStr *intern(const char *s, size_t len) {
    if ((g_intern_count + 1) * 2 > g_intern_cap) intern_grow();
    uint32_t h = hash_bytes(s, len);
    size_t mask = g_intern_cap - 1, i = h & mask;
    while (g_intern[i]) {
        ObjStr *c = g_intern[i];
        if (c->hash == h && c->len == len && memcmp(c->chars, s, len) == 0)
            return c;
        i = (i + 1) & mask;
    }
    ObjStr *o = str_new(s, len);
    o->h.permanent = 1;
    g_intern[i] = o;
    g_intern_count++;
    return o;
}

ObjStr *intern_c(const char *s) { return intern(s, strlen(s)); }

void sb_init(SB *b) { b->data = NULL; b->len = b->cap = 0; }

void sb_add(SB *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64;
        while (cap < b->len + n + 1) cap *= 2;
        b->data = realloc(b->data, cap);
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void sb_adds(SB *b, const char *s) { sb_add(b, s, strlen(s)); }
void sb_addc(SB *b, char c) { sb_add(b, &c, 1); }

ObjStr *sb_finish(SB *b) {
    ObjStr *s = str_new(b->data ? b->data : "", b->len);
    free(b->data);
    sb_init(b);
    return s;
}

/* ---------------- listas ---------------- */

ObjList *list_new(int64_t cap) {
    ObjList *l = gc_alloc(sizeof(ObjList), O_LIST);
    if (cap > 0) {
        l->items = malloc(sizeof(Value) * cap);
        l->cap = cap;
    }
    return l;
}

void list_push(ObjList *l, Value v) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = realloc(l->items, sizeof(Value) * l->cap);
    }
    l->items[l->len++] = v;
}

/* ---------------- hash e igualdade ---------------- */

uint32_t value_hash(Value v) {
    switch (v.k) {
    case V_NONE: return 0x9e3779b9u;
    case V_BOOL: return v.as.b ? 1 : 0;
    case V_INT: {
        uint64_t x = (uint64_t)v.as.i;
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdULL;
        x ^= x >> 33;
        return (uint32_t)x;
    }
    case V_FLOAT: {
        double f = v.as.f;
        if (f == (double)(int64_t)f) return value_hash(INT_VAL((int64_t)f));
        uint64_t bits;
        memcpy(&bits, &f, sizeof bits);
        return (uint32_t)(bits ^ (bits >> 32));
    }
    case V_OBJ:
        if (v.as.o->kind == O_STR) return ((ObjStr *)v.as.o)->hash;
        if (v.as.o->kind == O_LIST || v.as.o->kind == O_DICT)
            zyn_error(EXC_TypeError, "tipo não hashable: '%s'", type_name(v));
        return (uint32_t)ptr_hash(v.as.o);
    default: return 7;
    }
}

static inline bool is_number(Value v) {
    return v.k == V_INT || v.k == V_FLOAT || v.k == V_BOOL;
}

static inline double num_f(Value v) {
    return v.k == V_FLOAT ? v.as.f : v.k == V_INT ? (double)v.as.i : (double)v.as.b;
}

bool values_equal(Value a, Value b) {
    if (is_number(a) && is_number(b)) {
        if (a.k == V_FLOAT || b.k == V_FLOAT) return num_f(a) == num_f(b);
        int64_t x = a.k == V_INT ? a.as.i : a.as.b;
        int64_t y = b.k == V_INT ? b.as.i : b.as.b;
        return x == y;
    }
    if (a.k != b.k) return false;
    switch (a.k) {
    case V_NONE: case V_ALL: case V_MISSING: return true;
    case V_OBJ: {
        if (a.as.o == b.as.o) return true;
        if (a.as.o->kind != b.as.o->kind) return false;
        if (a.as.o->kind == O_STR) {
            ObjStr *x = AS_STR(a), *y = AS_STR(b);
            return x->hash == y->hash && x->len == y->len &&
                   memcmp(x->chars, y->chars, x->len) == 0;
        }
        if (a.as.o->kind == O_LIST) {
            ObjList *x = AS_LIST(a), *y = AS_LIST(b);
            if (x->len != y->len) return false;
            for (int64_t i = 0; i < x->len; i++)
                if (!values_equal(x->items[i], y->items[i])) return false;
            return true;
        }
        if (a.as.o->kind == O_DICT) {
            Table *x = &AS_DICT(a)->t, *y = &AS_DICT(b)->t;
            if (x->count != y->count) return false;
            for (int64_t i = 0; i < x->used; i++) {
                if (x->entries[i].deleted) continue;
                Value other;
                if (!table_get(y, x->entries[i].key, &other)) return false;
                if (!values_equal(x->entries[i].val, other)) return false;
            }
            return true;
        }
        if (a.as.o->kind == O_INSTANCE) {
            Value eq;
            if (find_member(AS_INST(a), intern_c("__eq__"), &eq))
                return truthy(call_value(eq, 1, &b, NULL));
        }
        return false;
    }
    default: return false;
    }
}

/* ---------------- tabelas (dicionários ordenados) ---------------- */

void table_init(Table *t) { memset(t, 0, sizeof *t); }

void table_free(Table *t) {
    DictEntry *buf = t->inline_buf;
    if (t->entries != buf) free(t->entries);
    free(t->index);
    table_init(t);
    t->inline_buf = buf;
}

void table_clear(Table *t) { table_free(t); }

#define SMALL_TABLE 8

static void table_rebuild(Table *t, int64_t need) {
    /* compacta apagados e recria o índice */
    int64_t j = 0;
    for (int64_t i = 0; i < t->used; i++)
        if (!t->entries[i].deleted) t->entries[j++] = t->entries[i];
    t->used = t->count = j;

    if (!t->cap && t->inline_buf && need <= ENV_INLINE) {
        t->entries = t->inline_buf;
        t->cap = ENV_INLINE;
    }
    int64_t cap = t->cap ? t->cap : 4;
    while (cap < need) cap *= 2;
    if (cap != t->cap) {
        if (t->entries && t->entries == t->inline_buf) {
            DictEntry *n = malloc(sizeof(DictEntry) * cap);
            memcpy(n, t->entries, sizeof(DictEntry) * t->used);
            t->entries = n;
        } else {
            t->entries = realloc(t->entries, sizeof(DictEntry) * cap);
        }
        t->cap = cap;
    }

    free(t->index);
    t->index = NULL;
    t->icap = 0;
    if (cap <= SMALL_TABLE) return;

    int64_t icap = 8;
    while (icap * 2 < cap * 3) icap *= 2;
    t->index = calloc(icap, sizeof(int32_t));
    t->icap = icap;

    for (int64_t i = 0; i < t->used; i++) {
        int64_t h = t->entries[i].hash & (icap - 1);
        while (t->index[h]) h = (h + 1) & (icap - 1);
        t->index[h] = (int32_t)(i + 1);
    }
}

static inline bool key_eq(DictEntry *e, Value key, uint32_t hash) {
    if (e->hash != hash) return false;
    if (e->key.k == V_OBJ && key.k == V_OBJ && e->key.as.o == key.as.o)
        return true;
    return values_equal(e->key, key);
}

/* devolve o número da entrada (0 = não achou); *slot = posição livre no índice */
static int64_t table_find(Table *t, Value key, uint32_t hash, int64_t *slot) {
    if (!t->index) {
        for (int64_t i = 0; i < t->used; i++) {
            DictEntry *e = &t->entries[i];
            if (!e->deleted && key_eq(e, key, hash)) return i + 1;
        }
        return 0;
    }
    int64_t mask = t->icap - 1, h = hash & mask;
    while (t->index[h]) {
        DictEntry *e = &t->entries[t->index[h] - 1];
        if (!e->deleted && key_eq(e, key, hash)) return t->index[h];
        h = (h + 1) & mask;
    }
    if (slot) *slot = h;
    return 0;
}

bool table_get(Table *t, Value key, Value *out) {
    if (!t->count) return false;
    int64_t i = table_find(t, key, value_hash(key), NULL);
    if (i && out) *out = t->entries[i - 1].val;
    return i != 0;
}

bool table_get_str(Table *t, ObjStr *key, Value *out) {
    if (!t->count) return false;
    if (!t->index) {
        for (int64_t i = 0; i < t->used; i++) {
            DictEntry *e = &t->entries[i];
            if (e->key.as.o == (Obj *)key && !e->deleted) { *out = e->val; return true; }
        }
        return false;
    }
    int64_t mask = t->icap - 1, h = key->hash & mask;
    while (t->index[h]) {
        DictEntry *e = &t->entries[t->index[h] - 1];
        if (!e->deleted && e->key.as.o == (Obj *)key) {
            *out = e->val;
            return true;
        }
        h = (h + 1) & mask;
    }
    return false;
}

void table_set(Table *t, Value key, Value val) {
    uint32_t hash = value_hash(key);
    int64_t i = t->used ? table_find(t, key, hash, NULL) : 0;
    if (i) { t->entries[i - 1].val = val; return; }

    bool full = t->used + 1 > t->cap;
    bool index_full = t->index && (t->used + 1) * 3 > t->icap * 2;
    if (full || index_full)
        table_rebuild(t, t->count + 1 > t->cap / 2 ? (t->count + 1) * 2 : t->cap);

    DictEntry *e = &t->entries[t->used];
    e->key = key;
    e->val = val;
    e->hash = hash;
    e->deleted = false;
    t->used++;
    t->count++;

    if (t->index) {
        int64_t mask = t->icap - 1, h = hash & mask;
        while (t->index[h]) h = (h + 1) & mask;
        t->index[h] = (int32_t)t->used;
    }
}

bool table_del(Table *t, Value key) {
    if (!t->count) return false;
    int64_t i = table_find(t, key, value_hash(key), NULL);
    if (!i) return false;
    DictEntry *e = &t->entries[i - 1];
    e->deleted = true;
    e->key = NONE_VAL;
    e->val = NONE_VAL;
    t->count--;
    return true;
}

ObjDict *dict_new(void) {
    ObjDict *d = gc_alloc(sizeof(ObjDict), O_DICT);
    table_init(&d->t);
    return d;
}

/* ---------------- ambientes ---------------- */

ObjEnv *env_new(ObjEnv *parent) {
    ObjEnv *e = gc_alloc(sizeof(ObjEnv), O_ENV);
    table_init(&e->t);
    e->t.inline_buf = e->slots;
    e->parent = parent;
    return e;
}

bool env_get(ObjEnv *e, ObjStr *name, Value *out) {
    for (; e; e = e->parent)
        if (table_get_str(&e->t, name, out)) return true;
    return false;
}

void env_set(ObjEnv *e, ObjStr *name, Value v) {
    table_set(&e->t, OBJ_VAL(name), v);
}

/* ---------------- outros objetos ---------------- */

ObjNative *native_new(const char *name, NativeFn fn, int tag) {
    ObjNative *n = gc_alloc(sizeof(ObjNative), O_NATIVE);
    n->name = name;
    n->fn = fn;
    n->type_tag = tag;
    return n;
}

ObjBound *bound_new(Value self, Value fn) {
    ObjBound *b = gc_alloc(sizeof(ObjBound), O_BOUND);
    b->self = self;
    b->fn = fn;
    return b;
}

ObjInstance *instance_new(ObjClass *cls) {
    ObjInstance *i = gc_alloc(sizeof(ObjInstance), O_INSTANCE);
    i->cls = cls;
    i->attrs = dict_new();
    return i;
}

ObjClass *class_new(ObjStr *name, ObjEnv *env) {
    ObjClass *c = gc_alloc(sizeof(ObjClass), O_CLASS);
    c->name = name;
    c->env = env;
    c->mro = list_new(4);
    list_push(c->mro, OBJ_VAL(c));
    return c;
}
