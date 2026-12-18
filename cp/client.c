#define _GNU_SOURCE
#include "common.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>

static shm_t *shm;
static slot_t *me;
static volatile sig_atomic_t g_stop;

static char inb[4096];
static size_t inl;

static void on_sigint(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void say(const char *s)
{
    out_write(1, s, str_len(s));
}

static int server_dead(void)
{
    if (!atomic_load(&shm->server_alive))
        return 1;
    int pid = atomic_load(&shm->server_pid);
    return pid > 0 && kill(pid, 0) < 0 && errno == ESRCH;
}

static int send_cmd(const char *line)
{
    msg_t m;
    mem_set(&m, 0, sizeof m);
    m.type = MSG_TEXT;
    str_copy(m.text, sizeof m.text, line);
    for (int i = 0; i < 5000; i++) {
        if (ring_push(&me->c2s, &m) == 0) {
            server_wake(shm);
            return 0;
        }
        sleep_ms(1);
    }
    return -1;
}

static int drain(void)
{
    msg_t m;
    int printed = 0;
    while (ring_pop(&me->s2c, &m) == 0) {
        m.text[MSG_TEXT_LEN - 1] = 0;
        say("\n");
        say(m.text);
        say("\n");
        if (m.type == MSG_BYE)
            return -1;
        printed = 1;
    }
    return printed;
}

static int take_line(char *line, size_t cap)
{
    for (size_t i = 0; i < inl; i++) {
        if (inb[i] != '\n')
            continue;
        size_t n = i < cap - 1 ? i : cap - 1;
        mem_copy(line, inb, n);
        line[n] = 0;
        mem_copy(inb, inb + i + 1, inl - i - 1);
        inl -= i + 1;
        return 1;
    }
    if (inl == sizeof inb)
        inl = 0;
    return 0;
}

static int read_line(char *line, size_t cap, int timeout_ms)
{
    if (take_line(line, cap))
        return 1;
    struct pollfd p = {0, POLLIN, 0};
    int r = poll(&p, 1, timeout_ms);
    if (r < 0)
        return errno == EINTR ? 0 : -1;
    if (r == 0)
        return 0;
    ssize_t n = read(0, inb + inl, sizeof inb - inl);
    if (n == 0)
        return -1;
    if (n < 0)
        return (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    inl += (size_t)n;
    return take_line(line, cap);
}

static void trim(char *s)
{
    size_t n = str_len(s);
    while (n && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
}

int main(void)
{
    int fd = open(SHM_PATH, O_RDWR);
    if (fd < 0) {
        say("Не удалось подключиться: сервер не запущен.\n");
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || (size_t)st.st_size < sizeof(shm_t)) {
        say("Разделяемая память сервера не готова.\n");
        return 1;
    }
    shm = mmap(NULL, sizeof(shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) {
        say("mmap не удался.\n");
        return 1;
    }
    if (shm->magic != SHM_MAGIC || server_dead()) {
        say("Сервер не запущен.\n");
        return 1;
    }

    for (int i = 0; i < MAX_CLIENTS && !me; i++) {
        int expected = 0;
        if (atomic_compare_exchange_strong(&shm->slots[i].state, &expected, 1))
            me = &shm->slots[i];
    }
    if (!me) {
        say("Сервер переполнен.\n");
        return 1;
    }
    atomic_store(&me->pid, (int)getpid());

    struct sigaction sa;
    mem_set(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigaction(SIGINT, &sa, NULL);

    char line[MSG_TEXT_LEN];
    char cmd[MSG_TEXT_LEN];
    int logged = 0, eof = 0;

    while (!logged && !g_stop && !eof) {
        say("Логин: ");
        int r;
        while ((r = read_line(line, sizeof line, 100)) == 0 && !g_stop)
            ;
        if (r < 0) {
            eof = 1;
            break;
        }
        if (g_stop)
            break;
        trim(line);
        if (!line[0])
            continue;
        fmt(cmd, sizeof cmd, "login %s", line);
        send_cmd(cmd);

        msg_t m;
        int got = -1;
        for (int i = 0; i < 500 && got < 0; i++) {
            got = ring_pop(&me->s2c, &m);
            if (got < 0)
                sleep_ms(10);
        }
        if (got < 0) {
            say("Сервер не отвечает.\n");
            return 1;
        }
        say(m.text);
        say("\n");
        if (m.type == MSG_OK)
            logged = 1;
    }
    if (!logged) {
        send_cmd("quit");
        sleep_ms(100);
        return 0;
    }

    int quit_sent = 0;
    say("> ");
    while (!g_stop) {
        int d = drain();
        if (d < 0)
            return 0;
        if (d > 0)
            say("> ");
        if (server_dead()) {
            say("\nСервер недоступен.\n");
            return 1;
        }
        int r = read_line(line, sizeof line, 20);
        if (r < 0) {
            eof = 1;
            break;
        }
        if (r == 0)
            continue;
        trim(line);
        if (!line[0]) {
            say("> ");
            continue;
        }
        send_cmd(line);
        if (str_eq_ci(line, "quit")) {
            quit_sent = 1;
            break;
        }
    }
    if (!quit_sent)
        send_cmd("quit");
    sleep_ms(100);
    return 0;
}
