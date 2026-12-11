#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psxgpu.h>
#include <psxgte.h>
#include <psxpad.h>
#include <psxapi.h>
#include <psxetc.h>
#include <inline_c.h>

#define SCR_W 320
#define SCR_H 240
#define OT_LEN 1024
#define PKT_SIZE 262144

/* Dimensiones del campo en unidades de mundo (centro en 0,0) */
#define PITCH_X 620
#define PITCH_Z 390
#define GOAL_Z  76
#define GOAL_H  34
#define GOAL_D  32

#define TEAM_SIZE 7 /* 1 portero + 6 jugadores de campo por equipo para maxima fluidez 60fps */
#define NUM_TEAMS 16

enum {
    STATE_MENU = 0,
    STATE_TEAM_SELECT,
    STATE_TOURNAMENT_VIEW,
    STATE_MATCH,
    STATE_GOAL_CELEBRATION,
    STATE_SET_PIECE,
    STATE_PENALTIES,
    STATE_PAUSE,
    STATE_FULLTIME
};

enum {
    MODE_FRIENDLY_1P = 0,
    MODE_FRIENDLY_2P,
    MODE_COOP_2P,
    MODE_CUP,
    MODE_LEAGUE,
    MODE_PENALTY_MODE
};

enum {
    SET_KICKOFF = 0,
    SET_THROW_IN,
    SET_GOAL_KICK,
    SET_CORNER
};

typedef struct {
    const char *name;
    const char *code;
    unsigned char r1, g1, b1; /* Camiseta */
    unsigned char r2, g2, b2; /* Pantaloneta */
    int spd, sht, pas, def;
} TeamData;

static const TeamData TEAMS[NUM_TEAMS] = {
    {"BRASIL",     "BRA", 245, 210, 25,  25,  75,  195, 94, 93, 92, 86},
    {"ARGENTINA",  "ARG", 110, 185, 245, 20,  24,  34,  91, 94, 93, 87},
    {"FRANCIA",    "FRA", 30,  65,  175, 240, 240, 245, 93, 90, 91, 92},
    {"ITALIA",     "ITA", 35,  105, 220, 240, 240, 245, 87, 89, 88, 95},
    {"ALEMANIA",   "GER", 240, 240, 245, 25,  25,  30,  88, 91, 90, 93},
    {"ESPANA",     "ESP", 215, 35,  40,  25,  45,  135, 90, 89, 95, 89},
    {"INGLATERRA", "ENG", 242, 242, 245, 25,  40,  110, 91, 90, 88, 90},
    {"HOLANDA",    "NED", 245, 115, 25,  240, 240, 245, 92, 91, 92, 88},
    {"PORTUGAL",   "POR", 175, 28,  38,  25,  105, 55,  92, 92, 91, 87},
    {"COSTA RICA", "CRC", 210, 32,  42,  25,  55,  165, 88, 85, 86, 87},
    {"MEXICO",     "MEX", 25,  135, 65,  240, 240, 245, 88, 86, 87, 86},
    {"COLOMBIA",   "COL", 245, 205, 30,  25,  45,  135, 90, 88, 89, 86},
    {"URUGUAY",    "URU", 95,  175, 235, 20,  22,  28,  87, 91, 86, 91},
    {"JAPON",      "JPN", 30,  75,  195, 240, 240, 245, 91, 84, 89, 85},
    {"CROACIA",    "CRO", 225, 45,  45,  240, 240, 245, 86, 88, 92, 89},
    {"NIGERIA",    "NGA", 35,  165, 75,  35,  165, 75,  95, 86, 84, 85}
};

typedef struct {
    int x, z;       /* Posicion fija 12-bit (4096 = 1 unidad de mundo) */
    int home_x, home_z;
    int vx, vz;
    int yaw;
    int anim;
    int slide_timer;
    int dive_dir;
    int dive_timer;
    int role;       /* 0=GK, 1=DEF, 2=MID, 3=FWD */
} Footballer;

typedef struct {
    int x, y, z;    /* 12-bit fixed point (y >= 0 es altura sobre el cesped) */
    int vx, vy, vz;
    int owner_team; /* -1 libre, 0 local, 1 visita */
    int owner_idx;
    int last_touch_team;
    int spin;
} Ball;

static DISPENV disp[2];
static DRAWENV draw[2];
static unsigned int ot[2][OT_LEN];
static unsigned char pkt_buf[2][PKT_SIZE];
static unsigned char *next_pkt;
static int db = 0;

static unsigned char pad_buff[2][34];
static unsigned int pad_curr[2] = {0, 0};
static unsigned int pad_prev[2] = {0, 0};

static Footballer players[2][TEAM_SIZE];
static Ball ball;

static int state = STATE_MENU;
static int game_mode = MODE_FRIENDLY_1P;
static int menu_cursor = 0;
static int pause_cursor = 0;
static int select_step = 0; /* 0 = eligiendo local, 1 = eligiendo visita */
static int team_id[2] = {0, 1};
static int ctrl_idx[2] = {6, 6}; /* Jugador controlado por Mando 1 y Mando 2 */

static int score[2] = {0, 0};
static int half = 1;
static int match_clock = 0; /* 0..2700 (45 min virtuales por tiempo) */
static int clock_sub = 0;
static int state_timer = 0;
static int frame_tick = 0;
static unsigned int rng_seed = 777;

/* Barra de potencia estilo ISS 2 */
static int charge_power[2] = {0, 0};
static int charge_type[2] = {0, 0}; /* 1=tiro, 2=centro */
static int banner_timer = 0;
static const char *banner_text = "";
static int net_ripple = 0;
static int net_side = 0;

/* Saques */
static int set_type = SET_KICKOFF;
static int set_team = 0;
static int set_x = 0, set_z = 0;

/* Torneo Copa (8 equipos) y Liga (6 equipos) */
static int cup_teams[8];
static int cup_round = 0; /* 0=Cuartos, 1=Semis, 2=Final */
static int cup_results[4][2];
static int league_teams[6];
static int league_pts[6];
static int league_gf[6];
static int league_ga[6];
static int league_round = 0;

/* Penales */
static int pen_turn = 0;
static int pen_shot_num[2] = {0, 0};
static int pen_score[2] = {0, 0};
static int pen_aim = 0;    /* -1 izq, 0 centro, 1 der */
static int pen_keeper = 0; /* -1 izq, 0 centro, 1 der */
static int pen_phase = 0;  /* 0=apuntando, 1=balon viajando, 2=resultado */

/* Camara */
static int cam_x = 0, cam_z = 0;

/* --- Fuente Bitmap 8x8 --- */
static const unsigned char FONT8X8[41][8] = {
    {0x3C,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* A */
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* B */
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* C */
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* D */
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x7E,0x00}, /* E */
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x60,0x00}, /* F */
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* G */
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* H */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* I */
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* J */
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* K */
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* L */
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}, /* M */
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* N */
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* O */
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* P */
    {0x3C,0x66,0x66,0x66,0x6E,0x3C,0x0E,0x00}, /* Q */
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* R */
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* S */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* T */
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* U */
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* V */
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, /* W */
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* X */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* Y */
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* Z */
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* 0 */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* 1 */
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, /* 2 */
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* 3 */
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, /* 4 */
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* 5 */
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, /* 6 */
    {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}, /* 7 */
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* 8 */
    {0x3C,0x66,0x66,0x3E,0x06,0x66,0x3C,0x00}, /* 9 */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, /* : */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* - */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* space */
    {0x18,0x18,0x18,0x18,0x00,0x18,0x18,0x00}, /* ! */
    {0x06,0x0C,0x18,0x30,0x60,0x40,0x00,0x00}  /* / */
};

static int char_index(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '0' && c <= '9') return 26 + (c - '0');
    if (c == ':') return 36;
    if (c == '-') return 37;
    if (c == '!') return 39;
    if (c == '/') return 40;
    return 38;
}

static void draw_tile_2d(int ot_idx, int x, int y, int w, int h,
                         unsigned char r, unsigned char g, unsigned char b, int semi) {
    TILE *t = (TILE *)next_pkt;
    setTile(t);
    setRGB0(t, r, g, b);
    setXY0(t, x, y);
    setWH(t, w, h);
    setSemiTrans(t, semi);
    addPrim(ot[db] + ot_idx, t);
    next_pkt += sizeof(TILE);
}

static void draw_text(int ot_idx, int x, int y, const char *str,
                      unsigned char r, unsigned char g, unsigned char b, int scale) {
    int cx = x;
    while (*str) {
        int idx = char_index(*str++);
        if (idx != 38) {
            int row, col;
            for (row = 0; row < 8; row++) {
                unsigned char bits = FONT8X8[idx][row];
                for (col = 0; col < 8; col++) {
                    if (bits & (0x80 >> col)) {
                        int px = cx + col * scale;
                        int py = y + row * scale;
                        draw_tile_2d(ot_idx, px + 1, py + 1, scale, scale, 10, 12, 16, 0);
                        draw_tile_2d(ot_idx, px, py, scale, scale, r, g, b, 0);
                    }
                }
            }
        }
        cx += 8 * scale;
    }
}

static void draw_panel(int ot_idx, int x, int y, int w, int h,
                       unsigned char r, unsigned char g, unsigned char b, int hi) {
    DR_TPAGE *tp = (DR_TPAGE *)next_pkt;
    setDrawTPage(tp, 0, 1, getTPage(2, 0, 640, 0));
    addPrim(ot[db] + ot_idx, tp);
    next_pkt += sizeof(DR_TPAGE);

    draw_tile_2d(ot_idx, x - 2, y - 2, w + 4, 2, 10, 12, 18, 0);
    draw_tile_2d(ot_idx, x - 2, y + h, w + 4, 2, 10, 12, 18, 0);
    draw_tile_2d(ot_idx, x - 2, y, 2, h, 10, 12, 18, 0);
    draw_tile_2d(ot_idx, x + w, y, 2, h, 10, 12, 18, 0);

    unsigned char br = hi ? 255 : 130;
    unsigned char bg = hi ? 225 : 155;
    unsigned char bb = hi ? 70  : 195;
    draw_tile_2d(ot_idx, x - 1, y - 1, w + 2, 1, br, bg, bb, 0);
    draw_tile_2d(ot_idx, x - 1, y + h, w + 2, 1, br, bg, bb, 0);
    draw_tile_2d(ot_idx, x - 1, y, 1, h, br, bg, bb, 0);
    draw_tile_2d(ot_idx, x + w, y, 1, h, br, bg, bb, 0);

    draw_tile_2d(ot_idx, x, y, w, h, r, g, b, 1);
}

/* --- Utilidades matematicas --- */
static unsigned int next_rand(void) {
    rng_seed = rng_seed * 1664525u + 1013904223u;
    return rng_seed;
}

static int iabs(int v) { return v < 0 ? -v : v; }

static int dist2d(int x1, int z1, int x2, int z2) {
    int dx = iabs(x2 - x1);
    int dz = iabs(z2 - z1);
    int mn = dx < dz ? dx : dz;
    int mx = dx > dz ? dx : dz;
    return mx + (mn >> 1) - (mn >> 3);
}

static int atan2_psx(int dx, int dz) {
    /* Devuelve angulo 0..4095 */
    int ax = iabs(dx), az = iabs(dz);
    int a;
    if (ax == 0 && az == 0) return 0;
    if (ax >= az) {
        a = (az * 512) / ax;
    } else {
        a = 1024 - ((ax * 512) / az);
    }
    if (dx < 0 && dz >= 0) a = 2048 - a;
    else if (dx < 0 && dz < 0) a = 2048 + a;
    else if (dx >= 0 && dz < 0) a = 4096 - a;
    return a & 4095;
}

static void show_banner(const char *txt, int duration) {
    banner_text = txt;
    banner_timer = duration;
}

/* --- Primitivas 3D GTE --- */
static void setup_stadium_camera(int target_x, int target_z, int zoom_out) {
    SVECTOR rot = { 430, 0, 0 }; /* Vista TV amplia inclinada estilo ISS 2 */
    MATRIX m, inv;
    VECTOR pos = { -target_x, 310 + zoom_out, -(target_z - 390 - zoom_out) };
    VECTOR trans;

    RotMatrix(&rot, &m);
    TransposeMatrix(&m, &inv);
    ApplyMatrixLV(&inv, &pos, &trans);
    gte_SetRotMatrix(&inv);
    gte_SetTransMatrix(&trans);
}

static void submit_quad_3d(int ot_bias, SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, SVECTOR *v3,
                           unsigned char r, unsigned char g, unsigned char b, int double_sided) {
    POLY_F4 *p = (POLY_F4 *)next_pkt;
    int otz, nclip;

    gte_ldv3(v0, v1, v3);
    gte_rtpt();
    gte_nclip();
    gte_stopz(&nclip);
    if (!double_sided && nclip <= 0) return;

    gte_stsxy3(&p->x0, &p->x1, &p->x2);
    gte_ldv0(v2);
    gte_rtps();
    gte_stsxy(&p->x3);
    gte_avsz4();
    gte_stopz(&otz);

    otz = (otz >> 2) + ot_bias;
    if (otz <= 12 || otz >= OT_LEN) return;

    setPolyF4(p);
    setRGB0(p, r, g, b);
    addPrim(ot[db] + otz, p);
    next_pkt += sizeof(POLY_F4);
}

static void draw_box_3d(int ot_bias, int cx, int wy, int cz, int sx, int sy, int sz,
                        unsigned char r, unsigned char g, unsigned char b) {
    short x0 = (short)(cx - sx), x1 = (short)(cx + sx);
    short bot_y = (short)(-(wy - sy)), top_y = (short)(-(wy + sy));
    short z0 = (short)(cz - sz), z1 = (short)(cz + sz);

    SVECTOR v[8] = {
        {x0, bot_y, z0, 0}, {x1, bot_y, z0, 0},
        {x1, top_y, z0, 0}, {x0, top_y, z0, 0},
        {x0, bot_y, z1, 0}, {x1, bot_y, z1, 0},
        {x1, top_y, z1, 0}, {x0, top_y, z1, 0}
    };
    unsigned char sr = (r * 105) >> 7, sg = (g * 105) >> 7, sb = (b * 105) >> 7;
    unsigned char er = (r * 86) >> 7,  eg = (g * 86) >> 7,  eb = (b * 86) >> 7;

    submit_quad_3d(ot_bias, &v[7], &v[6], &v[2], &v[3], r, g, b, 0);
    submit_quad_3d(ot_bias, &v[3], &v[2], &v[1], &v[0], sr, sg, sb, 0);
    submit_quad_3d(ot_bias, &v[6], &v[7], &v[4], &v[5], sr, sg, sb, 0);
    submit_quad_3d(ot_bias, &v[7], &v[3], &v[0], &v[4], er, eg, eb, 0);
    submit_quad_3d(ot_bias, &v[2], &v[6], &v[5], &v[1], er, eg, eb, 0);
}

static void draw_ground_rect(int ot_bias, int x0, int z0, int x1, int z1,
                             unsigned char r, unsigned char g, unsigned char b) {
    SVECTOR v[4] = {
        {(short)x0, 0, (short)z1, 0},
        {(short)x1, 0, (short)z1, 0},
        {(short)x1, 0, (short)z0, 0},
        {(short)x0, 0, (short)z0, 0}
    };
    submit_quad_3d(ot_bias, &v[0], &v[1], &v[2], &v[3], r, g, b, 1);
}

/* --- Renderizado del Estadio, Porterias y Jugadores --- */
static void render_stadium(void) {
    int i;
    /* Cesped exterior oscuro */
    draw_ground_rect(40, -780, -540, 780, 540, 26, 108, 38);

    /* Franjas de cesped estilo ISS */
    for (i = 0; i < 12; i++) {
        int x0 = -PITCH_X + i * ((PITCH_X * 2) / 12);
        int x1 = -PITCH_X + (i + 1) * ((PITCH_X * 2) / 12);
        if (i & 1) draw_ground_rect(35, x0, -PITCH_Z, x1, PITCH_Z, 44, 156, 56);
        else       draw_ground_rect(35, x0, -PITCH_Z, x1, PITCH_Z, 36, 138, 48);
    }

    /* Lineas blancas del campo */
    int lw = 4;
    draw_ground_rect(30, -PITCH_X, -PITCH_Z, PITCH_X, -PITCH_Z + lw, 235, 240, 235);
    draw_ground_rect(30, -PITCH_X, PITCH_Z - lw, PITCH_X, PITCH_Z, 235, 240, 235);
    draw_ground_rect(30, -PITCH_X, -PITCH_Z, -PITCH_X + lw, PITCH_Z, 235, 240, 235);
    draw_ground_rect(30, PITCH_X - lw, -PITCH_Z, PITCH_X, PITCH_Z, 235, 240, 235);
    draw_ground_rect(30, -2, -PITCH_Z, 2, PITCH_Z, 235, 240, 235);

    /* Circulo central (octagono) */
    for (i = 0; i < 12; i++) {
        int a0 = (i * 4096) / 12;
        int a1 = ((i + 1) * 4096) / 12;
        int x0 = (rcos(a0) * 95) >> 12, z0 = (rsin(a0) * 95) >> 12;
        int x1 = (rcos(a1) * 95) >> 12, z1 = (rsin(a1) * 95) >> 12;
        draw_box_3d(30, (x0 + x1) >> 1, 1, (z0 + z1) >> 1, 12, 1, 2, 235, 240, 235);
    }

    /* Areas grandes */
    draw_ground_rect(30, -PITCH_X + 165, -185, -PITCH_X + 169, 185, 235, 240, 235);
    draw_ground_rect(30, -PITCH_X, -185, -PITCH_X + 169, -181, 235, 240, 235);
    draw_ground_rect(30, -PITCH_X, 181, -PITCH_X + 169, 185, 235, 240, 235);

    draw_ground_rect(30, PITCH_X - 169, -185, PITCH_X - 165, 185, 235, 240, 235);
    draw_ground_rect(30, PITCH_X - 169, -185, PITCH_X, -181, 235, 240, 235);
    draw_ground_rect(30, PITCH_X - 169, 181, PITCH_X, 185, 235, 240, 235);

    /* Vallas publicitarias y tribuna norte */
    for (i = -5; i <= 5; i++) {
        int bx = i * 115;
        unsigned char ar = (i & 1) ? 210 : 35;
        unsigned char ag = (i & 1) ? 45  : 85;
        unsigned char ab = (i & 1) ? 45  : 195;
        draw_box_3d(20, bx, 8, PITCH_Z + 45, 54, 8, 4, ar, ag, ab);
        /* Gradas escalonadas con publico animado */
        int jump = (state == STATE_GOAL_CELEBRATION) ? iabs(rsin(frame_tick * 250 + i * 300) >> 10) : 0;
        draw_box_3d(25, bx, 24, PITCH_Z + 85, 56, 16, 22, 65, 72, 85);
        draw_box_3d(25, bx, 46, PITCH_Z + 125, 56, 22, 22, 55, 62, 75);
        draw_box_3d(20, bx - 22, 42 + jump, PITCH_Z + 82, 8, 5, 6, 235, 195, 70);
        draw_box_3d(20, bx + 22, 42 + jump, PITCH_Z + 82, 8, 5, 6, 235, 75, 75);
    }

    /* Porterias 3D (Izquierda -PITCH_X y Derecha +PITCH_X) */
    int side;
    for (side = -1; side <= 1; side += 2) {
        int gx = side * PITCH_X;
        int back_x = gx + side * GOAL_D;
        int rip = (net_ripple > 0 && net_side == side) ? ((rsin(net_ripple * 500) * 5) >> 12) : 0;

        /* Postes y travesano blancos */
        draw_box_3d(-4, gx, GOAL_H >> 1, -GOAL_Z, 2, GOAL_H >> 1, 2, 245, 245, 250);
        draw_box_3d(-4, gx, GOAL_H >> 1,  GOAL_Z, 2, GOAL_H >> 1, 2, 245, 245, 250);
        draw_box_3d(-4, gx, GOAL_H, 0, 2, 2, GOAL_Z + 2, 245, 245, 250);

        /* Red trasera y laterales semivivos */
        draw_box_3d(0, back_x + rip, GOAL_H >> 1, 0, 1, GOAL_H >> 1, GOAL_Z, 195, 205, 215);
        draw_box_3d(0, (gx + back_x) >> 1, GOAL_H, 0, GOAL_D >> 1, 1, GOAL_Z, 195, 205, 215);
        draw_box_3d(0, (gx + back_x) >> 1, GOAL_H >> 1, -GOAL_Z, GOAL_D >> 1, GOAL_H >> 1, 1, 185, 195, 205);
        draw_box_3d(0, (gx + back_x) >> 1, GOAL_H >> 1,  GOAL_Z, GOAL_D >> 1, GOAL_H >> 1, 1, 185, 195, 205);
    }
}

static void render_players_and_ball(void) {
    int t, i;
    for (t = 0; t < 2; t++) {
        const TeamData *td = &TEAMS[team_id[t]];
        for (i = 0; i < TEAM_SIZE; i++) {
            Footballer *fp = &players[t][i];
            int px = fp->x >> 12;
            int pz = fp->z >> 12;
            int py = 0;
            int leg = (rsin(fp->anim) * 4) >> 12;

            /* Portero tiene uniforme distinto */
            unsigned char sr = (i == 0) ? (t == 0 ? 45 : 225) : td->r1;
            unsigned char sg = (i == 0) ? (t == 0 ? 210 : 120) : td->g1;
            unsigned char sb = (i == 0) ? (t == 0 ? 95 : 35) : td->b1;

            if (fp->dive_timer > 0) {
                /* Portero estirado en el aire */
                py = 10;
                draw_ground_rect(10, px - 12, pz - 5, px + 12, pz + 5, 18, 65, 24);
                draw_box_3d(0, px, py + 4, pz, 4, 4, 11, sr, sg, sb);
                draw_box_3d(0, px, py + 4, pz + fp->dive_dir * 13, 3, 3, 3, 225, 175, 135);
                continue;
            }

            if (fp->slide_timer > 0) {
                /* Barrida por el suelo */
                draw_ground_rect(10, px - 10, pz - 5, px + 10, pz + 5, 18, 65, 24);
                draw_box_3d(0, px, 4, pz, 10, 3, 4, sr, sg, sb);
                continue;
            }

            /* Sombra en el cesped */
            draw_ground_rect(12, px - 6, pz - 6, px + 6, pz + 6, 18, 68, 25);

            /* Piernas */
            draw_box_3d(0, px - 2, 5, pz + leg, 2, 5, 2, td->r2, td->g2, td->b2);
            draw_box_3d(0, px + 2, 5, pz - leg, 2, 5, 2, td->r2, td->g2, td->b2);

            /* Camiseta / Torso */
            draw_box_3d(0, px, 14, pz, 5, 5, 3, sr, sg, sb);

            /* Cabeza */
            draw_box_3d(0, px, 23, pz, 4, 4, 4, 225, 175, 135);

            /* Cursor triangular estilo ISS 2 sobre el jugador activo */
            int is_p1 = (t == 0 && ctrl_idx[0] == i);
            int is_p2 = ((game_mode == MODE_FRIENDLY_2P && t == 1 && ctrl_idx[1] == i) ||
                         (game_mode == MODE_COOP_2P && t == 0 && ctrl_idx[1] == i));
            if (is_p1) {
                int bob = (rsin(frame_tick * 160) * 2) >> 12;
                draw_box_3d(-8, px, 35 + bob, pz, 4, 2, 2, 255, 65, 65);
            } else if (is_p2) {
                int bob = (rsin(frame_tick * 160) * 2) >> 12;
                draw_box_3d(-8, px, 35 + bob, pz, 4, 2, 2, 70, 175, 255);
            }
        }
    }

    /* Balon 3D y su sombra */
    int bx = ball.x >> 12;
    int by = ball.y >> 12;
    int bz = ball.z >> 12;
    draw_ground_rect(8, bx - 4, bz - 4, bx + 4, bz + 4, 15, 58, 20);
    draw_box_3d(-6, bx, by + 3, bz, 3, 3, 3, 250, 250, 252);
}

/* --- Inicializacion de partido y formaciones --- */
static void setup_formations(int kickoff_team) {
    /* Formacion 1-2-2-2 equilibrada */
    static const int FORM_X[TEAM_SIZE] = { -585, -390, -390, -170, -170, -35, -35 };
    static const int FORM_Z[TEAM_SIZE] = {    0, -145,  145, -175,  175, -65,  65 };
    int t, i;
    for (t = 0; t < 2; t++) {
        int dir = (t == 0) ? 1 : -1;
        for (i = 0; i < TEAM_SIZE; i++) {
            int fx = FORM_X[i] * dir;
            int fz = FORM_Z[i] * dir;
            players[t][i].home_x = fx << 12;
            players[t][i].home_z = fz << 12;
            players[t][i].x = fx << 12;
            players[t][i].z = fz << 12;
            players[t][i].vx = 0;
            players[t][i].vz = 0;
            players[t][i].yaw = (t == 0) ? 0 : 2048;
            players[t][i].anim = 0;
            players[t][i].slide_timer = 0;
            players[t][i].dive_timer = 0;
            players[t][i].role = (i == 0) ? 0 : (i <= 2 ? 1 : (i <= 4 ? 2 : 3));
        }
    }

    ball.x = 0;
    ball.y = 0;
    ball.z = 0;
    ball.vx = 0;
    ball.vy = 0;
    ball.vz = 0;
    ball.owner_team = kickoff_team;
    ball.owner_idx = 6;
    players[kickoff_team][6].x = 0;
    players[kickoff_team][6].z = 0;

    ctrl_idx[0] = 6;
    ctrl_idx[1] = 6;
    charge_power[0] = charge_power[1] = 0;
    charge_type[0] = charge_type[1] = 0;
    cam_x = 0;
    cam_z = 0;
}

static void start_new_match(void) {
    score[0] = 0;
    score[1] = 0;
    half = 1;
    match_clock = 0;
    clock_sub = 0;
    net_ripple = 0;

    if (game_mode == MODE_PENALTY_MODE) {
        pen_turn = 0;
        pen_shot_num[0] = pen_shot_num[1] = 0;
        pen_score[0] = pen_score[1] = 0;
        pen_aim = 0;
        pen_keeper = 0;
        pen_phase = 0;
        state_timer = 0;
        state = STATE_PENALTIES;
        show_banner("TANDA DE PENALES!", 70);
        return;
    }

    setup_formations(0);
    state = STATE_MATCH;
    show_banner("PRIMER TIEMPO!", 65);
}

/* --- Logica estilo ISS 2: seleccion de jugador, pases, tiros e IA --- */
static int find_nearest_player(int team, int tx, int tz, int exclude_idx) {
    int i, best = 1, best_d = 99999999;
    for (i = 1; i < TEAM_SIZE; i++) {
        if (i == exclude_idx) continue;
        int d = dist2d(players[team][i].x >> 12, players[team][i].z >> 12, tx >> 12, tz >> 12);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

static int find_pass_target(int team, int passer_idx, int yaw, int through_ball) {
    Footballer *src = &players[team][passer_idx];
    int fx = rcos(yaw);
    int fz = rsin(yaw);
    int i, best = -1, best_score = -999999;

    for (i = 0; i < TEAM_SIZE; i++) {
        if (i == passer_idx) continue;
        int dx = (players[team][i].x - src->x) >> 12;
        int dz = (players[team][i].z - src->z) >> 12;
        int d = dist2d(0, 0, dx, dz);
        if (d < 35 || d > 560) continue;
        int dot = (dx * fx + dz * fz) / (d + 1);
        if (dot > 1400) {
            int sc = dot - d * 2 + (through_ball ? ((team == 0 ? dx : -dx) * 3) : 0);
            if (sc > best_score) {
                best_score = sc;
                best = i;
            }
        }
    }
    if (best < 0) best = find_nearest_player(team, src->x, src->z, passer_idx);
    return best;
}

static void kick_ball(int team, int idx, int tx, int tz, int speed, int loft_vy) {
    Footballer *fp = &players[team][idx];
    int dx = (tx - ball.x) >> 12;
    int dz = (tz - ball.z) >> 12;
    int d = dist2d(0, 0, dx, dz);
    if (d < 1) d = 1;

    ball.owner_team = -1;
    ball.owner_idx = -1;
    ball.last_touch_team = team;
    ball.vx = ((dx * speed) / d) << 8;
    ball.vz = ((dz * speed) / d) << 8;
    ball.vy = loft_vy;
    fp->yaw = atan2_psx(dx, dz);
}

static void handle_human_player(int pad_idx, int team) {
    unsigned int btn = pad_curr[pad_idx];
    unsigned int prs = btn & ~pad_prev[pad_idx];
    int pidx = ctrl_idx[pad_idx];
    Footballer *fp = &players[team][pidx];
    const TeamData *td = &TEAMS[team_id[team]];

    if (fp->slide_timer > 0) {
        fp->slide_timer--;
        fp->x += fp->vx;
        fp->z += fp->vz;
        return;
    }

    /* L1: Cambiar al jugador mas cercano al balon (clasico ISS 2) */
    if (prs & PAD_L1) {
        int ex = (game_mode == MODE_COOP_2P) ? ctrl_idx[1 - pad_idx] : -1;
        ctrl_idx[pad_idx] = find_nearest_player(team, ball.x, ball.z, ex);
        pidx = ctrl_idx[pad_idx];
        fp = &players[team][pidx];
    }

    /* Direccion con cruceta */
    int mx = ((btn & PAD_RIGHT) ? 1 : 0) - ((btn & PAD_LEFT) ? 1 : 0);
    int mz = ((btn & PAD_UP) ? 1 : 0) - ((btn & PAD_DOWN) ? 1 : 0);

    int has_ball = (ball.owner_team == team && ball.owner_idx == pidx);
    int sprint = (btn & PAD_R1) ? 1 : 0;
    int base_spd = (10 + (td->spd >> 4)) * 230;
    if (sprint) base_spd = (base_spd * 128) / 100;
    if (has_ball) base_spd = (base_spd * 92) / 100;

    if (mx != 0 || mz != 0) {
        if (mx != 0 && mz != 0) base_spd = (base_spd * 72) / 100;
        fp->vx = mx * base_spd;
        fp->vz = mz * base_spd;
        fp->x += fp->vx;
        fp->z += fp->vz;
        fp->yaw = atan2_psx(mx, mz);
        fp->anim += sprint ? 340 : 230;
    } else {
        fp->vx = 0;
        fp->vz = 0;
    }

    /* Mantener jugador dentro de limites del estadio */
    if (fp->x < -(PITCH_X + 25) << 12) fp->x = -(PITCH_X + 25) << 12;
    if (fp->x >  (PITCH_X + 25) << 12) fp->x =  (PITCH_X + 25) << 12;
    if (fp->z < -(PITCH_Z + 25) << 12) fp->z = -(PITCH_Z + 25) << 12;
    if (fp->z >  (PITCH_Z + 25) << 12) fp->z =  (PITCH_Z + 25) << 12;

    if (has_ball) {
        /* El balon rueda ligeramente delante de los pies */
        int drible_off = sprint ? 14 : 9;
        int tx = fp->x + ((rcos(fp->yaw) * drible_off));
        int tz = fp->z + ((rsin(fp->yaw) * drible_off));
        ball.x += (tx - ball.x) >> 1;
        ball.z += (tz - ball.z) >> 1;

        /* X: Pase corto al pie */
        if (prs & PAD_CROSS) {
            int tgt = find_pass_target(team, pidx, fp->yaw, 0);
            kick_ball(team, pidx, players[team][tgt].x, players[team][tgt].z, 46 + (td->pas >> 3), 800);
            if (game_mode != MODE_COOP_2P || pad_idx == 0) ctrl_idx[pad_idx] = tgt;
            charge_power[pad_idx] = 0;
        }
        /* Triangulo: Pase al hueco adelantado */
        else if (prs & PAD_TRIANGLE) {
            int tgt = find_pass_target(team, pidx, fp->yaw, 1);
            int lead = (team == 0) ? (95 << 12) : -(95 << 12);
            kick_ball(team, pidx, players[team][tgt].x + lead, players[team][tgt].z, 52 + (td->pas >> 3), 1200);
            if (game_mode != MODE_COOP_2P || pad_idx == 0) ctrl_idx[pad_idx] = tgt;
            charge_power[pad_idx] = 0;
        }
        /* Cuadrado: Cargar barra de tiro (ISS 2) */
        else if (btn & PAD_SQUARE) {
            charge_type[pad_idx] = 1;
            charge_power[pad_idx] += 5;
            if (charge_power[pad_idx] > 100) charge_power[pad_idx] = 100;
        } else if (charge_type[pad_idx] == 1 && charge_power[pad_idx] > 0) {
            int goal_x = (team == 0) ? (PITCH_X << 12) : -(PITCH_X << 12);
            int aim_z = fp->z + (rsin(fp->yaw) * 45);
            if (aim_z < -(GOAL_Z - 6) << 12) aim_z = -(GOAL_Z - 6) << 12;
            if (aim_z >  (GOAL_Z - 6) << 12) aim_z =  (GOAL_Z - 6) << 12;
            int pwr = charge_power[pad_idx];
            int spd = 55 + ((pwr * (td->sht + 20)) / 180);
            int lift = 1400 + (pwr * 42);
            kick_ball(team, pidx, goal_x, aim_z, spd, lift);
            charge_power[pad_idx] = 0;
            charge_type[pad_idx] = 0;
        }
        /* Circulo: Centro elevado */
        else if (btn & PAD_CIRCLE) {
            charge_type[pad_idx] = 2;
            charge_power[pad_idx] += 6;
            if (charge_power[pad_idx] > 100) charge_power[pad_idx] = 100;
        } else if (charge_type[pad_idx] == 2 && charge_power[pad_idx] > 0) {
            int cross_x = (team == 0) ? ((PITCH_X - 110) << 12) : (-(PITCH_X - 110) << 12);
            int pwr = charge_power[pad_idx];
            kick_ball(team, pidx, cross_x, 0, 48 + (pwr >> 2), 6800 + pwr * 35);
            charge_power[pad_idx] = 0;
            charge_type[pad_idx] = 0;
        }
    } else {
        charge_power[pad_idx] = 0;
        charge_type[pad_idx] = 0;

        /* Defensa: Circulo = Barrida */
        if (prs & PAD_CIRCLE) {
            fp->slide_timer = 14;
            fp->vx = (rcos(fp->yaw) * 3400) >> 12;
            fp->vz = (rsin(fp->yaw) * 3400) >> 12;
        }
        /* Triangulo = Sacar al portero */
        if (btn & PAD_TRIANGLE) {
            Footballer *gk = &players[team][0];
            int dx = (ball.x - gk->x) >> 12;
            int dz = (ball.z - gk->z) >> 12;
            int d = dist2d(0, 0, dx, dz);
            if (d > 4) {
                gk->x += ((dx * 2600) / d);
                gk->z += ((dz * 2600) / d);
            }
        }
    }
}

static void update_team_ai(int team) {
    const TeamData *td = &TEAMS[team_id[team]];
    int i;
    int human_team = (team == 0) || (team == 1 && game_mode == MODE_FRIENDLY_2P);
    int chaser = find_nearest_player(team, ball.x, ball.z, -1);

    for (i = 0; i < TEAM_SIZE; i++) {
        Footballer *fp = &players[team][i];
        if (team == 0 && (ctrl_idx[0] == i || (game_mode == MODE_COOP_2P && ctrl_idx[1] == i))) continue;
        if (team == 1 && game_mode == MODE_FRIENDLY_2P && ctrl_idx[1] == i) continue;

        /* Portero (indice 0) */
        if (i == 0) {
            if (fp->dive_timer > 0) {
                fp->dive_timer--;
                fp->z += fp->dive_dir * 2600;
                continue;
            }
            int gx = (team == 0) ? -(PITCH_X - 18) : (PITCH_X - 18);
            int target_z = (ball.z >> 12) / 3;
            if (target_z < -(GOAL_Z - 10)) target_z = -(GOAL_Z - 10);
            if (target_z >  (GOAL_Z - 10)) target_z =  (GOAL_Z - 10);

            int dx = (gx << 12) - fp->x;
            int dz = (target_z << 12) - fp->z;
            fp->x += dx >> 4;
            fp->z += dz >> 3;

            /* Estirada si el balon viene rapido hacia el arco */
            int danger = (team == 0 && ball.vx < -40000 && (ball.x >> 12) < -360) ||
                         (team == 1 && ball.vx >  40000 && (ball.x >> 12) >  360);
            if (danger && iabs((ball.z >> 12) - (fp->z >> 12)) > 14 && iabs(ball.z >> 12) < GOAL_Z + 20) {
                fp->dive_dir = (ball.z > fp->z) ? 1 : -1;
                fp->dive_timer = 16;
            }
            continue;
        }

        /* Si la CPU tiene el balon */
        if (!human_team && ball.owner_team == team && ball.owner_idx == i) {
            int goal_x = (team == 0) ? (PITCH_X << 12) : -(PITCH_X << 12);
            int d_goal = dist2d(fp->x >> 12, fp->z >> 12, goal_x >> 12, 0);

            /* Avanzar hacia el arco rival */
            int dx = (goal_x - fp->x) >> 12;
            int dz = -fp->z >> 12;
            int d = dist2d(0, 0, dx, dz);
            if (d > 1) {
                int spd = (10 + (td->spd >> 4)) * 210;
                fp->x += (dx * spd) / d;
                fp->z += (dz * spd) / d;
                fp->yaw = atan2_psx(dx, dz);
                fp->anim += 230;
            }
            ball.x = fp->x + (rcos(fp->yaw) * 10);
            ball.z = fp->z + (rsin(fp->yaw) * 10);

            /* Decidir pase o disparo */
            if (d_goal < 230 && (next_rand() & 15) == 0) {
                int aim_z = (((int)(next_rand() & 127) - 64)) << 12;
                kick_ball(team, i, goal_x, aim_z, 58 + (td->sht >> 3), 1800);
            } else if ((next_rand() & 31) == 0) {
                int tgt = find_pass_target(team, i, fp->yaw, 0);
                if (tgt != i) kick_ball(team, i, players[team][tgt].x, players[team][tgt].z, 46, 800);
            }
            continue;
        }

        /* Movimiento tactico sin balon */
        int tx, tz;
        if (i == chaser && (!human_team || ball.owner_team != team)) {
            tx = ball.x;
            tz = ball.z;
        } else {
            int shift_x = ((ball.x >> 12) * 3) >> 2;
            int shift_z = ((ball.z >> 12) * 2) >> 2;
            tx = fp->home_x + (shift_x << 12);
            tz = fp->home_z + (shift_z << 12);
        }

        int dx = (tx - fp->x) >> 12;
        int dz = (tz - fp->z) >> 12;
        int d = dist2d(0, 0, dx, dz);
        if (d > 8) {
            int spd = (9 + (td->spd >> 4)) * 195;
            fp->x += (dx * spd) / d;
            fp->z += (dz * spd) / d;
            fp->yaw = atan2_psx(dx, dz);
            fp->anim += 200;
        }
    }
}

static void update_ball_and_rules(void) {
    int t, i;
    if (net_ripple > 0) net_ripple--;

    if (ball.owner_team < 0) {
        ball.x += ball.vx;
        ball.y += ball.vy;
        ball.z += ball.vz;

        /* Rozamiento cesped / aire */
        ball.vx = (ball.vx * 124) >> 7;
        ball.vz = (ball.vz * 124) >> 7;
        if (ball.y > 0 || ball.vy > 0) {
            ball.vy -= 420;
            if (ball.y <= 0) {
                ball.y = 0;
                ball.vy = (-ball.vy) >> 1;
                if (ball.vy < 900) ball.vy = 0;
            }
        }
    }

    /* Deteccion de control / robo de balon */
    int bx = ball.x >> 12;
    int by = ball.y >> 12;
    int bz = ball.z >> 12;

    if (by < 22) {
        for (t = 0; t < 2; t++) {
            for (i = 0; i < TEAM_SIZE; i++) {
                if (ball.owner_team == t && ball.owner_idx == i) continue;
                Footballer *fp = &players[t][i];
                int d = dist2d(bx, bz, fp->x >> 12, fp->z >> 12);
                int reach = (fp->slide_timer > 0) ? 18 : 12;
                if (d < reach) {
                    /* Si lo tenia el rival, hace falta estar cerca o barrer */
                    if (ball.owner_team >= 0 && ball.owner_team != t) {
                        if (fp->slide_timer == 0 && (next_rand() & 7) != 0) continue;
                    }
                    ball.owner_team = t;
                    ball.owner_idx = i;
                    ball.last_touch_team = t;
                    ball.vx = ball.vy = ball.vz = 0;

                    if (t == 0) {
                        if (game_mode != MODE_COOP_2P || ctrl_idx[1] != i) ctrl_idx[0] = i;
                    } else if (game_mode == MODE_FRIENDLY_2P) {
                        ctrl_idx[1] = i;
                    }
                    break;
                }
            }
        }
    }

    /* Comprobar GOLES y SAQUES */
    if (iabs(bz) < GOAL_Z && by < GOAL_H) {
        if (bx > PITCH_X + 6) {
            score[0]++;
            net_ripple = 35;
            net_side = 1;
            set_team = 1;
            state = STATE_GOAL_CELEBRATION;
            state_timer = 95;
            show_banner("GOOOOL!", 90);
            return;
        }
        if (bx < -(PITCH_X + 6)) {
            score[1]++;
            net_ripple = 35;
            net_side = -1;
            set_team = 0;
            state = STATE_GOAL_CELEBRATION;
            state_timer = 95;
            show_banner("GOOOOL!", 90);
            return;
        }
    }

    /* Saque de banda */
    if (bz < -PITCH_Z || bz > PITCH_Z) {
        set_type = SET_THROW_IN;
        set_team = 1 - ball.last_touch_team;
        set_x = bx;
        set_z = (bz < 0) ? -(PITCH_Z - 6) : (PITCH_Z - 6);
        state = STATE_SET_PIECE;
        state_timer = 35;
        show_banner("SAQUE DE BANDA", 35);
        return;
    }

    /* Saque de puerta o Corner */
    if (bx < -PITCH_X || bx > PITCH_X) {
        int defending_team = (bx < 0) ? 0 : 1;
        if (ball.last_touch_team != defending_team) {
            set_type = SET_GOAL_KICK;
            set_team = defending_team;
            set_x = (bx < 0) ? -(PITCH_X - 45) : (PITCH_X - 45);
            set_z = 0;
            show_banner("SAQUE DE META", 35);
        } else {
            set_type = SET_CORNER;
            set_team = 1 - defending_team;
            set_x = (bx < 0) ? -(PITCH_X - 8) : (PITCH_X - 8);
            set_z = (bz < 0) ? -(PITCH_Z - 8) : (PITCH_Z - 8);
            show_banner("TIRO DE ESQUINA", 35);
        }
        state = STATE_SET_PIECE;
        state_timer = 35;
    }
}

/* --- Logica de Penales --- */
static void update_penalties(void) {
    unsigned int p0 = pad_curr[0] & ~pad_prev[0];
    unsigned int p1 = pad_curr[1] & ~pad_prev[1];
    int shooter_is_p1 = (pen_turn == 0);
    int shooter_is_p2 = (pen_turn == 1 && game_mode == MODE_FRIENDLY_2P);

    if (pen_phase == 0) {
        /* Posicionar balon y portero en el area derecha */
        ball.x = (PITCH_X - 115) << 12;
        ball.y = 0;
        ball.z = 0;
        ball.vx = ball.vy = ball.vz = 0;
        players[1 - pen_turn][0].x = (PITCH_X - 12) << 12;
        players[1 - pen_turn][0].z = 0;
        players[1 - pen_turn][0].dive_timer = 0;
        players[pen_turn][6].x = (PITCH_X - 135) << 12;
        players[pen_turn][6].z = 0;

        if (shooter_is_p1) {
            if (p0 & PAD_UP)   pen_aim = 1;
            if (p0 & PAD_DOWN) pen_aim = -1;
            if (p0 & PAD_SQUARE) {
                pen_keeper = ((int)(next_rand() % 3)) - 1;
                pen_phase = 1;
                state_timer = 24;
                ball.vx = 52000;
                ball.vz = pen_aim * 19500;
                ball.vy = 2400;
                players[1 - pen_turn][0].dive_dir = pen_keeper;
                players[1 - pen_turn][0].dive_timer = 22;
            }
        } else if (shooter_is_p2) {
            if (p1 & PAD_UP)   pen_aim = 1;
            if (p1 & PAD_DOWN) pen_aim = -1;
            if (p0 & PAD_UP)   pen_keeper = 1;
            if (p0 & PAD_DOWN) pen_keeper = -1;
            if (p1 & PAD_SQUARE) {
                pen_phase = 1;
                state_timer = 24;
                ball.vx = 52000;
                ball.vz = pen_aim * 19500;
                ball.vy = 2400;
                players[1 - pen_turn][0].dive_dir = pen_keeper;
                players[1 - pen_turn][0].dive_timer = 22;
            }
        } else {
            /* CPU patea, P1 ataja */
            if (p0 & PAD_UP)   pen_keeper = 1;
            if (p0 & PAD_DOWN) pen_keeper = -1;
            state_timer++;
            if (state_timer > 45) {
                pen_aim = ((int)(next_rand() % 3)) - 1;
                pen_phase = 1;
                state_timer = 24;
                ball.vx = 52000;
                ball.vz = pen_aim * 19500;
                ball.vy = 2400;
                players[1 - pen_turn][0].dive_dir = pen_keeper;
                players[1 - pen_turn][0].dive_timer = 22;
            }
        }
    } else if (pen_phase == 1) {
        ball.x += ball.vx;
        ball.y += ball.vy;
        ball.z += ball.vz;
        if (players[1 - pen_turn][0].dive_timer > 0) {
            players[1 - pen_turn][0].dive_timer--;
            players[1 - pen_turn][0].z += pen_keeper * 2700;
        }
        state_timer--;
        if (state_timer <= 0) {
            pen_shot_num[pen_turn]++;
            if (pen_aim == pen_keeper) {
                show_banner("ATAJADO!", 45);
            } else {
                pen_score[pen_turn]++;
                net_ripple = 25;
                net_side = 1;
                show_banner("GOL DE PENAL!", 45);
            }
            pen_phase = 2;
            state_timer = 45;
        }
    } else {
        state_timer--;
        if (state_timer <= 0) {
            if (pen_shot_num[0] >= 5 && pen_shot_num[1] >= 5 && pen_score[0] != pen_score[1]) {
                score[0] = pen_score[0];
                score[1] = pen_score[1];
                state = STATE_FULLTIME;
            } else {
                pen_turn = 1 - pen_turn;
                pen_aim = 0;
                pen_keeper = 0;
                pen_phase = 0;
                state_timer = 0;
            }
        }
    }
}

/* --- Torneos: Copa y Liga --- */
static void init_cup(void) {
    int i, idx = 1;
    cup_teams[0] = team_id[0];
    for (i = 0; i < NUM_TEAMS && idx < 8; i++) {
        if (i != team_id[0]) cup_teams[idx++] = i;
    }
    cup_round = 0;
    team_id[1] = cup_teams[1];
}

static void init_league(void) {
    int i, idx = 1;
    league_teams[0] = team_id[0];
    for (i = 0; i < NUM_TEAMS && idx < 6; i++) {
        if (i != team_id[0]) {
            league_teams[idx] = i;
            idx++;
        }
    }
    for (i = 0; i < 6; i++) {
        league_pts[i] = league_gf[i] = league_ga[i] = 0;
    }
    league_round = 0;
    team_id[1] = league_teams[1];
}

static void advance_tournament_after_match(void) {
    if (game_mode == MODE_CUP) {
        if (score[0] <= score[1]) {
            /* Eliminado */
            state = STATE_MENU;
            return;
        }
        int matches = 4 >> cup_round;
        int m;
        cup_results[0][0] = score[0];
        cup_results[0][1] = score[1];
        for (m = 1; m < matches; m++) {
            int g1 = next_rand() & 3;
            int g2 = next_rand() & 3;
            if (g1 == g2) g1++;
            cup_results[m][0] = g1;
            cup_results[m][1] = g2;
            cup_teams[m] = (g1 > g2) ? cup_teams[m * 2] : cup_teams[m * 2 + 1];
        }
        cup_round++;
        if (cup_round >= 3) {
            state = STATE_TOURNAMENT_VIEW;
            return;
        }
        team_id[1] = cup_teams[1];
        state = STATE_TOURNAMENT_VIEW;
    } else if (game_mode == MODE_LEAGUE) {
        int opp_slot = league_round + 1;
        league_gf[0] += score[0];
        league_ga[0] += score[1];
        league_gf[opp_slot] += score[1];
        league_ga[opp_slot] += score[0];
        if (score[0] > score[1]) league_pts[0] += 3;
        else if (score[0] == score[1]) { league_pts[0]++; league_pts[opp_slot]++; }
        else league_pts[opp_slot] += 3;

        /* Simular otros 2 partidos de la jornada */
        int k;
        for (k = 1; k < 6; k++) {
            if (k == opp_slot) continue;
            int g = next_rand() & 3;
            league_pts[k] += (g == 0) ? 0 : (g == 1 ? 1 : 3);
            league_gf[k] += g;
        }
        league_round++;
        if (league_round < 5) team_id[1] = league_teams[league_round + 1];
        state = STATE_TOURNAMENT_VIEW;
    } else {
        state = STATE_MENU;
    }
}

/* --- HUD de Partido estilo ISS 2 (Marcador, Barra Potencia, Radar) --- */
static void draw_match_hud(void) {
    const TeamData *t0 = &TEAMS[team_id[0]];
    const TeamData *t1 = &TEAMS[team_id[1]];
    char buf[32];

    /* Marcador superior izquierdo estilo TV */
    draw_panel(0, 12, 10, 118, 22, 14, 18, 28, 0);
    draw_tile_2d(0, 16, 14, 5, 14, t0->r1, t0->g1, t0->b1, 0);
    draw_tile_2d(0, 121, 14, 5, 14, t1->r1, t1->g1, t1->b1, 0);

    if (state == STATE_PENALTIES) {
        sprintf(buf, "%s %d-%d %s", t0->code, pen_score[0], pen_score[1], t1->code);
        draw_text(0, 24, 17, buf, 255, 255, 255, 1);
        draw_panel(0, 232, 10, 74, 22, 14, 18, 28, 0);
        draw_text(0, 242, 17, "PENALES", 255, 225, 70, 1);
    } else {
        sprintf(buf, "%s %d-%d %s", t0->code, score[0], score[1], t1->code);
        draw_text(0, 24, 17, buf, 255, 255, 255, 1);

        int mins = match_clock / 60;
        if (half == 2) mins += 45;
        sprintf(buf, "%dT %02d:00", half, mins);
        draw_panel(0, 234, 10, 72, 22, 14, 18, 28, 0);
        draw_text(0, 240, 17, buf, 160, 235, 160, 1);
    }

    /* Radar central inferior (clasico ISS 2) */
    int rx = 122, ry = 194, rw = 76, rh = 38;
    draw_panel(0, rx, ry, rw, rh, 22, 75, 32, 0);
    draw_tile_2d(0, rx + rw / 2, ry, 1, rh, 180, 220, 180, 0);
    int t, i;
    for (t = 0; t < 2; t++) {
        for (i = 0; i < TEAM_SIZE; i++) {
            int px = rx + ((players[t][i].x >> 12) + PITCH_X) * rw / (PITCH_X * 2);
            int pz = ry + rh - (((players[t][i].z >> 12) + PITCH_Z) * rh / (PITCH_Z * 2));
            draw_tile_2d(0, px - 1, pz - 1, 2, 2, t == 0 ? 255 : 70, t == 0 ? 80 : 185, t == 0 ? 80 : 255, 0);
        }
    }
    int bpx = rx + ((ball.x >> 12) + PITCH_X) * rw / (PITCH_X * 2);
    int bpz = ry + rh - (((ball.z >> 12) + PITCH_Z) * rh / (PITCH_Z * 2));
    draw_tile_2d(0, bpx - 1, bpz - 1, 3, 3, 255, 245, 70, 0);

    /* Barra de potencia Jugador 1 (abajo izquierda) */
    draw_panel(0, 12, 212, 96, 18, 14, 18, 28, 0);
    draw_text(0, 16, 217, t0->code, 255, 100, 100, 1);
    if (charge_power[0] > 0) {
        int bw = (charge_power[0] * 56) / 100;
        draw_tile_2d(0, 46, 217, bw, 8, charge_power[0] > 75 ? 255 : 70, charge_power[0] > 75 ? 60 : 230, 50, 0);
    }

    /* Barra de potencia Jugador 2 (abajo derecha) */
    if (game_mode == MODE_FRIENDLY_2P || game_mode == MODE_COOP_2P) {
        const char *c2 = (game_mode == MODE_COOP_2P) ? "P2" : t1->code;
        draw_panel(0, 212, 212, 96, 18, 14, 18, 28, 0);
        draw_text(0, 216, 217, c2, 90, 185, 255, 1);
        if (charge_power[1] > 0) {
            int bw = (charge_power[1] * 56) / 100;
            draw_tile_2d(0, 246, 217, bw, 8, charge_power[1] > 75 ? 255 : 70, charge_power[1] > 75 ? 60 : 230, 50, 0);
        }
    }

    /* Banner central (GOOOOL, TIRO DE ESQUINA, etc.) */
    if (banner_timer > 0) {
        banner_timer--;
        int len = strlen(banner_text) * 16;
        int bx = (SCR_W - len) / 2;
        draw_panel(0, bx - 10, 96, len + 20, 32, 16, 22, 36, 1);
        draw_text(0, bx, 104, banner_text, 255, 230, 65, 2);
    }
}

/* --- Pantallas de Menu, Seleccion, Torneos y Pausa --- */
static void draw_main_menu(void) {
    int bob = (rsin(frame_tick * 56) * 3) >> 12;

    draw_panel(0, 34, 14 + bob, 252, 46, 14, 20, 34, 1);
    draw_text(0, 64, 21 + bob, "ISS PSX", 255, 225, 60, 3);
    draw_text(0, 98, 48 + bob, "EVOLUTION EDITION", 130, 220, 255, 1);

    draw_panel(0, 46, 70, 228, 134, 14, 18, 28, 0);

    static const char *OPTS[6] = {
        "AMISTOSO 1 JUGADOR",
        "AMISTOSO 2P VERSUS",
        "COOPERATIVO 2P VS CPU",
        "COPA INTERNACIONAL",
        "LIGA MUNDIAL",
        "TANDA DE PENALES"
    };
    int i;
    for (i = 0; i < 6; i++) {
        int oy = 78 + i * 20;
        if (menu_cursor == i) {
            draw_panel(0, 54, oy - 2, 212, 16, 42, 85, 52, 1);
            draw_tile_2d(0, 60, oy + 2, 7, 7, 255, 225, 65, 0);
            draw_text(0, 74, oy + 2, OPTS[i], 255, 255, 255, 1);
        } else {
            draw_text(0, 74, oy + 2, OPTS[i], 180, 190, 205, 1);
        }
    }

    draw_panel(0, 24, 212, 272, 18, 12, 16, 24, 0);
    draw_text(0, 34, 217, "X: ELEGIR   CRUCETA: MOVER", 215, 225, 240, 1);
}

static void draw_team_select(void) {
    draw_panel(0, 24, 16, 272, 206, 14, 18, 30, 1);
    draw_text(0, 76, 24, select_step == 0 ? "ELIGE TU EQUIPO" : "ELIGE EQUIPO RIVAL", 255, 225, 70, 1);

    int i;
    for (i = 0; i < NUM_TEAMS; i++) {
        int col = i & 1;
        int row = i >> 1;
        int tx = 36 + col * 130;
        int ty = 44 + row * 17;
        int cur = team_id[select_step];
        if (cur == i) {
            draw_tile_2d(0, tx - 4, ty - 2, 118, 12, 48, 92, 58, 0);
        }
        draw_tile_2d(0, tx, ty, 8, 8, TEAMS[i].r1, TEAMS[i].g1, TEAMS[i].b1, 0);
        draw_text(0, tx + 13, ty, TEAMS[i].name, cur == i ? 255 : 190, cur == i ? 255 : 200, cur == i ? 255 : 210, 1);
    }

    /* Comparativa de estadisticas abajo */
    const TeamData *t0 = &TEAMS[team_id[0]];
    const TeamData *t1 = &TEAMS[team_id[1]];
    char st[48];
    sprintf(st, "%s VEL:%d TIR:%d", t0->code, t0->spd, t0->sht);
    draw_text(0, 36, 186, st, 255, 120, 120, 1);
    sprintf(st, "%s VEL:%d TIR:%d", t1->code, t1->spd, t1->sht);
    draw_text(0, 172, 186, st, 120, 195, 255, 1);
    draw_text(0, 56, 204, "X: CONFIRMAR   TRIANGULO: VOLVER", 210, 220, 235, 1);
}

static void draw_tournament_view(void) {
    char buf[48];
    draw_panel(0, 24, 18, 272, 204, 14, 18, 30, 1);

    if (game_mode == MODE_CUP) {
        draw_text(0, 86, 28, "COPA INTERNACIONAL", 255, 225, 70, 1);
        if (cup_round >= 3) {
            draw_text(0, 74, 88, "CAMPEON DEL MUNDO!", 255, 230, 65, 1);
            draw_text(0, 108, 112, TEAMS[cup_teams[0]].name, 120, 245, 140, 2);
            draw_text(0, 74, 186, "PULSA X PARA CONTINUAR", 220, 230, 245, 1);
        } else {
            const char *rname = (cup_round == 0) ? "CUARTOS DE FINAL" : (cup_round == 1 ? "SEMIFINAL" : "GRAN FINAL");
            draw_text(0, 96, 48, rname, 140, 220, 255, 1);
            int matches = 4 >> cup_round;
            int m;
            for (m = 0; m < matches; m++) {
                sprintf(buf, "%s  VS  %s", TEAMS[cup_teams[m * 2]].name, TEAMS[cup_teams[m * 2 + 1]].name);
                draw_text(0, 54, 76 + m * 22, buf, m == 0 ? 255 : 190, m == 0 ? 245 : 200, m == 0 ? 120 : 210, 1);
            }
            draw_text(0, 74, 188, "PULSA X PARA JUGAR PARTIDO", 220, 230, 245, 1);
        }
    } else {
        draw_text(0, 106, 26, "LIGA MUNDIAL", 255, 225, 70, 1);
        draw_text(0, 42, 46, "EQUIPO        PTS   GF  GC", 150, 220, 255, 1);
        int i;
        for (i = 0; i < 6; i++) {
            sprintf(buf, "%-11s    %2d   %2d  %2d", TEAMS[league_teams[i]].name, league_pts[i], league_gf[i], league_ga[i]);
            draw_text(0, 42, 64 + i * 18, buf, i == 0 ? 255 : 200, i == 0 ? 240 : 210, i == 0 ? 110 : 220, 1);
        }
        if (league_round >= 5) {
            draw_text(0, 68, 186, "LIGA FINALIZADA! PULSA X", 255, 225, 70, 1);
        } else {
            sprintf(buf, "JORNADA %d/5: VS %s (X)", league_round + 1, TEAMS[team_id[1]].name);
            draw_text(0, 46, 188, buf, 220, 235, 250, 1);
        }
    }
}

static void draw_pause_or_ft(int is_ft) {
    char buf[40];
    draw_panel(0, 64, 54, 192, 130, 14, 18, 30, 1);
    if (is_ft) {
        draw_text(0, 104, 66, "FINAL DEL PARTIDO", 255, 225, 70, 1);
        sprintf(buf, "%s %d - %d %s", TEAMS[team_id[0]].code, score[0], score[1], TEAMS[team_id[1]].code);
        draw_text(0, 114, 96, buf, 255, 255, 255, 1);
        draw_text(0, 84, 144, "PULSA X PARA CONTINUAR", 160, 235, 170, 1);
    } else {
        draw_text(0, 138, 66, "PAUSA", 255, 225, 70, 1);
        const char *opts[2] = { "CONTINUAR PARTIDO", "ABANDONAR AL MENU" };
        int i;
        for (i = 0; i < 2; i++) {
            int oy = 96 + i * 28;
            if (pause_cursor == i) {
                draw_panel(0, 74, oy - 4, 172, 20, 42, 85, 52, 1);
                draw_text(0, 88, oy + 2, opts[i], 255, 255, 255, 1);
            } else {
                draw_text(0, 88, oy + 2, opts[i], 185, 195, 210, 1);
            }
        }
    }
}

static void read_pads(void) {
    int i;
    for (i = 0; i < 2; i++) {
        PADTYPE *p = (PADTYPE *)pad_buff[i];
        pad_prev[i] = pad_curr[i];
        if (p->stat == 0 && (p->type == 0x4 || p->type == 0x5 || p->type == 0x7)) {
            pad_curr[i] = ~p->btn;
        } else {
            pad_curr[i] = 0;
        }
    }
}

int main(void) {
    ResetGraph(0);
    InitGeom();

    SetDefDispEnv(&disp[0], 0, 0, SCR_W, SCR_H);
    SetDefDispEnv(&disp[1], 0, SCR_H, SCR_W, SCR_H);
    SetDefDrawEnv(&draw[0], 0, SCR_H, SCR_W, SCR_H);
    SetDefDrawEnv(&draw[1], 0, 0, SCR_W, SCR_H);

    setRGB0(&draw[0], 22, 34, 58);
    setRGB0(&draw[1], 22, 34, 58);
    draw[0].isbg = 1;
    draw[1].isbg = 1;

    InitPAD(pad_buff[0], 34, pad_buff[1], 34);
    StartPAD();
    ChangeClearPAD(0);

    gte_SetGeomOffset(160, 120);
    gte_SetGeomScreen(210);
    setup_formations(0);

    while (1) {
        frame_tick++;
        read_pads();
        unsigned int p0 = pad_curr[0] & ~pad_prev[0];

        ClearOTagR(ot[db], OT_LEN);
        next_pkt = pkt_buf[db];

        if (state == STATE_MENU) {
            if (p0 & PAD_UP)   menu_cursor = (menu_cursor + 5) % 6;
            if (p0 & PAD_DOWN) menu_cursor = (menu_cursor + 1) % 6;
            if (p0 & (PAD_CROSS | PAD_START)) {
                game_mode = menu_cursor;
                select_step = 0;
                state = STATE_TEAM_SELECT;
            }

            /* Estadio 3D girando suavemente de fondo */
            int demo_x = (rcos(frame_tick * 6) * 260) >> 12;
            int demo_z = (rsin(frame_tick * 6) * 110) >> 12;
            setup_stadium_camera(demo_x, demo_z, 85);
            render_stadium();
            render_players_and_ball();
            draw_main_menu();

        } else if (state == STATE_TEAM_SELECT) {
            int max_steps = (game_mode == MODE_FRIENDLY_1P || game_mode == MODE_FRIENDLY_2P ||
                             game_mode == MODE_COOP_2P || game_mode == MODE_PENALTY_MODE) ? 2 : 1;
            if (p0 & PAD_UP)    team_id[select_step] = (team_id[select_step] + NUM_TEAMS - 2) % NUM_TEAMS;
            if (p0 & PAD_DOWN)  team_id[select_step] = (team_id[select_step] + 2) % NUM_TEAMS;
            if (p0 & PAD_LEFT)  team_id[select_step] = (team_id[select_step] + NUM_TEAMS - 1) % NUM_TEAMS;
            if (p0 & PAD_RIGHT) team_id[select_step] = (team_id[select_step] + 1) % NUM_TEAMS;

            if (p0 & PAD_TRIANGLE) {
                if (select_step > 0) select_step--;
                else state = STATE_MENU;
            } else if (p0 & PAD_CROSS) {
                if (select_step + 1 < max_steps) {
                    select_step++;
                    if (team_id[1] == team_id[0]) team_id[1] = (team_id[0] + 1) % NUM_TEAMS;
                } else {
                    if (game_mode == MODE_CUP) {
                        init_cup();
                        state = STATE_TOURNAMENT_VIEW;
                    } else if (game_mode == MODE_LEAGUE) {
                        init_league();
                        state = STATE_TOURNAMENT_VIEW;
                    } else {
                        start_new_match();
                    }
                }
            }

            setup_stadium_camera(0, 0, 90);
            render_stadium();
            draw_team_select();

        } else if (state == STATE_TOURNAMENT_VIEW) {
            if (p0 & PAD_CROSS) {
                if ((game_mode == MODE_CUP && cup_round >= 3) ||
                    (game_mode == MODE_LEAGUE && league_round >= 5)) {
                    state = STATE_MENU;
                } else {
                    start_new_match();
                }
            }
            setup_stadium_camera(0, 0, 90);
            render_stadium();
            draw_tournament_view();

        } else if (state == STATE_MATCH) {
            if (p0 & PAD_START) {
                state = STATE_PAUSE;
                pause_cursor = 0;
            }

            /* Reloj de partido */
            clock_sub++;
            if (clock_sub >= 2) {
                clock_sub = 0;
                match_clock++;
                if (match_clock >= 2700) {
                    if (half == 1) {
                        half = 2;
                        match_clock = 0;
                        setup_formations(1);
                        show_banner("SEGUNDO TIEMPO!", 65);
                    } else {
                        if (game_mode == MODE_CUP && score[0] == score[1]) {
                            pen_turn = 0;
                            pen_shot_num[0] = pen_shot_num[1] = 0;
                            pen_score[0] = pen_score[1] = 0;
                            state = STATE_PENALTIES;
                            show_banner("PENALES!", 60);
                        } else {
                            state = STATE_FULLTIME;
                        }
                    }
                }
            }

            handle_human_player(0, 0);
            if (game_mode == MODE_FRIENDLY_2P) handle_human_player(1, 1);
            else if (game_mode == MODE_COOP_2P) handle_human_player(1, 0);

            update_team_ai(0);
            update_team_ai(1);
            update_ball_and_rules();

            /* Camara suave estilo TV ISS 2 */
            int target_cx = (ball.x >> 12);
            int target_cz = (ball.z >> 12) >> 1;
            if (target_cx < -340) target_cx = -340;
            if (target_cx >  340) target_cx =  340;
            cam_x += (target_cx - cam_x) >> 3;
            cam_z += (target_cz - cam_z) >> 3;

            setup_stadium_camera(cam_x, cam_z, 0);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();

        } else if (state == STATE_GOAL_CELEBRATION) {
            state_timer--;
            if (net_ripple > 0) net_ripple--;
            if (state_timer <= 0) {
                setup_formations(set_team);
                state = STATE_MATCH;
            }
            setup_stadium_camera(cam_x, cam_z, -35);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();

        } else if (state == STATE_SET_PIECE) {
            state_timer--;
            if (state_timer <= 0) {
                int taker = find_nearest_player(set_team, set_x << 12, set_z << 12, -1);
                players[set_team][taker].x = set_x << 12;
                players[set_team][taker].z = set_z << 12;
                ball.x = set_x << 12;
                ball.y = 0;
                ball.z = set_z << 12;
                ball.vx = ball.vy = ball.vz = 0;
                ball.owner_team = set_team;
                ball.owner_idx = taker;
                if (set_team == 0) ctrl_idx[0] = taker;
                else if (game_mode == MODE_FRIENDLY_2P) ctrl_idx[1] = taker;
                state = STATE_MATCH;
            }
            setup_stadium_camera(cam_x, cam_z, 0);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();

        } else if (state == STATE_PENALTIES) {
            update_penalties();
            setup_stadium_camera(PITCH_X - 140, 0, -25);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();

        } else if (state == STATE_PAUSE) {
            if (p0 & (PAD_UP | PAD_DOWN)) pause_cursor = 1 - pause_cursor;
            if (p0 & PAD_START) state = STATE_MATCH;
            if (p0 & PAD_CROSS) {
                if (pause_cursor == 0) state = STATE_MATCH;
                else state = STATE_MENU;
            }
            setup_stadium_camera(cam_x, cam_z, 0);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();
            draw_pause_or_ft(0);

        } else if (state == STATE_FULLTIME) {
            if (p0 & PAD_CROSS) {
                advance_tournament_after_match();
            }
            setup_stadium_camera(cam_x, cam_z, 0);
            render_stadium();
            render_players_and_ball();
            draw_match_hud();
            draw_pause_or_ft(1);
        }

        DrawSync(0);
        VSync(0);
        PutDispEnv(&disp[db]);
        PutDrawEnv(&draw[db]);
        SetDispMask(1);
        DrawOTag(ot[db] + OT_LEN - 1);
        db = !db;
    }
    return 0;
}
