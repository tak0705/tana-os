// ============================================================
// display.c ― HDMI 画面表示と「起動アート」
//
// 画面は GPU（ファームウェア）が管理している。カーネルは
// 「メールボックス」という仕組みで GPU に頼み、画面用のメモリ
// （フレームバッファ）をもらって、そこに色を書くことで描く。
//
// 起動アート：ボード固有のシリアル番号を「種（seed）」にして、
// 乱数の代わりに「種から必ず同じ結果になる計算」で絵を生成する。
// 同じボードでは毎回同じ顔、違うボードでは違う顔になる。
//
// 描画はまず裏側のメモリ（バックバッファ）に全部描いてから、
// 最後に画面へ一気に写す（flush）。描いている途中が画面に
// 見えないので、アニメーションがちらつかない。
// ============================================================

#include "display.h"
#include "font8x8_basic.h"   // 8x8ドットの英数字フォント（公開データ）

// ---- メールボックスのレジスタ ----
#define MBOX_READ   ((volatile unsigned int *)0x3F00B880)
#define MBOX_STATUS ((volatile unsigned int *)0x3F00B898)
#define MBOX_WRITE  ((volatile unsigned int *)0x3F00B8A0)
#define MBOX_FULL   0x80000000
#define MBOX_EMPTY  0x40000000

#define MBOX_CHAN_PROP 8
#define MBOX_REQUEST   0

#define TAG_GET_BOARD_SERIAL 0x00010004  // ボードのシリアル番号を聞く
#define TAG_SET_PHYSICAL     0x00048003
#define TAG_SET_VIRTUAL      0x00048004
#define TAG_SET_DEPTH        0x00048005
#define TAG_SET_PIXEL_ORDER  0x00048006
#define TAG_ALLOCATE         0x00040001
#define TAG_GET_PITCH        0x00040008
#define TAG_LAST             0

// 依頼文を入れる箱。16バイト境界にそろえる決まりがある。
volatile unsigned int __attribute__((aligned(16))) mbox[36];

// GPU に依頼を送って、返事が来たら 1（成功）を返す
static int mbox_call(unsigned char ch)
{
    unsigned int r = (unsigned int)(((unsigned long)&mbox) & ~0xF) | (ch & 0xF);

    while (*MBOX_STATUS & MBOX_FULL) {
    }
    *MBOX_WRITE = r;

    for (;;) {
        while (*MBOX_STATUS & MBOX_EMPTY) {
        }
        if (*MBOX_READ == r)
            return mbox[1] == 0x80000000;
    }
}

// ボード固有のシリアル番号（display.h の宣言に対応）
unsigned long board_serial(void)
{
    mbox[0] = 8 * 4;
    mbox[1] = MBOX_REQUEST;
    mbox[2] = TAG_GET_BOARD_SERIAL;
    mbox[3] = 8;
    mbox[4] = 8;
    mbox[5] = 0;   // 返事：シリアル下位32ビット
    mbox[6] = 0;   // 返事：シリアル上位32ビット
    mbox[7] = TAG_LAST;

    if (!mbox_call(MBOX_CHAN_PROP))
        return 0;
    return ((unsigned long)mbox[6] << 32) | (unsigned long)mbox[5];
}

// ---- フレームバッファ ----
static unsigned char *lfb;
static unsigned int pitch;
static unsigned int fb_w, fb_h;

static int fb_init(unsigned int width, unsigned int height)
{
    mbox[0] = 35 * 4;
    mbox[1] = MBOX_REQUEST;

    mbox[2] = TAG_SET_PHYSICAL;
    mbox[3] = 8;
    mbox[4] = 8;
    mbox[5] = width;
    mbox[6] = height;

    mbox[7] = TAG_SET_VIRTUAL;
    mbox[8] = 8;
    mbox[9] = 8;
    mbox[10] = width;
    mbox[11] = height;

    mbox[12] = TAG_SET_DEPTH;
    mbox[13] = 4;
    mbox[14] = 4;
    mbox[15] = 32;

    mbox[16] = TAG_SET_PIXEL_ORDER;
    mbox[17] = 4;
    mbox[18] = 4;
    mbox[19] = 1;   // RGB の並び

    mbox[20] = TAG_ALLOCATE;
    mbox[21] = 8;
    mbox[22] = 8;
    mbox[23] = 4096;
    mbox[24] = 0;

    mbox[25] = TAG_GET_PITCH;
    mbox[26] = 4;
    mbox[27] = 4;
    mbox[28] = 0;

    mbox[29] = TAG_LAST;

    if (!mbox_call(MBOX_CHAN_PROP))
        return 0;
    if (mbox[15] != 32 || mbox[24] == 0)
        return 0;

    pitch = mbox[28];
    lfb = (unsigned char *)(unsigned long)(mbox[23] & 0x3FFFFFFF);
    fb_w = width;
    fb_h = height;
    return 1;
}

// ---- 描くための道具 ----

// 裏側の描画メモリ（バックバッファ）。画面と同じ大きさ。
static unsigned int backbuf[1920 * 1080];

// 描く先はバックバッファ。画面への反映は flush() でまとめて行う。
static void draw_pixel(int x, int y, unsigned int color)
{
    if (x < 0 || y < 0 || x >= (int)fb_w || y >= (int)fb_h)
        return;
    backbuf[(unsigned int)y * fb_w + (unsigned int)x] = color;
}

// バックバッファの内容を本物のフレームバッファへ写す
static void flush(void)
{
    unsigned int x, y;
    for (y = 0; y < fb_h; y++) {
        unsigned int *dst = (unsigned int *)(lfb + y * pitch);
        unsigned int *src = &backbuf[y * fb_w];
        for (x = 0; x < fb_w; x++)
            dst[x] = src[x];
    }
}

// 四角形を塗りつぶす
static void fill_rect(int x, int y, int w, int h, unsigned int color)
{
    int i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            draw_pixel(x + i, y + j, color);
}

// 色を混ぜる：c1 と c2 の間を t / max の割合で
static unsigned int mix_color(unsigned int c1, unsigned int c2,
                              unsigned int t, unsigned int max)
{
    unsigned int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    unsigned int r2 = (c2 >> 16) & 0xFF, g2 = (c2 >> 8) & 0xFF, b2 = c2 & 0xFF;
    unsigned int r = r1 + (r2 - r1) * t / max;
    unsigned int g = g1 + (g2 - g1) * t / max;
    unsigned int b = b1 + (b2 - b1) * t / max;
    return (r << 16) | (g << 8) | b;
}

// 背景：上から下へのグラデーション
static void fill_gradient(unsigned int top, unsigned int bottom)
{
    unsigned int x, y;
    for (y = 0; y < fb_h; y++) {
        unsigned int c = mix_color(top, bottom, y, fb_h);
        for (x = 0; x < fb_w; x++)
            draw_pixel((int)x, (int)y, c);
    }
}

// 塗りつぶした円
static void fill_circle(int cx, int cy, int r, unsigned int color)
{
    int x, y;
    for (y = cy - r; y <= cy + r; y++)
        for (x = cx - r; x <= cx + r; x++) {
            int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= r * r)
                draw_pixel(x, y, color);
        }
}

// sin 表（0〜359度、1024倍した整数）。小数を使わずに円を描くため。
static const short sin_table[360] = {
    0, 18, 36, 54, 71, 89, 107, 125, 143, 160,
    178, 195, 213, 230, 248, 265, 282, 299, 316, 333,
    350, 367, 384, 400, 416, 433, 449, 465, 481, 496,
    512, 527, 543, 558, 573, 587, 602, 616, 630, 644,
    658, 672, 685, 698, 711, 724, 737, 749, 761, 773,
    784, 796, 807, 818, 828, 839, 849, 859, 868, 878,
    887, 896, 904, 912, 920, 928, 935, 943, 949, 956,
    962, 968, 974, 979, 984, 989, 994, 998, 1002, 1005,
    1008, 1011, 1014, 1016, 1018, 1020, 1022, 1023, 1023, 1024,
    1024, 1024, 1023, 1023, 1022, 1020, 1018, 1016, 1014, 1011,
    1008, 1005, 1002, 998, 994, 989, 984, 979, 974, 968,
    962, 956, 949, 943, 935, 928, 920, 912, 904, 896,
    887, 878, 868, 859, 849, 839, 828, 818, 807, 796,
    784, 773, 761, 749, 737, 724, 711, 698, 685, 672,
    658, 644, 630, 616, 602, 587, 573, 558, 543, 527,
    512, 496, 481, 465, 449, 433, 416, 400, 384, 367,
    350, 333, 316, 299, 282, 265, 248, 230, 213, 195,
    178, 160, 143, 125, 107, 89, 71, 54, 36, 18,
    0, -18, -36, -54, -71, -89, -107, -125, -143, -160,
    -178, -195, -213, -230, -248, -265, -282, -299, -316, -333,
    -350, -367, -384, -400, -416, -433, -449, -465, -481, -496,
    -512, -527, -543, -558, -573, -587, -602, -616, -630, -644,
    -658, -672, -685, -698, -711, -724, -737, -749, -761, -773,
    -784, -796, -807, -818, -828, -839, -849, -859, -868, -878,
    -887, -896, -904, -912, -920, -928, -935, -943, -949, -956,
    -962, -968, -974, -979, -984, -989, -994, -998, -1002, -1005,
    -1008, -1011, -1014, -1016, -1018, -1020, -1022, -1023, -1023, -1024,
    -1024, -1024, -1023, -1023, -1022, -1020, -1018, -1016, -1014, -1011,
    -1008, -1005, -1002, -998, -994, -989, -984, -979, -974, -968,
    -962, -956, -949, -943, -935, -928, -920, -912, -904, -896,
    -887, -878, -868, -859, -849, -839, -828, -818, -807, -796,
    -784, -773, -761, -749, -737, -724, -711, -698, -685, -672,
    -658, -644, -630, -616, -602, -587, -573, -558, -543, -527,
    -512, -496, -481, -465, -449, -433, -416, -400, -384, -367,
    -350, -333, -316, -299, -282, -265, -248, -230, -213, -195,
    -178, -160, -143, -125, -107, -89, -71, -54, -36, -18,
};

static int sin_deg(int deg)
{
    deg %= 360;
    if (deg < 0)
        deg += 360;
    return sin_table[deg];
}

static int cos_deg(int deg)
{
    return sin_deg(deg + 90);
}

// 円弧（太さのある線）を描く：角度 a0〜a1（度）の範囲
static void draw_arc(int cx, int cy, int r, int thick,
                     int a0, int a1, unsigned int color)
{
    int a;
    for (a = a0; a <= a1; a++) {
        int x = cx + cos_deg(a) * r / 1024;
        int y = cy + sin_deg(a) * r / 1024;
        fill_circle(x, y, thick / 2, color);
    }
}

// ---- 「種」から決まる乱数もどき ----
// 本物の乱数と違い、種が同じなら必ず同じ順番で数が出る。
// だから「同じボードでは同じ絵」になる。
static unsigned long rng_state;

static unsigned long rng_next(void)
{
    unsigned long x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

// 0 〜 n-1 のどれか1つを（種に従って）返す
static unsigned int rng_range(unsigned int n)
{
    return (unsigned int)(rng_next() % n);
}

// ---- 文字描画 ----

static void draw_char(int x, int y, char c, unsigned int color, int scale)
{
    const char *glyph = font8x8_basic[(unsigned char)c];
    int row, col, dx, dy;

    for (row = 0; row < 8; row++) {
        unsigned char bits = (unsigned char)glyph[row];
        for (col = 0; col < 8; col++) {
            if (bits & (1 << col)) {
                for (dy = 0; dy < scale; dy++)
                    for (dx = 0; dx < scale; dx++)
                        draw_pixel(x + col * scale + dx,
                                   y + row * scale + dy, color);
            }
        }
    }
}

static int str_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int text_width(const char *s, int scale)
{
    int n = str_len(s);
    if (n == 0)
        return 0;
    return n * 9 * scale - scale;
}

static void draw_string(int x, int y, const char *s, unsigned int color, int scale)
{
    while (*s) {
        draw_char(x, y, *s++, color, scale);
        x += 9 * scale;
    }
}

static void draw_centered(int y, const char *s, unsigned int color, int scale)
{
    int x = ((int)fb_w - text_width(s, scale)) / 2;
    draw_string(x, y, s, color, scale);
}

// ---- カラーパレット（種で1つ選ぶ） ----
struct palette {
    unsigned int bg_top, bg_bottom;
    unsigned int acc[4];
};

static const struct palette palettes[4] = {
    { 0x00050A14, 0x000B1E33, { 0x0066CCFF, 0x002E86AB, 0x00A8DADC, 0x00F4F1DE } }, // 深海
    { 0x0014060E, 0x0033101F, { 0x00FF9E6D, 0x00FFD166, 0x00EF476F, 0x00FFF3E4 } }, // 夕焼け
    { 0x0006140C, 0x000E2A18, { 0x008CE99A, 0x0051CF66, 0x00FFE066, 0x00E6FCF5 } }, // 森
    { 0x000B0614, 0x001D1033, { 0x00B197FC, 0x009775FA, 0x0066D9E8, 0x00FAF0FF } }, // 紫
};

// ---- 起動アート ----

// display_init で受け取った名前と種を覚えておく
static const char *saved_name;
static unsigned long saved_seed;

// 1フレームぶんを描く。tick は 100ミリ秒単位の経過時間で、
// 衛星ドットの回転と、まばたきのタイミングに使う。
static void render(unsigned long tick)
{
    const unsigned int WHITE = 0x00FFFFFF;
    const unsigned int GRAY = 0x008899AA;
    const unsigned int STAR = 0x00445566;
    const struct palette *pal;
    int cx = 960, cy = 380;
    int R, i, n_dots;
    char seed_line[24];
    char tick_line[16];
    const char hexd[] = "0123456789ABCDEF";
    unsigned long v;

    // 種をセットして、数回空回し（最初の値の偏りをならす）。
    // 毎フレーム同じ手順で始めるので、顔の基本形は変わらない。
    rng_state = saved_seed | 1;
    for (i = 0; i < 8; i++)
        rng_next();

    pal = &palettes[rng_range(4)];

    // 背景グラデーション
    fill_gradient(pal->bg_top, pal->bg_bottom);

    // 星空のような点々
    for (i = 0; i < 110; i++) {
        int x = (int)rng_range(1920);
        int y = (int)rng_range(760);
        int r = 1 + (int)rng_range(2);
        fill_circle(x, y, r, STAR);
    }

    // 顔の大きさは種で決まる
    R = 170 + (int)rng_range(70);

    // 周りを回る衛星ドット（tick で角度が進む＝回って見える）
    n_dots = 5 + (int)rng_range(5);
    for (i = 0; i < n_dots; i++) {
        int ang = i * 360 / n_dots + (int)rng_range(40)
                + (int)(tick * 2);   // 100ms ごとに2度進む
        int orbit = R + 46 + (int)rng_range(30);
        int x = cx + cos_deg(ang) * orbit / 1024;
        int y = cy + sin_deg(ang) * orbit / 1024;
        int r = 5 + (int)rng_range(13);
        fill_circle(x, y, r, pal->acc[i % 4]);
    }

    // 顔の輪郭（太い円）
    draw_arc(cx, cy, R, 12 + (int)rng_range(8), 0, 359, pal->acc[0]);

    // 顔の内側の円盤
    fill_circle(cx, cy, R * 45 / 100, pal->acc[1]);

    // 目：普段は丸、約4秒に1回まばたきする（閉じると横棒になる）
    {
        int eye_r = 13 + (int)rng_range(9);
        int eye_dx = R * 38 / 100;
        int eye_y = cy - R * 8 / 100;
        if ((tick % 40) >= 37) {
            // まばたき中：横棒
            fill_rect(cx - eye_dx - eye_r, eye_y - 2, eye_r * 2, 5, WHITE);
            fill_rect(cx + eye_dx - eye_r, eye_y - 2, eye_r * 2, 5, WHITE);
        } else {
            fill_circle(cx - eye_dx, eye_y, eye_r, WHITE);
            fill_circle(cx + eye_dx, eye_y, eye_r, WHITE);
        }
    }

    // 口（下半分の円弧＝笑顔）
    draw_arc(cx, cy, R * 58 / 100, 9 + (int)rng_range(5), 25, 155, WHITE);

    // OS名
    draw_centered(770, saved_name, WHITE, 13);

    // 種（＝ボードの番号）を16進数で表示する。「この顔のDNA」の表示。
    seed_line[0] = 'S';
    seed_line[1] = 'E';
    seed_line[2] = 'E';
    seed_line[3] = 'D';
    seed_line[4] = ' ';
    for (i = 0; i < 16; i++)
        seed_line[5 + i] = hexd[(saved_seed >> (60 - i * 4)) & 0xF];
    seed_line[21] = '\0';
    draw_centered(910, seed_line, GRAY, 3);
    draw_centered(962, "GENERATIVE BOOT ART - ONE OF ONE", pal->acc[2], 3);

    // 左下にティック数（タイマが生きている証拠）
    tick_line[0] = 'T';
    tick_line[1] = 'I';
    tick_line[2] = 'C';
    tick_line[3] = 'K';
    tick_line[4] = ' ';
    v = tick;
    for (i = 9; i >= 5; i--) {
        tick_line[i] = (char)('0' + (v % 10));
        v /= 10;
    }
    tick_line[10] = '\0';
    draw_string(24, 1024, tick_line, GRAY, 2);

    // 描いたものを画面へ
    flush();
}

// 初期化＋最初のフレーム
int display_init(const char *os_name, unsigned long seed)
{
    if (!fb_init(1920, 1080))
        return 0;
    saved_name = os_name;
    saved_seed = seed;
    render(0);
    return 1;
}

// tick に応じたフレームを描く
void display_frame(unsigned long tick)
{
    render(tick);
}
