#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

// --- Utility: safe strdup ---
static char* sdup(const char* s){ return s ? strdup(s) : NULL; }

// --- Detect if target exec is a Java launcher ---
static bool is_java_exec(const char* path, char* const argv[]) {
    const char* cand = NULL;
    if (path && *path) cand = path; else if (argv && argv[0]) cand = argv[0];
    if (!cand) return false;
    const char* base = strrchr(cand, '/');
    base = base ? base + 1 : cand;
    // Common java launchers (ignore javac, jcmd, etc.)
    if (strcmp(base, "java") == 0 || strcmp(base, "java8") == 0 || strcmp(base, "java11") == 0 || strcmp(base, "java17") == 0)
        return true;
    // Heuristic: ends with "java"
    size_t n = strlen(base);
    if (n >= 4 && strcmp(base + (n - 4), "java") == 0) return true;
    return false;
}

// --- Split a shell-like string into argv tokens (supports simple quotes) ---
static char** split_opts(const char* s, int* outc) {
    if (!s) { *outc = 0; return NULL; }
    size_t cap = 16; int c = 0; char** out = malloc(cap * sizeof(char*));
    const char* p = s; while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        char buf[8192]; size_t bi = 0; bool in_s=false, in_d=false;
        while (*p && (in_s || in_d || !(*p==' '||*p=='\t'||*p=='\n'))) {
            if (*p=='\\' && p[1]) { buf[bi++] = p[1]; p += 2; continue; }
            if (*p=='\'' && !in_d) { in_s = !in_s; p++; continue; }
            if (*p=='"' && !in_s) { in_d = !in_d; p++; continue; }
            buf[bi++] = *p++;
            if (bi+1 >= sizeof(buf)) break;
        }
        buf[bi] = '\0';
        if (c >= (int)cap) { 
            cap *= 2; 
            char** tmp = realloc(out, cap * sizeof(char*));
            if (!tmp) {
                // Free what we have and return error
                for(int i = 0; i < c; i++) free(out[i]);
                free(out);
                *outc = 0;
                return NULL;
            }
            out = tmp;
        }
        out[c++] = strdup(buf);
    }
    // Critical fix: NULL terminate the array for free_vec()
    if (c < (int)cap) {
        out[c] = NULL;
    } else {
        char** tmp = realloc(out, (cap + 1) * sizeof(char*));
        if (!tmp) {
            // Free what we have and return error
            for(int i = 0; i < c; i++) free(out[i]);
            free(out);
            *outc = 0;
            return NULL;
        }
        out = tmp;
        out[c] = NULL;
    }
    *outc = c; return out;
}

static bool starts_with(const char* s, const char* pfx){ return s && pfx && strncmp(s,pfx,strlen(pfx))==0; }

// Extract key for conflict grouping: -Xmx / -Xms / -XX:Key / -Dprop / -javaagent (special)
static const char* key_of(const char* arg) {
    if (starts_with(arg, "-Xmx")) return "-Xmx";
    if (starts_with(arg, "-Xms")) return "-Xms";
    if (starts_with(arg, "-XX:")) {
        const char* eq = strchr(arg+4, '=');
        static char k[256];
        if (eq) {
            size_t len = (size_t)(eq - arg);
            if (len >= sizeof(k)) len = sizeof(k)-1;
            memcpy(k, arg, len); k[len]='\0';
            return k; // e.g. -XX:MaxRAMPercentage
        } else {
            // flags like -XX:+UseG1GC or -XX:-SomeFlag
            const char* end = arg + strlen(arg);
            size_t len = (size_t)(end - arg);
            if (len >= sizeof(k)) len = sizeof(k)-1;
            memcpy(k, arg, len); k[len]='\0';
            return k;
        }
    }
    if (starts_with(arg, "-D")) {
        const char* eq = strchr(arg+2, '=');
        static char dk[256];
        if (!eq) return arg; // odd, keep whole
        size_t len = (size_t)(eq - arg); // up to =
        if (len >= sizeof(dk)) len = sizeof(dk)-1;
        memcpy(dk, arg, len); dk[len]='\0'; // -Dprop
        return dk;
    }
    if (starts_with(arg, "-javaagent:")) return "-javaagent";
    return NULL;
}

static bool is_jmx_prom_agent(const char* arg){
    if (!starts_with(arg, "-javaagent:")) return false;
    const char* p = arg + strlen("-javaagent:");
    // Heuristic: contains both "jmx" and "prometheus"
    return (strstr(p, "jmx") && strstr(p, "prometheus"));
}

// Does 'a' conflict with key coming from SCALEOPS_JAVA_OPTS ?
static bool is_conflict(const char* a, char** sjo, int sjo_c) {
    const char* k = key_of(a);
    if (!k) return false;
    for (int i=0;i<sjo_c;i++){
        const char* kb = key_of(sjo[i]);
        if (!kb) continue;
        // Special rule: for javaagent, only conflict if it's a JMX prometheus agent, we keep the one from SJO
        if (strcmp(k, "-javaagent") == 0 && strcmp(kb, "-javaagent") == 0){
            if (is_jmx_prom_agent(a)) return true; // remove external JMX agents
            continue; // non-JMX agents don't conflict
        }
        if (strcmp(k, kb) == 0) return true; // same key -> conflict
    }
    return false;
}

// Rewrite JAVA_TOOL_OPTIONS-like env vars: remove conflicts & extra JMX agents
static char* join_tokens(char** toks, int c){
    size_t len=0; for(int i=0;i<c;i++) len += strlen(toks[i]) + 1;
    char* out = malloc(len+1); out[0]='\0';
    for(int i=0;i<c;i++){ strcat(out, toks[i]); if(i+1<c) strcat(out, " "); }
    return out;
}

static void free_vec(char** v){ if(!v) return; for (int i=0; v[i]; ++i) free(v[i]); free(v); }

static void rewrite_env_option_var(char*** envp_io, const char* name, char** sjo, int sjo_c){
    if(!*envp_io) return; size_t nlen=strlen(name);
    for(char** e=*envp_io; *e; ++e){
        if (strncmp(*e, name, nlen)==0 && (*e)[nlen]=='='){
            const char* val = (*e) + nlen + 1;
            int ec=0; char** etoks = split_opts(val, &ec);
            // Filter: drop conflicts vs SJO and drop JMX prometheus agents
            int w=0; for(int i=0;i<ec;i++){
                const char* a = etoks[i];
                if (is_jmx_prom_agent(a)) continue; // enforce single JMX exporter
                if (is_conflict(a, sjo, sjo_c)) continue; // SJO wins
                etoks[w++] = etoks[i];
            }
            // Rebuild var
            char* joined = (w>0) ? join_tokens(etoks, w) : strdup("");
            size_t newlen = nlen + 1 + strlen(joined) + 1;
            char* nv = malloc(newlen);
            snprintf(nv, newlen, "%s=%s", name, joined);
            free(*e); *e = nv; free(joined);
            // free only tokens we dropped copies of? They are reused; free_vec later
            free_vec(etoks);
            break;
        }
    }
}

static char** clone_env(char* const envp[]){
    int n=0; for (char* const* e=envp?envp:environ; e && *e; ++e) n++;
    char** out = malloc((n+1)*sizeof(char*)); int w=0;
    for (char* const* e=envp?envp:environ; e && *e; ++e) out[w++]=strdup(*e);
    out[w]=NULL; return out;
}

// Build new argv with conflicts removed and SJO appended
static char** build_new_argv(const char* path, char* const argv[], char** sjo, int sjo_c) {
    // First, copy argv[0]
    int origc = 0; while (argv[origc]) origc++;
    // Reserve: orig args + sjo + NULL
    char** out = malloc((origc + sjo_c + 1) * sizeof(char*));
    int w = 0; out[w++] = sdup(argv[0]);

    // Iterate original args, drop conflicting entries; preserve paired args like -cp <path>
    for (int i=1; i<origc; ++i) {
        const char* a = argv[i];
        // Handle options that take the next token as value; we preserve these as-is if not conflicting
        bool pair_with_next = (strcmp(a, "-cp")==0 || strcmp(a, "-classpath")==0 || strcmp(a, "--class-path")==0);
        if (is_conflict(a, sjo, sjo_c)) {
            if (pair_with_next) i++; // skip its value too
            continue; // drop
        }
        // Do not block non-JMX -javaagent
        out[w++] = sdup(a);
        if (pair_with_next && i+1 < origc) out[w++] = sdup(argv[++i]);
    }

    // Append SJO tokens (after removing internal duplicates; last one wins is not needed since originals removed)
    for (int i=0;i<sjo_c;i++) out[w++] = sdup(sjo[i]);

    out[w] = NULL; return out;
}

// Core rewrite function used by exec/posix_spawn wrappers
static void maybe_rewrite_java(const char** path_io, char*** argv_io, char*** envp_io) {
    if (!is_java_exec(*path_io, *argv_io)) return;

    const char* sjo_env = getenv("SCALEOPS_JAVA_OPTS");
    if (!sjo_env || !*sjo_env) return; // nothing to do

    int sjo_c = 0;
    char** sjo = split_opts(sjo_env, &sjo_c);

    // Build new argv with conflicts removed and SJO appended
    char** new_argv = build_new_argv(*path_io, *argv_io, sjo, sjo_c);

    // Keep env vars, but rewrite option providers to avoid conflicts & extra JMX agents
    char** new_envp = clone_env(*envp_io ? *envp_io : environ);
    rewrite_env_option_var(&new_envp, "JAVA_TOOL_OPTIONS", sjo, sjo_c);
    rewrite_env_option_var(&new_envp, "JDK_JAVA_OPTIONS", sjo, sjo_c);
    rewrite_env_option_var(&new_envp, "_JAVA_OPTIONS", sjo, sjo_c);

    // ✅ Apply both rewrites
    *argv_io = new_argv;
    *envp_io = new_envp;

    free_vec(sjo);
}

// --- Real function pointers ---
static int (*real_execve)(const char*, char* const[], char* const[]) = NULL;
static int (*real_execvpe)(const char*, char* const[], char* const[]) = NULL;
static int (*real_posix_spawn)(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*, char* const[], char* const[]) = NULL;
static int (*real_posix_spawnp)(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*, char* const[], char* const[]) = NULL;

static void resolve_syms(void) {
    if (!real_execve) real_execve = dlsym(RTLD_NEXT, "execve");
    if (!real_execvpe) real_execvpe = dlsym(RTLD_NEXT, "execvpe");
    if (!real_posix_spawn) real_posix_spawn = dlsym(RTLD_NEXT, "posix_spawn");
    if (!real_posix_spawnp) real_posix_spawnp = dlsym(RTLD_NEXT, "posix_spawnp");
}

// --- exec wrappers ---
int execve(const char* path, char* const argv[], char* const envp[]) {
    resolve_syms();
    if (!real_execve) {
        errno = ENOSYS;
        return -1;
    }
    if (!path || !argv) {
        errno = EINVAL;
        return -1;
    }
    const char* p = path; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_execve(p, (char* const*)a, (char* const*)e);
}

int execvpe(const char* file, char* const argv[], char* const envp[]) {
    resolve_syms();
    if (!real_execvpe) {
        errno = ENOSYS;
        return -1;
    }
    if (!file || !argv) {
        errno = EINVAL;
        return -1;
    }
    const char* p = file; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_execvpe(p, (char* const*)a, (char* const*)e);
}

// --- posix_spawn wrappers (used by some entrypoints) ---
int posix_spawn(pid_t* pid, const char* path,
                const posix_spawn_file_actions_t* file_actions,
                const posix_spawnattr_t* attrp,
                char* const argv[], char* const envp[]){
    resolve_syms();
    const char* p = path; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_posix_spawn(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
}

int posix_spawnp(pid_t* pid, const char* file,
                 const posix_spawn_file_actions_t* file_actions,
                 const posix_spawnattr_t* attrp,
                 char* const argv[], char* const envp[]){
    resolve_syms();
    const char* p = file; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_posix_spawnp(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
}