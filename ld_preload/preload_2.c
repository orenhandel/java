#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

/* ===== Small helpers ===== */
static char* sdup(const char* s){ return s ? strdup(s) : NULL; }
static bool starts_with(const char* s, const char* pfx){ return s && pfx && strncmp(s,pfx,strlen(pfx))==0; }

/* Detect if target exec is a Java launcher */
static bool is_java_exec(const char* path, char* const argv[]) {
    const char* cand = NULL;
    if (path && *path) cand = path; else if (argv && argv[0]) cand = argv[0];
    if (!cand) return false;
    const char* base = strrchr(cand, '/'); base = base ? base + 1 : cand;
    if (!base) return false;
    if (!strcmp(base, "java") || !strcmp(base, "java8") || !strcmp(base, "java11") || !strcmp(base, "java17")) return true;
    size_t n = strlen(base);
    return (n >= 4 && strcmp(base + (n - 4), "java") == 0);
}

/* Split a shell-like string into argv tokens (supports simple quotes/escapes) */
static char** split_opts(const char* s, int* outc) {
    if (!s) { *outc = 0; return NULL; }
    size_t cap = 16; int c = 0;
    char** out = (char**)malloc(cap * sizeof(char*));
    const char* p = s;
    while (*p) {
        while (*p==' '||*p=='\t'||*p=='\n') p++;
        if (!*p) break;
        char buf[8192]; size_t bi = 0; bool in_s=false, in_d=false;
        while (*p && (in_s || in_d || !(*p==' '||*p=='\t'||*p=='\n'))) {
            if (*p=='\\' && p[1]) { if (bi+1 < sizeof(buf)) buf[bi++] = p[1]; p += 2; continue; }
            if (*p=='\'' && !in_d){ in_s = !in_s; p++; continue; }
            if (*p=='"'  && !in_s){ in_d = !in_d; p++; continue; }
            if (bi+1 >= sizeof(buf)) break;
            buf[bi++] = *p++;
        }
        buf[bi] = '\0';
        if (c + 1 >= (int)cap) { cap *= 2; out = (char**)realloc(out, cap * sizeof(char*)); }
        out[c++] = strdup(buf);
    }
    if (c + 1 >= (int)cap) { cap += 1; out = (char**)realloc(out, cap * sizeof(char*)); }
    out[c] = NULL;            /* NULL-terminate */
    *outc = c;
    return out;
}

static void free_vec(char** v){
    if(!v) return;
    for (int i=0; v[i]; ++i) free(v[i]);
    free(v);
}

/* Env clone + add/replace key=val (for the idempotence marker) */
static char** clone_env_plus(char* const envp[], const char* kv) {
    int n=0; for (char* const* e = envp ? envp : environ; e && *e; ++e) n++;
    char** out = (char**)malloc((n+2) * sizeof(char*)); /* +1 kv +1 NULL */
    int w = 0;
    const char* kv_eq = strchr(kv, '=');
    size_t kv_key_len = kv_eq ? (size_t)(kv_eq - kv) : strlen(kv);

    for (char* const* e = envp ? envp : environ; e && *e; ++e) {
        const char* eq = strchr(*e, '=');
        size_t key_len = eq ? (size_t)(eq - *e) : strlen(*e);
        if (kv_eq && key_len == kv_key_len && strncmp(*e, kv, kv_key_len) == 0) {
            out[w++] = sdup(kv); kv = NULL; /* replaced */
        } else {
            out[w++] = sdup(*e);
        }
    }
    if (kv) out[w++] = sdup(kv);
    out[w] = NULL;
    return out;
}

/* Agent detection */
static bool is_javaagent_tok(const char* arg){ return arg && starts_with(arg, "-javaagent:"); }

static bool argv_has_any_javaagent(char* const argv[]){
    if (!argv) return false;
    for (int i=0; argv[i]; ++i){
        if (is_javaagent_tok(argv[i])) return true;
    }
    return false;
}

/* env scan that ignores SCALEOPS_JAVA_OPTS and our marker */
static bool env_has_any_javaagent_excluding_sjo(char* const envp[]){
    char* const* e = envp ? envp : environ;
    for (; e && *e; ++e) {
        const char* eq = strchr(*e, '=');
        const char* val = eq ? eq + 1 : NULL;
        if (!eq || !val) continue;
        size_t key_len = (size_t)(eq - *e);
        if (key_len == strlen("SCALEOPS_JAVA_OPTS") &&
            strncmp(*e, "SCALEOPS_JAVA_OPTS", key_len) == 0) continue;
        if (key_len == strlen("SCALEOPS_JAVAOPTS_APPLIED") &&
            strncmp(*e, "SCALEOPS_JAVAOPTS_APPLIED", key_len) == 0) continue;
        if (strstr(val, "-javaagent:")) return true;
    }
    return false;
}

/* Filter SJO: keep only non-agent tokens */
static char** filter_non_agent(char** toks, int c, int* outc){
    if (!toks || c<=0){ *outc=0; return NULL; }
    int keep=0; for(int i=0;i<c;i++) if (!is_javaagent_tok(toks[i])) keep++;
    if (keep==0){ *outc=0; return NULL; }
    char** out = (char**)malloc((keep+1)*sizeof(char*));
    int w=0; for(int i=0;i<c;i++){
        if (!is_javaagent_tok(toks[i])) out[w++]=sdup(toks[i]);
    }
    out[w]=NULL; *outc=w; return out;
}

/* Append tokens to argv */
static char** append_tokens(char* const argv[], char** extra, int extra_c) {
    int origc = 0; while (argv[origc]) origc++;
    char** out = (char**)malloc((origc + extra_c + 1) * sizeof(char*));
    int w = 0;
    for (int i=0; i<origc; ++i) out[w++] = sdup(argv[i]);
    for (int i=0; i<extra_c; ++i) out[w++] = sdup(extra[i]);
    out[w] = NULL;
    return out;
}

/* ===== Core policy =====
 * - Only for Java launchers
 * - If SCALEOPS_JAVAOPTS_APPLIED=1 present -> skip (idempotence)
 * - Determine if an agent already exists (argv OR env EXCLUDING SJO)
 * - If agent exists: append ONLY non-agent tokens from SJO
 * - Else: append ALL tokens from SJO (including its agent)
 */
static bool maybe_rewrite_java(const char** path_io, char*** argv_io, char* const envp[]) {
    if (!is_java_exec(*path_io, *argv_io)) return false;

    const char* applied = getenv("SCALEOPS_JAVAOPTS_APPLIED");
    if (applied && strcmp(applied, "1") == 0) return false;

    const bool has_any_agent = argv_has_any_javaagent(*argv_io) ||
                               env_has_any_javaagent_excluding_sjo(envp);

    const char* sjo_env = getenv("SCALEOPS_JAVA_OPTS");
    if (!sjo_env || !*sjo_env) return false;

    int sjo_c = 0; char** sjo = split_opts(sjo_env, &sjo_c);
    if (!sjo || sjo_c == 0) { free_vec(sjo); return false; }

    char** to_append = NULL; int to_append_c = 0;

    if (has_any_agent) {
        to_append = filter_non_agent(sjo, sjo_c, &to_append_c);
    } else {
        to_append = (char**)malloc((sjo_c+1)*sizeof(char*));
        for(int i=0;i<sjo_c;i++) to_append[i]=sdup(sjo[i]);
        to_append[sjo_c]=NULL; to_append_c=sjo_c;
    }

    free_vec(sjo);

    if (!to_append || to_append_c==0) { free_vec(to_append); return false; }

    char** new_argv = append_tokens(*argv_io, to_append, to_append_c);
    *argv_io = new_argv;

    free_vec(to_append);
    return true;
}

/* ===== Real symbols ===== */
static int (*real_execve)(const char*, char* const[], char* const[]) = NULL;
static int (*real_execvpe)(const char*, char* const[], char* const[]) = NULL;
static int (*real_posix_spawn)(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*, char* const[], char* const[]) = NULL;
static int (*real_posix_spawnp)(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*, char* const[], char* const[]) = NULL;

static void resolve_syms(void) {
    if (!real_execve)      real_execve      = (int(*)(const char*,char* const[],char* const[])) dlsym(RTLD_NEXT, "execve");
    if (!real_execvpe)     real_execvpe     = (int(*)(const char*,char* const[],char* const[])) dlsym(RTLD_NEXT, "execvpe");
    if (!real_posix_spawn) real_posix_spawn = (int(*)(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[])) dlsym(RTLD_NEXT, "posix_spawn");
    if (!real_posix_spawnp)real_posix_spawnp= (int(*)(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[])) dlsym(RTLD_NEXT, "posix_spawnp");
}

/* Add the idempotence marker to child env */
static char** env_with_marker(char* const envp[]) {
    return clone_env_plus(envp, "SCALEOPS_JAVAOPTS_APPLIED=1");
}

/* ===== Interposed wrappers ===== */
int execve(const char* path, char* const argv[], char* const envp[]) {
    resolve_syms();
    const char* p = path; char** a = (char**)argv;
    bool changed = maybe_rewrite_java(&p, &a, (char* const*)envp);
    char** e = (char**)envp;
    if (changed) e = env_with_marker((char* const*)envp);
    if (real_execve) {
        int rc = real_execve(p, (char* const*)a, (char* const*)e);
        if (changed) free_vec(e);
        return rc;
    }
    if (changed) free_vec(e);
    errno = ENOSYS; return -1;
}

int execvpe(const char* file, char* const argv[], char* const envp[]) {
    resolve_syms();
    const char* p = file; char** a = (char**)argv;
    bool changed = maybe_rewrite_java(&p, &a, (char* const*)envp);
    char** e = (char**)envp;
    if (changed) e = env_with_marker((char* const*)envp);
    if (real_execvpe) {
        int rc = real_execvpe(p, (char* const*)a, (char* const*)e);
        if (changed) free_vec(e);
        return rc;
    }
    if (changed) free_vec(e);
    errno = ENOSYS; return -1;
}

int posix_spawn(pid_t* pid, const char* path,
                const posix_spawn_file_actions_t* file_actions,
                const posix_spawnattr_t* attrp,
                char* const argv[], char* const envp[]){
    resolve_syms();
    const char* p = path; char** a = (char**)argv;
    bool changed = maybe_rewrite_java(&p, &a, (char* const*)envp);
    char** e = (char**)envp;
    if (changed) e = env_with_marker((char* const*)envp);
    if (real_posix_spawn) {
        int rc = real_posix_spawn(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
        if (changed) free_vec(e);
        return rc;
    }
    if (changed) free_vec(e);
    errno = ENOSYS; return -1;
}

int posix_spawnp(pid_t* pid, const char* file,
                 const posix_spawn_file_actions_t* file_actions,
                 const posix_spawnattr_t* attrp,
                 char* const argv[], char* const envp[]){
    resolve_syms();
    const char* p = file; char** a = (char**)argv;
    bool changed = maybe_rewrite_java(&p, &a, (char* const*)envp);
    char** e = (char**)envp;
    if (changed) e = env_with_marker((char* const*)envp);
    if (real_posix_spawnp) {
        int rc = real_posix_spawnp(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
        if (changed) free_vec(e);
        return rc;
    }
    if (changed) free_vec(e);
    errno = ENOSYS; return -1;
}
