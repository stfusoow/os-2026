#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <semaphore.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ARENA_SIZE (256UL * 1024 * 1024)

static char *g_arena;
static size_t g_arena_used;
static char **g_envp;

static size_t slen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void out_raw(int fd, const char *s, size_t n) {
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        s += w;
        n -= (size_t)w;
    }
}

static void die(const char *msg) {
    out_raw(2, msg, slen(msg));
    out_raw(2, "\n", 1);
    _exit(2);
}

static void *xalloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!g_arena) {
        void *p = mmap(NULL, ARENA_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) die("mmap не удался");
        g_arena = p;
    }
    if (g_arena_used + n > ARENA_SIZE) die("нет памяти");
    void *r = g_arena + g_arena_used;
    g_arena_used += n;
    return r;
}

static void mcopy(void *d, const void *s, size_t n) {
    char *a = d;
    const char *b = s;
    while (n--) *a++ = *b++;
}

static void *xgrow(void *old, size_t oldb, size_t newb) {
    void *r = xalloc(newb);
    if (old) mcopy(r, old, oldb);
    return r;
}

static char *xstrdup(const char *s) {
    size_t n = slen(s);
    char *r = xalloc(n + 1);
    mcopy(r, s, n + 1);
    return r;
}

static int seq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static void lower_inplace(char *s) {
    for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

static char *trim(char *s) {
    while (*s && is_space(*s)) s++;
    char *e = s + slen(s);
    while (e > s && is_space(e[-1])) *--e = '\0';
    return s;
}

typedef struct { char d[4096]; size_t n; } Buf;

static void bc(Buf *b, char c) {
    if (b->n < sizeof b->d - 1) b->d[b->n++] = c;
}

static void bs(Buf *b, const char *s) {
    while (*s) bc(b, *s++);
}

static void bi(Buf *b, long v) {
    char t[24];
    int n = 0;
    unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;
    if (v < 0) bc(b, '-');
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) bc(b, t[--n]);
}

static void bpad(Buf *b, const char *s, size_t w) {
    size_t l = slen(s);
    bs(b, s);
    while (l++ < w) bc(b, ' ');
}

static void bsec(Buf *b, double t, size_t w) {
    long ms = (long)(t * 1000.0 + 0.5);
    if (ms < 0) ms = 0;
    char tmp[40], rev[24];
    size_t n = 0;
    int r = 0;
    long s = ms / 1000;
    do { rev[r++] = (char)('0' + s % 10); s /= 10; } while (s);
    while (r) tmp[n++] = rev[--r];
    tmp[n++] = '.';
    tmp[n++] = (char)('0' + (ms / 100) % 10);
    tmp[n++] = (char)('0' + (ms / 10) % 10);
    tmp[n++] = (char)('0' + ms % 10);
    for (size_t i = n; i < w; i++) bc(b, ' ');
    for (size_t i = 0; i < n; i++) bc(b, tmp[i]);
}

static void emit(int fd, Buf *b) {
    b->d[b->n++] = '\n';
    out_raw(fd, b->d, b->n);
}

static void say(int fd, ...) {
    Buf b;
    b.n = 0;
    va_list ap;
    va_start(ap, fd);
    const char *s;
    while ((s = va_arg(ap, const char *))) bs(&b, s);
    va_end(ap);
    emit(fd, &b);
}

static const char *num_s(long v) {
    static char t[24];
    Buf b;
    b.n = 0;
    bi(&b, v);
    size_t i;
    for (i = 0; i < b.n && i < 23; i++) t[i] = b.d[i];
    t[i] = '\0';
    return t;
}

typedef struct { int *a; int n, cap; } IntVec;
typedef struct { char **a; int n, cap; } StrVec;

static void iv_push(IntVec *v, int x) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 4;
        v->a = xgrow(v->a, (size_t)v->cap * sizeof(int), (size_t)nc * sizeof(int));
        v->cap = nc;
    }
    v->a[v->n++] = x;
}

static int iv_has(const IntVec *v, int x) {
    for (int i = 0; i < v->n; i++) if (v->a[i] == x) return 1;
    return 0;
}

static void sv_push(StrVec *v, char *s) {
    if (v->n == v->cap) {
        int nc = v->cap ? v->cap * 2 : 4;
        v->a = xgrow(v->a, (size_t)v->cap * sizeof(char *), (size_t)nc * sizeof(char *));
        v->cap = nc;
    }
    v->a[v->n++] = s;
}

static StrVec g_errs;

static void err(int line, ...) {
    Buf b;
    b.n = 0;
    if (line > 0) {
        bs(&b, "строка ");
        bi(&b, line);
        bs(&b, ": ");
    }
    va_list ap;
    va_start(ap, line);
    const char *s;
    while ((s = va_arg(ap, const char *))) bs(&b, s);
    va_end(ap);
    b.d[b.n] = '\0';
    sv_push(&g_errs, xstrdup(b.d));
}

static void split_list(const char *s, StrVec *out) {
    const char *p = s;
    while (*p) {
        while (*p && (*p == ',' || is_space(*p))) p++;
        const char *b = p;
        while (*p && *p != ',' && !is_space(*p)) p++;
        if (p > b) {
            size_t n = (size_t)(p - b);
            char *t = xalloc(n + 1);
            mcopy(t, b, n);
            t[n] = '\0';
            sv_push(out, t);
        }
    }
}

static int parse_int(const char *s, int *out) {
    if (!*s) return 0;
    int neg = 0;
    if (*s == '-' || *s == '+') { neg = (*s == '-'); s++; }
    if (!*s) return 0;
    long long v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (*s - '0');
        if (v > (long long)INT_MAX + 1) return 0;
    }
    if (neg) v = -v;
    if (v > INT_MAX || v < INT_MIN) return 0;
    *out = (int)v;
    return 1;
}

typedef struct {
    char *name;
    int capacity;
    sem_t sem;
} Semaphore;

typedef enum { ST_WAITING, ST_READY, ST_RUNNING, ST_DONE, ST_FAILED, ST_CANCELLED } State;

typedef struct {
    char *id;
    char *command;
    StrVec deps, sems;
    IntVec dep_idx, sem_idx, children;
    int pending;
    State state;
    pid_t pid;
    double started, finished;
    int exit_code;
} Job;

static int g_max_parallel = 0;
static Semaphore *g_sems = NULL; static int g_nsems = 0, g_sems_cap = 0;
static Job *g_jobs = NULL;       static int g_njobs = 0, g_jobs_cap = 0;

static int find_sem(const char *name) {
    for (int i = 0; i < g_nsems; i++) if (seq(g_sems[i].name, name)) return i;
    return -1;
}

static int find_job(const char *id) {
    for (int i = 0; i < g_njobs; i++) if (seq(g_jobs[i].id, id)) return i;
    return -1;
}

static int new_sem(const char *name) {
    if (g_nsems == g_sems_cap) {
        int nc = g_sems_cap ? g_sems_cap * 2 : 4;
        g_sems = xgrow(g_sems, (size_t)g_sems_cap * sizeof(Semaphore), (size_t)nc * sizeof(Semaphore));
        g_sems_cap = nc;
    }
    g_sems[g_nsems].name = xstrdup(name);
    return g_nsems++;
}

static int new_job(const char *id) {
    if (g_njobs == g_jobs_cap) {
        int nc = g_jobs_cap ? g_jobs_cap * 2 : 8;
        g_jobs = xgrow(g_jobs, (size_t)g_jobs_cap * sizeof(Job), (size_t)nc * sizeof(Job));
        g_jobs_cap = nc;
    }
    g_jobs[g_njobs].id = xstrdup(id);
    g_jobs[g_njobs].pid = -1;
    return g_njobs++;
}

static char *read_file(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return NULL; }
    size_t size = (size_t)st.st_size;
    char *buf = xalloc(size + 1);
    size_t got = 0;
    while (got < size) {
        ssize_t r = read(fd, buf + got, size - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return NULL;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';
    return buf;
}

static void parse_ini(const char *path) {
    char *data = read_file(path);
    if (!data) {
        err(0, "не удалось открыть файл: ", path, " (errno ", num_s(errno), ")", NULL);
        return;
    }

    enum { NONE, SCHED, SEM, JOB } kind = NONE;
    int cur = -1, line_no = 0;
    char *p = data;

    while (*p) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) { *p = '\0'; p++; }
        line_no++;

        char *t = trim(line);
        if (!*t || *t == ';' || *t == '#') continue;

        if (*t == '[') {
            size_t n = slen(t);
            if (t[n - 1] != ']') { err(line_no, "незакрытая секция", NULL); kind = NONE; continue; }
            t[n - 1] = '\0';
            char *inside = trim(t + 1);
            char *q = inside;
            while (*q && *q != ':' && !is_space(*q)) q++;
            char *name = q;
            char sep = *q;
            if (sep) *q = '\0';
            if (sep) {
                name = trim(q + 1);
                if (*name == ':') name = trim(name + 1);
            }
            char type[32];
            size_t k = 0;
            while (inside[k] && k < sizeof type - 1) { type[k] = inside[k]; k++; }
            type[k] = '\0';
            lower_inplace(type);

            if (seq(type, "scheduler")) {
                kind = SCHED;
            } else if (seq(type, "semaphore")) {
                kind = SEM;
                if (!*name) { err(line_no, "у семафора нет имени", NULL); kind = NONE; continue; }
                if (find_sem(name) >= 0) { err(line_no, "семафор '", name, "' определён повторно", NULL); kind = NONE; continue; }
                cur = new_sem(name);
            } else if (seq(type, "job")) {
                kind = JOB;
                if (!*name) { err(line_no, "у джобы нет идентификатора", NULL); kind = NONE; continue; }
                if (find_job(name) >= 0) { err(line_no, "джоба '", name, "' определена повторно", NULL); kind = NONE; continue; }
                cur = new_job(name);
            } else {
                err(line_no, "неизвестная секция '", type, "'", NULL);
                kind = NONE;
            }
            continue;
        }

        char *eq = t;
        while (*eq && *eq != '=') eq++;
        if (!*eq) { err(line_no, "ожидалось 'ключ = значение'", NULL); continue; }
        *eq = '\0';
        char *key = trim(t);
        char *val = trim(eq + 1);
        lower_inplace(key);

        if (kind == NONE) {
            err(line_no, "параметр вне секции или в неверной секции", NULL);
        } else if (kind == SCHED) {
            int v;
            if (seq(key, "max_parallel")) {
                if (!parse_int(val, &v) || v < 1) err(line_no, "max_parallel должен быть целым >= 1", NULL);
                else g_max_parallel = v;
            } else err(line_no, "неизвестный параметр '", key, "' в [scheduler]", NULL);
        } else if (kind == SEM) {
            int v;
            if (seq(key, "value") || seq(key, "count")) {
                if (!parse_int(val, &v) || v < 1) err(line_no, "степень семафора должна быть целым >= 1", NULL);
                else g_sems[cur].capacity = v;
            } else err(line_no, "неизвестный параметр '", key, "' в семафоре", NULL);
        } else {
            Job *j = &g_jobs[cur];
            if (seq(key, "command")) {
                j->command = xstrdup(val);
            } else if (seq(key, "depends") || seq(key, "deps") || seq(key, "after")) {
                j->deps.n = 0;
                split_list(val, &j->deps);
            } else if (seq(key, "semaphores") || seq(key, "semaphore") || seq(key, "sem")) {
                j->sems.n = 0;
                split_list(val, &j->sems);
            } else err(line_no, "неизвестный параметр '", key, "' в джобе", NULL);
        }
    }
}

static void validate(void) {
    const int n = g_njobs;
    if (n == 0) { if (!g_errs.n) err(0, "в конфиге нет ни одной джобы", NULL); return; }

    for (int i = 0; i < g_nsems; i++)
        if (g_sems[i].capacity < 1) err(0, "у семафора '", g_sems[i].name, "' не задан value >= 1", NULL);

    for (int i = 0; i < n; i++) {
        Job *j = &g_jobs[i];
        if (!j->command || !*j->command) err(0, "джоба '", j->id, "': не задан command", NULL);
        for (int k = 0; k < j->deps.n; k++) {
            int d = find_job(j->deps.a[k]);
            if (d < 0) { err(0, "джоба '", j->id, "': зависимость от неизвестной джобы '", j->deps.a[k], "'", NULL); continue; }
            if (d == i) { err(0, "джоба '", j->id, "': зависит сама от себя", NULL); continue; }
            if (!iv_has(&j->dep_idx, d)) iv_push(&j->dep_idx, d);
        }
        for (int k = 0; k < j->sems.n; k++) {
            int s = find_sem(j->sems.a[k]);
            if (s < 0) { err(0, "джоба '", j->id, "': неизвестный семафор '", j->sems.a[k], "'", NULL); continue; }
            if (!iv_has(&j->sem_idx, s)) iv_push(&j->sem_idx, s);
        }
    }
    if (g_errs.n) return;

    for (int i = 0; i < n; i++) {
        for (int k = 0; k < g_jobs[i].dep_idx.n; k++)
            iv_push(&g_jobs[g_jobs[i].dep_idx.a[k]].children, i);
        g_jobs[i].pending = g_jobs[i].dep_idx.n;
    }

    {
        int *indeg = xalloc((size_t)n * sizeof(int));
        int *queue = xalloc((size_t)n * sizeof(int));
        int qh = 0, qt = 0, seen = 0;
        for (int i = 0; i < n; i++) { indeg[i] = g_jobs[i].pending; if (!indeg[i]) queue[qt++] = i; }
        while (qh < qt) {
            int v = queue[qh++];
            seen++;
            for (int k = 0; k < g_jobs[v].children.n; k++) {
                int c = g_jobs[v].children.a[k];
                if (--indeg[c] == 0) queue[qt++] = c;
            }
        }
        if (seen != n) {
            Buf b;
            b.n = 0;
            bs(&b, "обнаружен цикл, затронутые джобы:");
            for (int i = 0; i < n; i++)
                if (indeg[i] > 0) { bc(&b, ' '); bs(&b, g_jobs[i].id); }
            b.d[b.n] = '\0';
            err(0, b.d, NULL);
        }
    }

    {
        char *vis = xalloc((size_t)n);
        int *queue = xalloc((size_t)n * sizeof(int));
        int qh = 0, qt = 0, cnt = 1;
        queue[qt++] = 0;
        vis[0] = 1;
        while (qh < qt) {
            int v = queue[qh++];
            for (int k = 0; k < g_jobs[v].dep_idx.n; k++) {
                int u = g_jobs[v].dep_idx.a[k];
                if (!vis[u]) { vis[u] = 1; cnt++; queue[qt++] = u; }
            }
            for (int k = 0; k < g_jobs[v].children.n; k++) {
                int u = g_jobs[v].children.a[k];
                if (!vis[u]) { vis[u] = 1; cnt++; queue[qt++] = u; }
            }
        }
        if (cnt != n) {
            Buf b;
            b.n = 0;
            bs(&b, "граф несвязный (больше одной компоненты), недостижимы из '");
            bs(&b, g_jobs[0].id);
            bs(&b, "':");
            for (int i = 0; i < n; i++)
                if (!vis[i]) { bc(&b, ' '); bs(&b, g_jobs[i].id); }
            b.d[b.n] = '\0';
            err(0, b.d, NULL);
        }
    }

    {
        int starts = 0, ends = 0;
        for (int i = 0; i < n; i++) {
            if (!g_jobs[i].dep_idx.n) starts++;
            if (!g_jobs[i].children.n) ends++;
        }
        if (!starts) err(0, "нет стартовых джоб (без зависимостей)", NULL);
        if (!ends) err(0, "нет завершающих джоб (от которых никто не зависит)", NULL);
    }
}

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static double now_sec(void) {
    static struct timespec t0;
    static int init = 0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (!init) { t0 = t; init = 1; }
    return (double)(t.tv_sec - t0.tv_sec) + (double)(t.tv_nsec - t0.tv_nsec) / 1e9;
}

static void log_begin(Buf *b) {
    b->n = 0;
    bc(b, '[');
    bsec(b, now_sec(), 7);
    bs(b, "s] ");
}

static int g_max_par = 1;
static int g_running = 0;
static int g_aborting = 0, g_failed = 0;

static int sem_try(sem_t *s) {
    int r;
    do { r = sem_trywait(s); } while (r < 0 && errno == EINTR);
    return r == 0;
}

static int acquire(const Job *j) {
    for (int k = 0; k < j->sem_idx.n; k++) {
        if (!sem_try(&g_sems[j->sem_idx.a[k]].sem)) {
            for (int m = 0; m < k; m++) sem_post(&g_sems[j->sem_idx.a[m]].sem);
            return 0;
        }
    }
    return 1;
}

static void release(const Job *j) {
    for (int k = 0; k < j->sem_idx.n; k++) sem_post(&g_sems[j->sem_idx.a[k]].sem);
}

static void abort_all(const char *why);
static void on_child_exit(pid_t pid, int st);

static void start_job(Job *j) {
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        release(j);
        Buf b;
        log_begin(&b);
        bs(&b, "job ");
        bs(&b, j->id);
        bs(&b, ": fork не удался: errno ");
        bi(&b, e);
        emit(1, &b);
        j->state = ST_FAILED;
        j->exit_code = -1;
        g_failed = 1;
        if (!g_aborting) abort_all("не удалось запустить джобу");
        return;
    }
    if (pid == 0) {
        setpgid(0, 0);
        char *av[4] = {"sh", "-c", j->command, NULL};
        execve("/bin/sh", av, g_envp);
        _exit(127);
    }
    setpgid(pid, pid);
    j->pid = pid;
    j->state = ST_RUNNING;
    j->started = now_sec();
    g_running++;

    Buf b;
    log_begin(&b);
    bs(&b, "START  job ");
    bs(&b, j->id);
    bs(&b, "  [выполняется ");
    bi(&b, g_running);
    bc(&b, '/');
    bi(&b, g_max_par);
    bc(&b, ']');
    if (j->sem_idx.n) bs(&b, "  семафоры:");
    for (int k = 0; k < j->sem_idx.n; k++) {
        Semaphore *s = &g_sems[j->sem_idx.a[k]];
        int value = 0;
        sem_getvalue(&s->sem, &value);
        bc(&b, ' ');
        bs(&b, s->name);
        bc(&b, '(');
        bi(&b, s->capacity - value);
        bc(&b, '/');
        bi(&b, s->capacity);
        bc(&b, ')');
    }
    emit(1, &b);
}

static void launch_ready(void) {
    for (int i = 0; i < g_njobs; i++) {
        if (g_running >= g_max_par) break;
        Job *j = &g_jobs[i];
        if (j->state != ST_READY || !acquire(j)) continue;
        start_job(j);
        if (g_aborting) break;
    }
}

static void on_child_exit(pid_t pid, int st) {
    Job *j = NULL;
    for (int i = 0; i < g_njobs; i++)
        if (g_jobs[i].pid == pid && g_jobs[i].state == ST_RUNNING) { j = &g_jobs[i]; break; }
    if (!j) return;

    g_running--;
    j->finished = now_sec();
    release(j);

    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    j->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);

    Buf b;
    if (g_aborting && !ok) {
        j->state = ST_CANCELLED;
        log_begin(&b);
        bs(&b, "CANCEL job ");
        bs(&b, j->id);
        bs(&b, " (прервана)");
        emit(1, &b);
        return;
    }
    if (ok) {
        j->state = ST_DONE;
        log_begin(&b);
        bs(&b, "DONE   job ");
        bs(&b, j->id);
        bs(&b, "  (");
        bsec(&b, j->finished - j->started, 0);
        bs(&b, "s)");
        emit(1, &b);
        for (int k = 0; k < j->children.n; k++) {
            Job *c = &g_jobs[j->children.a[k]];
            if (--c->pending == 0 && c->state == ST_WAITING) c->state = ST_READY;
        }
    } else {
        j->state = ST_FAILED;
        log_begin(&b);
        bs(&b, "FAIL   job ");
        bs(&b, j->id);
        if (WIFSIGNALED(st)) {
            bs(&b, "  убита сигналом ");
            bi(&b, WTERMSIG(st));
        } else {
            bs(&b, "  код возврата ");
            bi(&b, WEXITSTATUS(st));
        }
        emit(1, &b);
        g_failed = 1;
        if (!g_aborting) {
            Buf w;
            w.n = 0;
            bs(&w, "джоба ");
            bs(&w, j->id);
            bs(&w, " завершилась с ошибкой");
            w.d[w.n] = '\0';
            abort_all(w.d);
        }
    }
}

static void kill_running(int sig) {
    for (int i = 0; i < g_njobs; i++)
        if (g_jobs[i].state == ST_RUNNING) kill(-g_jobs[i].pid, sig);
}

static void abort_all(const char *why) {
    g_aborting = 1;
    Buf b;
    log_begin(&b);
    bs(&b, "ABORT  ");
    bs(&b, why);
    bs(&b, ": останавливаю DAG и запущенные джобы");
    emit(1, &b);
    kill_running(SIGTERM);

    double deadline = now_sec() + 3.0;
    int killed = 0;
    while (g_running > 0) {
        int st = 0;
        pid_t p = waitpid(-1, &st, WNOHANG);
        if (p > 0) { on_child_exit(p, st); continue; }
        if (p < 0 && errno != EINTR) break;
        if (!killed && now_sec() > deadline) { kill_running(SIGKILL); killed = 1; }
        struct timespec ts = {0, 20 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    for (int i = 0; i < g_njobs; i++)
        if (g_jobs[i].state == ST_WAITING || g_jobs[i].state == ST_READY) g_jobs[i].state = ST_CANCELLED;
}

static void summary(void) {
    static const char *names[] = {"WAITING", "READY", "RUNNING", "DONE", "FAILED", "CANCELLED"};
    Buf b;
    b.n = 0;
    emit(1, &b);
    b.n = 0;
    bs(&b, "--- итог (");
    bsec(&b, now_sec(), 0);
    bs(&b, "s) ---");
    emit(1, &b);
    for (int i = 0; i < g_njobs; i++) {
        Job *j = &g_jobs[i];
        b.n = 0;
        bs(&b, "job ");
        bpad(&b, j->id, 8);
        bc(&b, ' ');
        bpad(&b, names[j->state], 10);
        if (j->state == ST_DONE) {
            bc(&b, ' ');
            bsec(&b, j->finished - j->started, 0);
            bc(&b, 's');
        }
        if (j->state == ST_FAILED) {
            bs(&b, " код ");
            bi(&b, j->exit_code);
        }
        emit(1, &b);
    }
    if (g_failed) say(1, "DAG прерван из-за ошибки", NULL);
    else if (g_aborting) say(1, "DAG прерван", NULL);
    else say(1, "DAG выполнен успешно", NULL);
}

static int run_dag(void) {
    for (int i = 0; i < g_njobs; i++) if (g_jobs[i].pending == 0) g_jobs[i].state = ST_READY;
    now_sec();

    for (;;) {
        if (g_stop && !g_aborting) abort_all("получен сигнал прерывания");
        if (!g_aborting) launch_ready();
        if (g_running == 0) break;

        int st = 0;
        pid_t p = waitpid(-1, &st, 0);
        if (p < 0) {
            if (errno == EINTR) continue;
            break;
        }
        on_child_exit(p, st);
    }
    summary();
    return (g_failed || g_aborting) ? 1 : 0;
}

int main(int argc, char **argv, char **envp) {
    g_envp = envp;
    const char *path = NULL;
    int j_opt = 0, check_only = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (seq(a, "-j") && i + 1 < argc) {
            if (!parse_int(argv[++i], &j_opt) || j_opt < 1) { say(2, "-j: нужно целое >= 1", NULL); _exit(2); }
        } else if (a[0] == '-' && a[1] == 'j' && a[2]) {
            if (!parse_int(a + 2, &j_opt) || j_opt < 1) { say(2, "-j: нужно целое >= 1", NULL); _exit(2); }
        } else if (seq(a, "--check")) {
            check_only = 1;
        } else if (!path) {
            path = a;
        } else {
            say(2, "лишний аргумент: ", a, NULL);
            _exit(2);
        }
    }
    if (!path) {
        say(2, "Использование: ", argv[0], " config.ini [-j N] [--check]", NULL);
        _exit(2);
    }

    parse_ini(path);
    validate();
    if (g_errs.n) {
        say(2, "Ошибки конфигурации:", NULL);
        for (int i = 0; i < g_errs.n; i++) say(2, "  - ", g_errs.a[i], NULL);
        _exit(2);
    }

    g_max_par = j_opt ? j_opt : g_max_parallel;
    if (g_max_par < 1) g_max_par = 4;
    for (int i = 0; i < g_nsems; i++) {
        if (sem_init(&g_sems[i].sem, 0, (unsigned)g_sems[i].capacity) != 0) {
            say(2, "sem_init(", g_sems[i].name, "): errno ", num_s(errno), NULL);
            _exit(2);
        }
    }

    Buf b;
    b.n = 0;
    bs(&b, "Конфиг корректен: джоб ");
    bi(&b, g_njobs);
    bs(&b, ", семафоров ");
    bi(&b, g_nsems);
    bs(&b, ", max_parallel ");
    bi(&b, g_max_par);
    emit(1, &b);
    if (check_only) _exit(0);

    static struct sigaction sa;
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int rc = run_dag();
    for (int i = 0; i < g_nsems; i++) sem_destroy(&g_sems[i].sem);
    _exit(rc);
}
