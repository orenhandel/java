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
#include <sys/types.h>

// Make it more portable by avoiding some GNU-specific features where possible
extern char **environ;

// --- Utility: safe strdup with error handling ---
static char* sdup(const char* s) { 
    if (!s) return NULL;
    char* result = malloc(strlen(s) + 1);
    if (result) strcpy(result, s);
    return result;
}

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
    size_t cap = 16; int c = 0; 
    char** out = malloc(cap * sizeof(char*));
    if (!out) { *outc = 0; return NULL; }
    
    const char* p = s; 
    while (*p) {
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
            if (!tmp) { free(out); *outc = 0; return NULL; }
            out = tmp;
        }
        out[c++] = sdup(buf);
    }
    *outc = c; return out;
}

static bool starts_with(const char* s, const char* pfx){ 
    return s && pfx && strncmp(s,pfx,strlen(pfx))==0; 
}

// Extract key for conflict grouping: -Xmx / -Xms / -XX:Key / -Dprop / -javaagent (special)
static const char* key_of(const char* arg) {
    if (starts_with(arg, "-Xmx")) return "-Xmx";
    if (starts_with(arg, "-Xms")) return "-Xms";
    if (starts_with(arg, "-Xss")) return "-Xss";  // stack size
    if (starts_with(arg, "-Xmn")) return "-Xmn";  // young generation size
    if (starts_with(arg, "-XX:")) {
        const char* eq = strchr(arg+4, '=');
        const char* plus_minus = (arg[4] == '+' || arg[4] == '-') ? arg + 5 : arg + 4;
        static char k[256];
        if (eq) {
            size_t len = (size_t)(eq - arg);
            if (len >= sizeof(k)) len = sizeof(k)-1;
            memcpy(k, arg, len); k[len]='\0';
            return k; // e.g. -XX:MaxRAMPercentage
        } else {
            // flags like -XX:+UseG1GC or -XX:-SomeFlag - normalize by removing +/-
            snprintf(k, sizeof(k), "-XX:%s", plus_minus);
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
    // Heuristic: contains JMX-related terms (case insensitive check would be better, but keeping simple)
    // Common JMX exporter patterns: jmx_prometheus, jmx-prometheus, prometheus-jmx, etc.
    return (strstr(p, "jmx") || strstr(p, "JMX")) && 
           (strstr(p, "prometheus") || strstr(p, "Prometheus") || strstr(p, "PROMETHEUS"));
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

static void free_vec(char** v){ 
    if(!v) return; 
    for (int i=0; v[i]; ++i) if (v[i]) free(v[i]); 
    free(v); 
}

// Build new argv with conflicts removed and SJO inserted before application args
static char** build_new_argv(const char* path, char* const argv[], char** sjo, int sjo_c) {
    // First, copy argv[0]
    int origc = 0; while (argv[origc]) origc++;
    // Reserve: orig args + sjo + NULL
    char** out = malloc((origc + sjo_c + 1) * sizeof(char*));
    if (!out) return NULL;
    
    int w = 0; out[w++] = sdup(argv[0]);

    // Find where application arguments start (after JVM options)
    int app_start = -1;
    for (int i = 1; i < origc; ++i) {
        const char* a = argv[i];
        // Application starts at -jar, main class name, or non-JVM option
        if (strcmp(a, "-jar") == 0 || 
            (!starts_with(a, "-") && app_start == -1)) {
            app_start = i;
            break;
        }
        // Skip paired options
        if (strcmp(a, "-cp")==0 || strcmp(a, "-classpath")==0 || strcmp(a, "--class-path")==0) {
            i++; // skip the value
        }
    }
    if (app_start == -1) app_start = origc; // No app args found, append at end

    // Copy JVM options (before app_start), removing conflicts
    for (int i = 1; i < app_start; ++i) {
        const char* a = argv[i];
        bool pair_with_next = (strcmp(a, "-cp")==0 || strcmp(a, "-classpath")==0 || strcmp(a, "--class-path")==0);
        if (is_conflict(a, sjo, sjo_c)) {
            if (pair_with_next) i++; // skip its value too
            continue; // drop
        }
        out[w++] = sdup(a);
        if (pair_with_next && i+1 < origc) out[w++] = sdup(argv[++i]);
    }

    // Insert SCALEOPS_JAVA_OPTS before application arguments
    for (int i = 0; i < sjo_c; i++) out[w++] = sdup(sjo[i]);

    // Copy remaining application arguments
    for (int i = app_start; i < origc; ++i) {
        out[w++] = sdup(argv[i]);
    }

    out[w] = NULL; return out;
}

// Core rewrite function used by exec/posix_spawn wrappers
static void maybe_rewrite_java(const char** path_io, char*** argv_io, char*** envp_io) {
    if (!is_java_exec(*path_io, *argv_io)) return;

    const char* sjo_env = getenv("SCALEOPS_JAVA_OPTS");
    if (!sjo_env || !*sjo_env) return; // nothing to do

    int sjo_c = 0;
    char** sjo = split_opts(sjo_env, &sjo_c);
    if (!sjo) return;

    // Build new argv with conflicts removed and SJO appended
    char** new_argv = build_new_argv(*path_io, *argv_io, sjo, sjo_c);
    if (!new_argv) {
        free_vec(sjo);
        return;
    }

    // Apply SCALEOPS_JAVA_OPTS via command line arguments only
    // Command line args take precedence over environment variables
    *argv_io = new_argv;
    
    // Optional debug output (uncomment for testing)
    fprintf(stderr, "SCALEOPS LD_PRELOAD: Rewritten Java command:\n");
    for (int i = 0; new_argv[i]; i++) {
        fprintf(stderr, "  argv[%d] = %s\n", i, new_argv[i]);
    }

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
    if (!real_execve) return -1;
    const char* p = path; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_execve(p, (char* const*)a, (char* const*)e);
}

int execvpe(const char* file, char* const argv[], char* const envp[]) {
    resolve_syms();
    if (!real_execvpe) return -1;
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
    if (!real_posix_spawn) return -1;
    const char* p = path; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_posix_spawn(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
}

int posix_spawnp(pid_t* pid, const char* file,
                 const posix_spawn_file_actions_t* file_actions,
                 const posix_spawnattr_t* attrp,
                 char* const argv[], char* const envp[]){
    resolve_syms();
    if (!real_posix_spawnp) return -1;
    const char* p = file; char** a = (char**)argv; char** e = (char**)envp;
    maybe_rewrite_java(&p, &a, &e);
    return real_posix_spawnp(pid, p, file_actions, attrp, (char* const*)a, (char* const*)e);
}
