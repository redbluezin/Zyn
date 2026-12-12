/* =====================================================
 * Programa principal: roda arquivos ou abre o REPL
 * ===================================================== */

#include "zyn.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

extern bool run_source_ok(const char *src, const char *file, ObjEnv *env);
extern char *zyn_read_file(const char *path);

typedef struct { int argc; char **argv; int result; } Args;

/* quantos ( [ { ainda estão abertos, ignorando textos e comentários */
static int open_depth(const char *s) {
    int depth = 0;
    char q = 0;
    for (; *s; s++) {
        if (q) {
            if (*s == '\\' && s[1]) s++;
            else if (*s == q || *s == '\n') q = 0;
        } else if (*s == '"' || *s == '\'') q = *s;
        else if (*s == '#') { while (*s && *s != '\n') s++; if (!*s) break; }
        else if (*s == '(' || *s == '[' || *s == '{') depth++;
        else if (*s == ')' || *s == ']' || *s == '}') depth--;
    }
    return depth;
}

static void repl(void) {
    ObjEnv *env = new_runtime(NULL);
    printf("Zyn %s (em C)\nDigite exit para sair.\n", ZYN_VERSION);

    SB buf;
    sb_init(&buf);
    char line[4096];
    while (1) {
        fputs(buf.len ? "...  " : "zyn> ", stdout);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) { putchar('\n'); break; }
        if (!buf.len && strncmp(line, "exit", 4) == 0 && (line[4] == '\n' || !line[4])) break;
        sb_adds(&buf, line);
        if (open_depth(buf.data) > 0) continue;
        run_source_ok(buf.data, "<repl>", env);
        fflush(stdout);
        buf.len = 0;
        buf.data[0] = 0;
    }
    free(buf.data);
}

static void *zyn_main(void *p) {
    Args *a = p;
    gc_init(__builtin_frame_address(0));

    if (a->argc < 2) {
        repl();
        a->result = 0;
        return NULL;
    }

    if (!strcmp(a->argv[1], "--version") || !strcmp(a->argv[1], "-v")) {
        printf("Zyn %s\n", ZYN_VERSION);
        a->result = 0;
        return NULL;
    }

    char *src = zyn_read_file(a->argv[1]);
    if (!src) {
        fprintf(stderr, "Zyn: não consegui abrir '%s'\n", a->argv[1]);
        a->result = 1;
        return NULL;
    }
    ObjEnv *env = new_runtime(a->argv[1]);
    bool ok = run_source_ok(src, a->argv[1], env);
    fflush(stdout);
    a->result = ok ? 0 : 1;
    return NULL;
}

int main(int argc, char **argv) {
    /* o interpretador roda numa thread com pilha grande (1 GB),
       para aguentar recursão profunda */
    Args a = {argc, argv, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, (size_t)1 << 30);
    pthread_t t;
    if (pthread_create(&t, &attr, zyn_main, &a) != 0) {
        zyn_main(&a);
        return a.result;
    }
    pthread_join(t, NULL);
    return a.result;
}
