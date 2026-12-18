#define _GNU_SOURCE
#include "common.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define BOARD         10
#define MAX_GAMES     16
#define MAX_SHIPS     10
#define GAME_NAME_MAX 31

enum { G_WAITING = 1, G_PLACING, G_PLAYING };

typedef struct {
    int     used;
    char    login[LOGIN_MAX + 1];
    int     game;
    int     side;
    uint8_t invited_by[MAX_CLIENTS];
} player_t;

typedef struct {
    int     used;
    char    name[GAME_NAME_MAX + 1];
    int     state;
    int     player[2];
    uint8_t cell[2][BOARD][BOARD];
    int8_t  ship[2][BOARD][BOARD];
    int     ship_len[2][MAX_SHIPS];
    int     ship_hits[2][MAX_SHIPS];
    int     nships[2];
    int     alive[2];
    int     left[2][5];
    int     ready[2];
    int     turn;
} game_t;

static shm_t *shm;
static player_t players[MAX_CLIENTS];
static game_t games[MAX_GAMES];
static volatile sig_atomic_t stop_flag;
static unsigned rng_state = 2463534242u;

static const int fleet_count[5] = {0, 4, 3, 2, 1};

static void slog(const char *f, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, f);
    size_t n = vfmt(b, sizeof b, f, ap);
    va_end(ap);
    if (n >= sizeof b)
        n = sizeof b - 1;
    out_write(1, b, n);
}

static unsigned rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void send_msg(int s, uint32_t type, const char *text)
{
    msg_t m;
    mem_set(&m, 0, sizeof m);
    m.type = type;
    str_copy(m.text, MSG_TEXT_LEN, text);
    slot_t *sl = &shm->slots[s];
    for (int i = 0; i < 200; i++) {
        if (ring_push(&sl->s2c, &m) == 0)
            return;
        sleep_ms(1);
    }
    slog("[server] слот %d: очередь переполнена, сообщение потеряно\n", s);
}

static void sendf(int s, const char *f, ...)
{
    char buf[MSG_TEXT_LEN];
    va_list ap;
    va_start(ap, f);
    vfmt(buf, sizeof buf, f, ap);
    va_end(ap);
    send_msg(s, MSG_TEXT, buf);
}

static void send_err(int s, const char *text)
{
    sendf(s, "Ошибка: %s", text);
}

static int find_player(const char *login)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (players[i].used && str_eq(players[i].login, login))
            return i;
    return -1;
}

static int find_game(const char *name)
{
    for (int i = 0; i < MAX_GAMES; i++)
        if (games[i].used && str_eq(games[i].name, name))
            return i;
    return -1;
}

static int valid_name(const char *s, size_t max)
{
    size_t n = s ? str_len(s) : 0;
    if (n == 0 || n > max)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!is_alnum(s[i]) && s[i] != '_' && s[i] != '-')
            return 0;
    return 1;
}

static int parse_coord(const char *s, int *x, int *y)
{
    if (!s || !s[0])
        return -1;
    char c = up(s[0]);
    if (c < 'A' || c > 'J')
        return -1;
    int r = parse_uint(s + 1);
    if (r < 1 || r > BOARD)
        return -1;
    *x = c - 'A';
    *y = r - 1;
    return 0;
}

static void reset_fleet(game_t *g, int p)
{
    mem_set(g->cell[p], 0, sizeof g->cell[p]);
    mem_set(g->ship[p], -1, sizeof g->ship[p]);
    mem_set(g->ship_len[p], 0, sizeof g->ship_len[p]);
    mem_set(g->ship_hits[p], 0, sizeof g->ship_hits[p]);
    g->nships[p] = 0;
    g->alive[p] = 0;
    g->ready[p] = 0;
    for (int l = 0; l < 5; l++)
        g->left[p][l] = fleet_count[l];
}

static int total_left(const game_t *g, int p)
{
    int t = 0;
    for (int l = 1; l <= 4; l++)
        t += g->left[p][l];
    return t;
}

static int can_place(const game_t *g, int p, int x, int y, int len, int horiz)
{
    int dx = horiz ? 1 : 0, dy = horiz ? 0 : 1;
    int x2 = x + dx * (len - 1), y2 = y + dy * (len - 1);
    if (x < 0 || y < 0 || x2 >= BOARD || y2 >= BOARD)
        return 0;
    for (int i = 0; i < len; i++) {
        int cx = x + dx * i, cy = y + dy * i;
        for (int ny = cy - 1; ny <= cy + 1; ny++)
            for (int nx = cx - 1; nx <= cx + 1; nx++) {
                if (nx < 0 || ny < 0 || nx >= BOARD || ny >= BOARD)
                    continue;
                if (g->cell[p][ny][nx])
                    return 0;
            }
    }
    return 1;
}

static void place_ship(game_t *g, int p, int x, int y, int len, int horiz)
{
    int dx = horiz ? 1 : 0, dy = horiz ? 0 : 1;
    int id = g->nships[p]++;
    g->ship_len[p][id] = len;
    g->ship_hits[p][id] = 0;
    for (int i = 0; i < len; i++) {
        g->cell[p][y + dy * i][x + dx * i] = 1;
        g->ship[p][y + dy * i][x + dx * i] = (int8_t)id;
    }
    g->left[p][len]--;
}

static void auto_place(game_t *g, int p)
{
    for (;;) {
        reset_fleet(g, p);
        int ok = 1;
        for (int len = 4; len >= 1 && ok; len--)
            for (int k = 0; k < fleet_count[len] && ok; k++) {
                int placed = 0;
                for (int t = 0; t < 500 && !placed; t++) {
                    int h = (int)(rnd() & 1);
                    int x = (int)(rnd() % BOARD);
                    int y = (int)(rnd() % BOARD);
                    if (can_place(g, p, x, y, len, h)) {
                        place_ship(g, p, x, y, len, h);
                        placed = 1;
                    }
                }
                if (!placed)
                    ok = 0;
            }
        if (ok)
            return;
    }
}

static void render_board(const game_t *g, int p, char *buf, size_t n)
{
    static const char own[4] = {'.', '#', 'o', 'X'};
    int q = 1 - p;
    size_t off = 0;
    bapp(buf, n, &off, "      ВАШЕ ПОЛЕ               ПОЛЕ ПРОТИВНИКА\n");
    bapp(buf, n, &off, "   ");
    for (int x = 0; x < BOARD; x++)
        bapp(buf, n, &off, "%c ", 'A' + x);
    bapp(buf, n, &off, "       ");
    for (int x = 0; x < BOARD; x++)
        bapp(buf, n, &off, "%c ", 'A' + x);
    bapp(buf, n, &off, "\n");
    for (int y = 0; y < BOARD; y++) {
        bapp(buf, n, &off, "%2d ", y + 1);
        for (int x = 0; x < BOARD; x++)
            bapp(buf, n, &off, "%c ", own[g->cell[p][y][x]]);
        bapp(buf, n, &off, "   %2d ", y + 1);
        for (int x = 0; x < BOARD; x++) {
            int c = g->cell[q][y][x];
            bapp(buf, n, &off, "%c ", c == 2 ? 'o' : c == 3 ? 'X' : '.');
        }
        if (y < BOARD - 1)
            bapp(buf, n, &off, "\n");
    }
}

static void send_board(const game_t *g, int side)
{
    char b[MSG_TEXT_LEN];
    render_board(g, side, b, sizeof b);
    send_msg(g->player[side], MSG_TEXT, b);
}

static void finish_game(int gi, int winner, const char *wmsg, const char *lmsg)
{
    game_t *g = &games[gi];
    int w = g->player[winner], l = g->player[1 - winner];
    sendf(w, "%s", wmsg);
    if (lmsg[0])
        sendf(l, "%s", lmsg);
    players[w].game = -1;
    players[l].game = -1;
    slog("[server] игра '%s' завершена, победитель: %s\n", g->name, players[w].login);
    g->used = 0;
}

static void leave_game(int s, int notify_self)
{
    int gi = players[s].game;
    if (gi < 0)
        return;
    game_t *g = &games[gi];
    int side = players[s].side;
    int opp = g->player[1 - side];

    if (g->state == G_WAITING || opp < 0) {
        if (notify_self)
            sendf(s, "Игра '%s' удалена.", g->name);
        slog("[server] игра '%s' удалена (%s)\n", g->name, players[s].login);
    } else if (g->state == G_PLAYING) {
        if (notify_self)
            sendf(s, "Вы покинули игру. Вам засчитано поражение.");
        players[s].game = -1;
        finish_game(gi, 1 - side,
                    "Противник вышел из игры. Вам засчитана победа!",
                    "");
        return;
    } else {
        if (notify_self)
            sendf(s, "Вы покинули игру '%s'.", g->name);
        sendf(opp, "Противник %s покинул игру до начала боя. Игра закрыта, вы в лобби.",
              players[s].login);
        players[opp].game = -1;
        slog("[server] игра '%s' закрыта (%s вышел при расстановке)\n", g->name, players[s].login);
    }
    players[s].game = -1;
    g->used = 0;
}

static void drop_client(int s, const char *why)
{
    if (players[s].used) {
        slog("[server] %s отключился (%s)\n", players[s].login, why);
        leave_game(s, 0);
        for (int p = 0; p < MAX_CLIENTS; p++)
            players[p].invited_by[s] = 0;
    }
    mem_set(&players[s], 0, sizeof players[s]);
    players[s].game = -1;

    slot_t *sl = &shm->slots[s];
    atomic_store(&sl->pid, 0);
    atomic_store(&sl->c2s.head, 0);
    atomic_store(&sl->c2s.tail, 0);
    atomic_store(&sl->s2c.head, 0);
    atomic_store(&sl->s2c.tail, 0);
    atomic_store(&sl->state, 0);
}

static void start_placing(int gi)
{
    game_t *g = &games[gi];
    g->state = G_PLACING;
    for (int p = 0; p < 2; p++) {
        reset_fleet(g, p);
        sendf(g->player[p],
              "Соперник найден: %s. Игра '%s'.\n"
              "Расставьте флот: 1x4, 2x3, 3x2, 4x1. Команды:\n"
              "  place <клетка> <длина> <h|v>   например: place B3 4 h (h – вправо, v – вниз)\n"
              "  auto – расставить случайно, clear – очистить поле",
              players[g->player[1 - p]].login, g->name);
        send_board(g, p);
    }
}

static void start_playing(int gi)
{
    game_t *g = &games[gi];
    g->state = G_PLAYING;
    g->turn = 0;
    slog("[server] игра '%s': начался бой %s vs %s\n", g->name,
         players[g->player[0]].login, players[g->player[1]].login);
    for (int p = 0; p < 2; p++) {
        sendf(g->player[p], "Бой начался!");
        send_board(g, p);
        sendf(g->player[p], p == g->turn ? "Ваш ход: fire <клетка>"
                                         : "Ход противника...");
    }
}

static void check_ready(int s)
{
    int gi = players[s].game, side = players[s].side;
    game_t *g = &games[gi];
    if (total_left(g, side) != 0)
        return;
    g->ready[side] = 1;
    g->alive[side] = g->nships[side];
    if (g->ready[1 - side])
        start_playing(gi);
    else
        sendf(s, "Флот расставлен. Ожидаем, пока противник закончит расстановку...");
}

static void handle_login(int s, const char *name)
{
    if (!valid_name(name, LOGIN_MAX)) {
        send_msg(s, MSG_ERR, "Логин: 1-15 символов, латиница, цифры, '_' или '-'.");
        return;
    }
    if (find_player(name) >= 0) {
        send_msg(s, MSG_ERR, "Этот логин уже занят, выберите другой.");
        return;
    }
    player_t *pl = &players[s];
    mem_set(pl, 0, sizeof *pl);
    pl->used = 1;
    pl->game = -1;
    str_copy(pl->login, sizeof pl->login, name);
    slog("[server] вошёл игрок %s (слот %d)\n", pl->login, s);
    send_msg(s, MSG_OK, "Добро пожаловать! Введите help для списка команд.");
}

static void cmd_help(int s)
{
    sendf(s,
          "Команды:\n"
          "  players | games | invites       – списки\n"
          "  create <имя> | join <имя>       – создать игру / присоединиться по имени\n"
          "  invite <логин>                  – пригласить игрока в свою игру\n"
          "  accept <логин> | decline <логин> – ответ на приглашение\n"
          "  place <клетка> <длина> <h|v> | auto | clear – расстановка флота\n"
          "  fire <клетка>                   – выстрел, например: fire B5\n"
          "  board | leave | quit");
}

static void cmd_players(int s)
{
    char b[MSG_TEXT_LEN];
    size_t off = 0;
    bapp(b, sizeof b, &off, "Игроки онлайн:");
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!players[i].used)
            continue;
        bapp(b, sizeof b, &off, "\n  %s%s – %s", players[i].login,
             i == s ? " (вы)" : "",
             players[i].game < 0 ? "в лобби" : "в игре");
    }
    send_msg(s, MSG_TEXT, b);
}

static void cmd_games(int s)
{
    char b[MSG_TEXT_LEN];
    size_t off = 0;
    int cnt = 0;
    bapp(b, sizeof b, &off, "Игры:");
    for (int i = 0; i < MAX_GAMES; i++) {
        if (!games[i].used)
            continue;
        cnt++;
        bapp(b, sizeof b, &off, "\n  %s – создал %s, %s",
             games[i].name, players[games[i].player[0]].login,
             games[i].state == G_WAITING ? "ждёт соперника (можно join)" : "идёт игра");
    }
    if (!cnt)
        bapp(b, sizeof b, &off, " нет");
    send_msg(s, MSG_TEXT, b);
}

static void cmd_invites(int s)
{
    char b[MSG_TEXT_LEN];
    size_t off = 0;
    int cnt = 0;
    bapp(b, sizeof b, &off, "Входящие приглашения:");
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (players[s].invited_by[i] && players[i].used && players[i].game >= 0 &&
            games[players[i].game].state == G_WAITING) {
            cnt++;
            bapp(b, sizeof b, &off, "\n  от %s (игра '%s')",
                 players[i].login, games[players[i].game].name);
        }
    if (!cnt)
        bapp(b, sizeof b, &off, " нет");
    send_msg(s, MSG_TEXT, b);
}

static int new_game(int creator, const char *name)
{
    for (int i = 0; i < MAX_GAMES; i++) {
        if (games[i].used)
            continue;
        game_t *g = &games[i];
        mem_set(g, 0, sizeof *g);
        g->used = 1;
        str_copy(g->name, sizeof g->name, name);
        g->state = G_WAITING;
        g->player[0] = creator;
        g->player[1] = -1;
        players[creator].game = i;
        players[creator].side = 0;
        slog("[server] %s создал игру '%s'\n", players[creator].login, name);
        return i;
    }
    return -1;
}

static void join_game(int s, int gi)
{
    game_t *g = &games[gi];
    g->player[1] = s;
    players[s].game = gi;
    players[s].side = 1;
    mem_set(players[s].invited_by, 0, sizeof players[s].invited_by);
    slog("[server] %s присоединился к игре '%s'\n", players[s].login, g->name);
    start_placing(gi);
}

static void cmd_create(int s, const char *name)
{
    if (players[s].game >= 0) { send_err(s, "вы уже в игре (leave, чтобы выйти)."); return; }
    if (!valid_name(name, GAME_NAME_MAX)) { send_err(s, "create <имя> (латиница, цифры, '_' '-', до 31 символа)."); return; }
    if (find_game(name) >= 0) { send_err(s, "игра с таким именем уже существует."); return; }
    if (new_game(s, name) < 0) { send_err(s, "достигнут лимит игр."); return; }
    sendf(s, "Игра '%s' создана. Ждите соперника или отправьте приглашение: invite <логин>", name);
}

static void cmd_join(int s, const char *name)
{
    if (players[s].game >= 0) { send_err(s, "вы уже в игре (leave, чтобы выйти)."); return; }
    int gi = name ? find_game(name) : -1;
    if (gi < 0) { send_err(s, "игра с таким именем не найдена."); return; }
    if (games[gi].state != G_WAITING) { send_err(s, "в этой игре уже есть второй игрок."); return; }
    sendf(games[gi].player[0], "К игре '%s' присоединился %s.", games[gi].name, players[s].login);
    join_game(s, gi);
}

static void cmd_invite(int s, const char *login)
{
    int t = login ? find_player(login) : -1;
    if (t < 0) { send_err(s, "игрок с таким логином не в сети."); return; }
    if (t == s) { send_err(s, "нельзя пригласить самого себя."); return; }
    if (players[t].game >= 0) { send_err(s, "игрок уже занят в другой игре."); return; }

    int gi = players[s].game;
    if (gi < 0) {
        char name[GAME_NAME_MAX + 1];
        fmt(name, sizeof name, "game-%s", players[s].login);
        if (find_game(name) >= 0 || (gi = new_game(s, name)) < 0) {
            send_err(s, "не удалось создать игру для приглашения.");
            return;
        }
    } else if (games[gi].state != G_WAITING || players[s].side != 0) {
        send_err(s, "приглашать можно только пока игра ждёт соперника.");
        return;
    }
    players[t].invited_by[s] = 1;
    sendf(s, "Приглашение отправлено игроку %s (игра '%s').", players[t].login, games[gi].name);
    sendf(t, "Игрок %s приглашает вас в игру '%s'.\n  accept %s – принять, decline %s – отклонить",
          players[s].login, games[gi].name, players[s].login, players[s].login);
}

static void cmd_accept(int s, const char *login)
{
    if (players[s].game >= 0) { send_err(s, "вы уже в игре (leave, чтобы выйти)."); return; }
    int inv = login ? find_player(login) : -1;
    if (inv < 0 || !players[s].invited_by[inv]) { send_err(s, "такого приглашения нет."); return; }
    players[s].invited_by[inv] = 0;
    int gi = players[inv].game;
    if (gi < 0 || games[gi].state != G_WAITING || players[inv].side != 0) {
        send_err(s, "приглашение устарело: игра уже недоступна.");
        return;
    }
    sendf(inv, "%s принял ваше приглашение.", players[s].login);
    join_game(s, gi);
}

static void cmd_decline(int s, const char *login)
{
    int inv = login ? find_player(login) : -1;
    if (inv < 0 || !players[s].invited_by[inv]) { send_err(s, "такого приглашения нет."); return; }
    players[s].invited_by[inv] = 0;
    sendf(s, "Приглашение от %s отклонено.", players[inv].login);
    sendf(inv, "Игрок %s отклонил ваше приглашение.", players[s].login);
}

static game_t *cur_game(int s, int state)
{
    int gi = players[s].game;
    if (gi < 0) { send_err(s, "вы не в игре."); return NULL; }
    game_t *g = &games[gi];
    if (g->state != state) {
        send_err(s, state == G_PLACING ? "сейчас не этап расстановки." : "бой ещё не начался или уже идёт другая фаза.");
        return NULL;
    }
    return g;
}

static void cmd_place(int s, const char *a1, const char *a2, const char *a3)
{
    game_t *g = cur_game(s, G_PLACING);
    if (!g) return;
    int side = players[s].side;
    if (g->ready[side]) { send_err(s, "флот уже расставлен."); return; }
    int x, y;
    if (!a1 || !a2 || !a3 || parse_coord(a1, &x, &y) < 0) {
        send_err(s, "формат: place <клетка A1..J10> <длина 1-4> <h|v>");
        return;
    }
    int len = parse_uint(a2);
    int horiz;
    if (low(a3[0]) == 'h') horiz = 1;
    else if (low(a3[0]) == 'v') horiz = 0;
    else { send_err(s, "направление: h (вправо) или v (вниз)."); return; }
    if (len < 1 || len > 4) { send_err(s, "длина корабля от 1 до 4."); return; }
    if (g->left[side][len] == 0) { send_err(s, "корабли такой длины уже все расставлены."); return; }
    if (!can_place(g, side, x, y, len, horiz)) {
        send_err(s, "корабль выходит за поле или касается другого корабля.");
        return;
    }
    place_ship(g, side, x, y, len, horiz);
    send_board(g, side);
    sendf(s, "Осталось расставить: 4-палубных %d, 3-палубных %d, 2-палубных %d, 1-палубных %d",
          g->left[side][4], g->left[side][3], g->left[side][2], g->left[side][1]);
    check_ready(s);
}

static void cmd_auto(int s)
{
    game_t *g = cur_game(s, G_PLACING);
    if (!g) return;
    int side = players[s].side;
    if (g->ready[side]) { send_err(s, "флот уже расставлен."); return; }
    auto_place(g, side);
    send_board(g, side);
    check_ready(s);
}

static void cmd_clear(int s)
{
    game_t *g = cur_game(s, G_PLACING);
    if (!g) return;
    int side = players[s].side;
    if (g->ready[side]) { send_err(s, "флот уже расставлен."); return; }
    reset_fleet(g, side);
    send_board(g, side);
}

static void mark_sunk(game_t *g, int t, int sid)
{
    for (int y = 0; y < BOARD; y++)
        for (int x = 0; x < BOARD; x++) {
            if (g->ship[t][y][x] != sid)
                continue;
            for (int ny = y - 1; ny <= y + 1; ny++)
                for (int nx = x - 1; nx <= x + 1; nx++)
                    if (nx >= 0 && ny >= 0 && nx < BOARD && ny < BOARD && g->cell[t][ny][nx] == 0)
                        g->cell[t][ny][nx] = 2;
        }
}

static void cmd_fire(int s, const char *a1)
{
    game_t *g = cur_game(s, G_PLAYING);
    if (!g) return;
    int gi = players[s].game, side = players[s].side, t = 1 - side;
    int x, y;
    if (parse_coord(a1, &x, &y) < 0) { send_err(s, "формат: fire <клетка A1..J10>"); return; }
    if (g->turn != side) { send_err(s, "сейчас не ваш ход."); return; }
    int c = g->cell[t][y][x];
    if (c >= 2) { send_err(s, "вы уже стреляли в эту клетку."); return; }

    int shooter = g->player[side], target = g->player[t];
    char coord[16];
    fmt(coord, sizeof coord, "%c%d", 'A' + x, y + 1);
    const char *res;
    if (c == 0) {
        g->cell[t][y][x] = 2;
        g->turn = t;
        res = "МИМО";
    } else {
        g->cell[t][y][x] = 3;
        int sid = g->ship[t][y][x];
        if (++g->ship_hits[t][sid] == g->ship_len[t][sid]) {
            mark_sunk(g, t, sid);
            g->alive[t]--;
            res = "ПОТОПЛЕН";
        } else {
            res = "РАНЕН";
        }
    }
    sendf(shooter, "Выстрел %s: %s", coord, res);
    sendf(target, "Противник стреляет в %s: %s", coord, res);

    if (g->alive[t] == 0) {
        send_board(g, side);
        send_board(g, t);
        finish_game(gi, side,
                    "Все корабли противника потоплены. ВЫ ПОБЕДИЛИ! Вы в лобби.",
                    "Ваш флот уничтожен. Вы проиграли. Вы в лобби.");
        return;
    }
    for (int p = 0; p < 2; p++) {
        send_board(g, p);
        sendf(g->player[p], p == g->turn ? "Ваш ход: fire <клетка>" : "Ход противника...");
    }
}

static void cmd_board(int s)
{
    int gi = players[s].game;
    if (gi < 0 || games[gi].state == G_WAITING) { send_err(s, "поля пока нет: вы не в игре с соперником."); return; }
    send_board(&games[gi], players[s].side);
}

static void handle_line(int s, const char *line)
{
    char buf[MSG_TEXT_LEN];
    char *tok[5] = {0};
    str_copy(buf, sizeof buf, line);
    if (tokenize(buf, tok, 5) == 0)
        return;
    const char *cmd = tok[0];
    char *a1 = tok[1], *a2 = tok[2], *a3 = tok[3];

    if (!players[s].used) {
        if (str_eq_ci(cmd, "login"))      handle_login(s, a1);
        else if (str_eq_ci(cmd, "quit"))  drop_client(s, "quit до входа");
        else                              send_msg(s, MSG_ERR, "Сначала введите логин.");
        return;
    }
    if      (str_eq_ci(cmd, "help"))    cmd_help(s);
    else if (str_eq_ci(cmd, "players")) cmd_players(s);
    else if (str_eq_ci(cmd, "games"))   cmd_games(s);
    else if (str_eq_ci(cmd, "invites")) cmd_invites(s);
    else if (str_eq_ci(cmd, "create"))  cmd_create(s, a1);
    else if (str_eq_ci(cmd, "join"))    cmd_join(s, a1);
    else if (str_eq_ci(cmd, "invite"))  cmd_invite(s, a1);
    else if (str_eq_ci(cmd, "accept"))  cmd_accept(s, a1);
    else if (str_eq_ci(cmd, "decline")) cmd_decline(s, a1);
    else if (str_eq_ci(cmd, "place"))   cmd_place(s, a1, a2, a3);
    else if (str_eq_ci(cmd, "auto"))    cmd_auto(s);
    else if (str_eq_ci(cmd, "clear"))   cmd_clear(s);
    else if (str_eq_ci(cmd, "fire"))    cmd_fire(s, a1);
    else if (str_eq_ci(cmd, "board"))   cmd_board(s);
    else if (str_eq_ci(cmd, "leave")) {
        if (players[s].game < 0) send_err(s, "вы не в игре.");
        else leave_game(s, 1);
    }
    else if (str_eq_ci(cmd, "quit"))    drop_client(s, "quit");
    else send_err(s, "неизвестная команда, введите help.");
}

static void on_signal(int sig)
{
    (void)sig;
    stop_flag = 1;
}

static shm_t *create_shm(void)
{
    int fd = open(SHM_PATH, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 && errno == EEXIST) {
        int old = open(SHM_PATH, O_RDWR);
        if (old >= 0) {
            struct stat st;
            if (fstat(old, &st) == 0 && (size_t)st.st_size >= sizeof(shm_t)) {
                shm_t *o = mmap(NULL, sizeof(shm_t), PROT_READ, MAP_SHARED, old, 0);
                if (o != MAP_FAILED) {
                    int alive = atomic_load(&o->server_alive);
                    int pid = atomic_load(&o->server_pid);
                    munmap(o, sizeof(shm_t));
                    if (alive && pid > 0 && kill(pid, 0) == 0) {
                        slog("Сервер уже запущен (pid %d).\n", pid);
                        close(old);
                        return NULL;
                    }
                }
            }
            close(old);
        }
        unlink(SHM_PATH);
        fd = open(SHM_PATH, O_RDWR | O_CREAT | O_EXCL, 0600);
    }
    if (fd < 0) {
        slog("Не удалось создать %s\n", SHM_PATH);
        return NULL;
    }
    if (ftruncate(fd, sizeof(shm_t)) < 0) {
        slog("ftruncate не удался\n");
        close(fd);
        return NULL;
    }
    shm_t *m = mmap(NULL, sizeof(shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) {
        slog("mmap не удался\n");
        return NULL;
    }

    sem_init(&m->server_sem, 1, 0);
    m->magic = SHM_MAGIC;
    atomic_store(&m->server_pid, (int)getpid());
    atomic_store(&m->server_alive, 1);
    return m;
}

int main(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    rng_state ^= (unsigned)now.tv_nsec ^ ((unsigned)getpid() << 8);
    if (!rng_state)
        rng_state = 2463534242u;

    shm = create_shm();
    if (!shm)
        return 1;
    for (int i = 0; i < MAX_CLIENTS; i++)
        players[i].game = -1;

    struct sigaction sa;
    mem_set(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    slog("[server] запущен, pid %d, память %s (%d байт)\n", (int)getpid(), SHM_PATH, (int)sizeof(shm_t));

    while (!stop_flag) {
        for (int i = 0; i < MAX_CLIENTS; i++) {
            slot_t *sl = &shm->slots[i];
            if (atomic_load(&sl->state) == 0)
                continue;
            msg_t m;
            while (ring_pop(&sl->c2s, &m) == 0) {
                m.text[MSG_TEXT_LEN - 1] = 0;
                handle_line(i, m.text);
                if (atomic_load(&sl->state) == 0)
                    break;
            }
            if (atomic_load(&sl->state) == 0)
                continue;
            int pid = atomic_load(&sl->pid);
            if (pid > 0 && kill(pid, 0) < 0 && errno == ESRCH)
                drop_client(i, "процесс клиента завершился");
        }

        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 200000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        sem_timedwait(&shm->server_sem, &ts);
    }

    slog("[server] остановка...\n");
    atomic_store(&shm->server_alive, 0);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (atomic_load(&shm->slots[i].state))
            send_msg(i, MSG_BYE, "Сервер остановлен.");
    sleep_ms(100);
    munmap(shm, sizeof(shm_t));
    unlink(SHM_PATH);
    return 0;
}
