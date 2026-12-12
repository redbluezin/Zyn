/* =====================================================
 * ZYN em C — cabeçalho principal
 * ===================================================== */

#ifndef ZYN_H
#define ZYN_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <setjmp.h>

#define ZYN_VERSION "1.0-c"

/* ---------------- valores ---------------- */

typedef enum { V_NONE, V_BOOL, V_INT, V_FLOAT, V_OBJ, V_ALL, V_MISSING } VKind;

typedef struct Obj Obj;

typedef struct {
    uint8_t k;
    union { bool b; int64_t i; double f; Obj *o; } as;
} Value;

typedef enum {
    O_STR, O_LIST, O_DICT, O_ENV, O_FUNC, O_NATIVE, O_BOUND, O_CLASS,
    O_INSTANCE, O_BLOCK, O_EVENT, O_MODULE, O_FILE, O_SELECTION,
    O_SUPER, O_RANGE, O_SOCKET
} OKind;

struct Obj {
    Obj *next;
    uint8_t kind;
    uint8_t marked;
    uint8_t permanent;
    uint32_t size;
};

typedef struct {
    Obj h;
    uint32_t hash;
    uint32_t len;
    char chars[];
} ObjStr;

typedef struct {
    Obj h;
    Value *items;
    int64_t len, cap;
} ObjList;

typedef struct {
    Value key, val;
    uint32_t hash;
    bool deleted;
} DictEntry;

typedef struct {
    DictEntry *entries;
    int32_t *index;       /* posição+1 em entries; 0 = vazio */
    int64_t count;        /* entradas vivas */
    int64_t used;         /* entradas ocupadas (vivas + apagadas) */
    int64_t cap;          /* capacidade de entries */
    int64_t icap;         /* tamanho do índice (potência de 2) */
    DictEntry *inline_buf; /* espaço embutido no objeto (sem malloc) */
} Table;

typedef struct {
    Obj h;
    Table t;
} ObjDict;

#define ENV_INLINE 4

typedef struct ObjEnv {
    Obj h;
    Table t;
    struct ObjEnv *parent;
    struct ObjEnv *stack_next;   /* ambientes que vivem na pilha do C */
    DictEntry slots[ENV_INLINE];
} ObjEnv;

struct Node;

typedef struct {
    Obj h;
    ObjStr *name;
    int nparams;
    ObjStr **pnames;
    bool *kwonly;
    ObjList *defaults;     /* V_MISSING = sem padrão */
    ObjStr *star, *dstar;
    struct Node *body;     /* N_BLOCK */
    ObjEnv *closure;
} ObjFunc;

typedef Value (*NativeFn)(int argc, Value *argv, ObjDict *kw);

typedef struct {
    Obj h;
    const char *name;
    NativeFn fn;
    int type_tag;          /* >=0 quando representa um tipo (int, str...) */
} ObjNative;

typedef struct {
    Obj h;
    Value self, fn;
} ObjBound;

typedef struct ObjClass {
    Obj h;
    ObjStr *name;
    ObjEnv *env;
    ObjList *mro;
} ObjClass;

typedef struct {
    Obj h;
    ObjClass *cls;
    ObjDict *attrs;
    uint8_t hooks;         /* bits: 1 = __Get__ ativo, 2 = __Set__ ativo */
} ObjInstance;

typedef struct {
    Obj h;
    struct Node *block;
    ObjEnv *env;
} ObjBlock;   /* também usado para eventos */

typedef struct {
    Obj h;
    ObjStr *name;
    ObjEnv *env;
} ObjModule;

typedef struct {
    Obj h;
    FILE *fp;
    ObjStr *path;
} ObjFile;

typedef struct {
    Obj h;
    Value container;
} ObjSelection;

typedef struct {
    Obj h;
    ObjClass *cls;
    ObjInstance *inst;
} ObjSuper;

typedef struct {
    Obj h;
    int64_t start, stop, step;
} ObjRange;

typedef struct {
    Obj h;
    int fd;
    void *ssl;   /* SSL*     (conexão TLS), ou NULL */
    void *ctx;   /* SSL_CTX* (só em servidor TLS ouvindo), ou NULL */
} ObjSocket;

/* tipos para isinstance / type */
enum {
    T_NONE, T_BOOL, T_INT, T_FLOAT, T_STR, T_LIST, T_DICT, T_FUNC,
    T_RANGE, T_FILE, T_SOCKET, T_COUNT
};

/* ---------------- construtores de valor ---------------- */

#define NONE_VAL   ((Value){V_NONE, {.i = 0}})
#define ALL_VAL    ((Value){V_ALL, {.i = 0}})
#define MISSING_VAL ((Value){V_MISSING, {.i = 0}})
#define BOOL_VAL(x)  ((Value){V_BOOL, {.b = (x)}})
#define INT_VAL(x)   ((Value){V_INT, {.i = (x)}})
#define FLOAT_VAL(x) ((Value){V_FLOAT, {.f = (x)}})
#define OBJ_VAL(x)   ((Value){V_OBJ, {.o = (Obj *)(x)}})

#define IS_OBJ(v, kd) ((v).k == V_OBJ && (v).as.o->kind == (kd))
#define AS_STR(v)   ((ObjStr *)(v).as.o)
#define AS_LIST(v)  ((ObjList *)(v).as.o)
#define AS_DICT(v)  ((ObjDict *)(v).as.o)
#define AS_INST(v)  ((ObjInstance *)(v).as.o)
#define AS_CLASS(v) ((ObjClass *)(v).as.o)

/* ---------------- AST ---------------- */

typedef enum {
    N_LIT, N_NAME, N_LIST, N_DICT, N_PAIR, N_FSTR, N_FMT, N_INDEX,
    N_ATTR, N_CALL, N_UNARY, N_BINARY, N_BLOCK, N_SPREAD, N_SPREAD2,
    N_GROUP,
    S_EXPR, S_ASSIGN, S_UPDATE, S_CONTEXT
} NKind;

typedef enum {
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_FDIV, OP_MOD, OP_POW,
    OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE, OP_IN, OP_NOTIN,
    OP_AND, OP_OR, OP_NOT, OP_NEG, OP_POS
} OpKind;

typedef enum {
    SP_NONE, SP_FN, SP_CLASS, SP_EVENT, SP_IF, SP_WHILE, SP_FOR,
    SP_RETURN, SP_BREAK, SP_CONTINUE, SP_RAISE, SP_TRY, SP_GLOBALS,
    SP_LOCALS, SP_ZYN
} Special;

typedef struct Node {
    uint8_t kind;
    uint8_t op;
    uint8_t special;
    int line;
    const char *file;
    Value lit;
    ObjStr *name;
    struct Node *a, *b;
    struct Node **items;
    int count;
} Node;

/* ---------------- estado global ---------------- */

typedef struct { const char *file; int line; } Loc;

#define MAX_DEPTH 20000

typedef struct TryFrame {
    jmp_buf buf;
    struct TryFrame *prev;
    int depth;
    struct ObjEnv *envs;
} TryFrame;

extern TryFrame *g_try;
extern Value g_exc;          /* exceção em voo */
extern Value g_ret;          /* valor de return em voo */
extern Loc g_stack[MAX_DEPTH + 2];
extern int g_depth;
extern ObjEnv *g_stack_envs;
extern Loc g_trace[64];
extern int g_trace_len;
extern ObjEnv *g_builtins;
extern ObjDict *g_modules;
extern ObjDict *g_type_methods[T_COUNT];

/* classes de exceção embutidas */
extern ObjClass *EXC_Exception, *EXC_ZynError, *EXC_ValueError,
    *EXC_TypeError, *EXC_ZeroDivisionError, *EXC_IndexError,
    *EXC_KeyError, *EXC_NameError, *EXC_AttributeError, *EXC_IOError,
    *EXC_RecursionError, *EXC_OverflowError, *EXC_SyntaxError;

/* ---------------- object.c ---------------- */

void gc_init(void *stack_base);
void *gc_alloc(size_t size, OKind kind);
void gc_collect(void);
void gc_root(Value *v);

ObjStr *str_new(const char *s, size_t len);
ObjStr *str_c(const char *s);
ObjStr *intern(const char *s, size_t len);
ObjStr *intern_c(const char *s);
uint32_t hash_bytes(const char *s, size_t len);

ObjList *list_new(int64_t cap);
void list_push(ObjList *l, Value v);

ObjDict *dict_new(void);
void table_init(Table *t);
void table_free(Table *t);
bool table_get(Table *t, Value key, Value *out);
void table_set(Table *t, Value key, Value val);
bool table_del(Table *t, Value key);
void table_clear(Table *t);
bool table_get_str(Table *t, ObjStr *key, Value *out);

ObjEnv *env_new(ObjEnv *parent);
bool env_get(ObjEnv *e, ObjStr *name, Value *out);
void env_set(ObjEnv *e, ObjStr *name, Value v);

ObjNative *native_new(const char *name, NativeFn fn, int tag);
ObjBound *bound_new(Value self, Value fn);
ObjInstance *instance_new(ObjClass *cls);
ObjClass *class_new(ObjStr *name, ObjEnv *env);

uint32_t value_hash(Value v);
bool values_equal(Value a, Value b);

/* ---------------- parse.c ---------------- */

Node *parse_program(const char *src, const char *file);
const char *path_keep(const char *s);

/* ---------------- interp.c ---------------- */

typedef enum { ST_OK, ST_RETURN, ST_BREAK, ST_CONTINUE } Status;

Value eval(Node *n, ObjEnv *env);
Status exec_block(Node *block, ObjEnv *env);
Value call_value(Value f, int argc, Value *argv, ObjDict *kw);
Value get_attr(Value obj, ObjStr *name);
void set_attr(Value obj, ObjStr *name, Value v);
bool find_member(ObjInstance *inst, ObjStr *name, Value *out);
bool class_lookup(ObjClass *cls, ObjStr *name, Value *out);
Value instantiate(ObjClass *cls, int argc, Value *argv, ObjDict *kw);
bool is_instance(Value v, Value type);
bool truthy(Value v);
Value binary_op(int op, Value a, Value b);
Value index_get(Value obj, Value idx);
void index_set(Value obj, Value idx, Value v);
ObjList *to_list(Value v);
int64_t value_len(Value v);
void run_source(const char *src, const char *file, ObjEnv *env);
bool run_source_ok(const char *src, const char *file, ObjEnv *env);
ObjEnv *new_runtime(const char *file);

_Noreturn void zyn_throw(Value exc);
_Noreturn void zyn_error(ObjClass *cls, const char *fmt, ...);

/* ---------------- builtins.c ---------------- */

void builtins_init(void);
void register_method(int tag, const char *name, NativeFn fn);
void tls_release(ObjSocket *s);   /* libera SSL/SSL_CTX (stdlib.c) */

/* ---------------- stdlib.c (json, time, socket embutidos) ---------------- */

Value builtin_module(ObjStr *name);   /* NONE_VAL se não existir */
ObjStr *to_str(Value v);
ObjStr *to_repr(Value v);
const char *type_name(Value v);
void exc_message(Value exc, char *buf, size_t size);
ObjStr *format_spec(Value v, ObjStr *spec);
void print_trace(Value exc);

/* buffer de texto */
typedef struct { char *data; size_t len, cap; } SB;
void sb_init(SB *b);
void sb_add(SB *b, const char *s, size_t n);
void sb_adds(SB *b, const char *s);
void sb_addc(SB *b, char c);
ObjStr *sb_finish(SB *b);

#endif
