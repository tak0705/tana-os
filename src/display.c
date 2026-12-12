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
#define TAG_GET_TEMPERATURE  0x00030006  // CPU の温度を聞く
#define TAG_SET_PHYSICAL     0x00048003
#define TAG_SET_VIRTUAL      0x00048004
#define TAG_SET_DEPTH        0x00048005
#define TAG_SET_PIXEL_ORDER  0x00048006
#define TAG_ALLOCATE         0x00040001
#define TAG_GET_PITCH        0x00040008
#define TAG_SET_VIRT_OFFSET  0x00048009
#define TAG_LAST             0

// 依頼文を入れる箱。16バイト境界にそろえる決まりがある。
volatile unsigned int __attribute__((aligned(16))) mbox[48];

// GPU に依頼を送って、返事が来たら 1（成功）を返す
static void mbox_cache_clean(void)
{
    unsigned long a = (unsigned long)&mbox;
    unsigned long end = a + sizeof(mbox);
    for (; a < end; a += 64)
        __asm__ volatile("dc civac, %0" :: "r"(a));
    __asm__ volatile("dsb sy" ::: "memory");
}

static int mbox_call(unsigned char ch)
{
    unsigned int r = (unsigned int)(((unsigned long)&mbox) & ~0xF) | (ch & 0xF);
    unsigned int n;

    mbox_cache_clean();
    n = 200000; // next17: 実機MMIO読みは遅い。2M回だと無応答時に分単位で止まって見える
    while ((*MBOX_STATUS & MBOX_FULL) && n > 0)
        n--;
    if (n == 0)
        return 0;
    *MBOX_WRITE = r;

    n = 200000; // next17: 実機MMIO読みは遅い。2M回だと無応答時に分単位で止まって見える
    while (n > 0) {
        if (!(*MBOX_STATUS & MBOX_EMPTY)) {
            if (*MBOX_READ == r) {
                mbox_cache_clean();
                return mbox[1] == 0x80000000;
            }
        }
        n--;
    }
    return 0;   // タイムアウト（無限待ちで虹色のまま止まらない）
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

// CPU の温度（display.h の宣言に対応）
unsigned int board_temp_milli(int *ok)
{
    mbox[0] = 8 * 4;
    mbox[1] = MBOX_REQUEST;
    mbox[2] = TAG_GET_TEMPERATURE;
    mbox[3] = 8;
    mbox[4] = 8;
    mbox[5] = 0;   // 温度センサの番号（0 = SoC 本体）
    mbox[6] = 0;   // 返事：温度（ミリ°C）
    mbox[7] = TAG_LAST;

    if (!mbox_call(MBOX_CHAN_PROP) || mbox[6] == 0) {
        *ok = 0;
        return 0;
    }
    *ok = 1;
    return mbox[6];
}

// ---- フレームバッファ ----
static unsigned char *lfb;
static unsigned int pitch;
static unsigned int fb_w, fb_h;

static int fb_init(unsigned int width, unsigned int height)
{
    mbox[0] = 40 * 4;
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

    // next10: 仮想オフセットを明示的に 0,0 に固定する。
    // 前の画面（虹色スプラッシュ等）のオフセットが残ると、
    // チェックポイントの位置がずれて段階判定が壊れる。
    mbox[12] = TAG_SET_VIRT_OFFSET;
    mbox[13] = 8;
    mbox[14] = 8;
    mbox[15] = 0;
    mbox[16] = 0;

    mbox[17] = TAG_SET_DEPTH;
    mbox[18] = 4;
    mbox[19] = 4;
    mbox[20] = 32;

    mbox[21] = TAG_SET_PIXEL_ORDER;
    mbox[22] = 4;
    mbox[23] = 4;
    mbox[24] = 0;   // next15: BGRバイト順。uint32では0x00RRGGBBになり色定数と一致する（旧:1=RGB順で赤青が入れ替わり、橙が空色に見えていた）

    mbox[25] = TAG_ALLOCATE;
    mbox[26] = 8;
    mbox[27] = 8;
    mbox[28] = 4096;
    mbox[29] = 0;

    mbox[30] = TAG_GET_PITCH;
    mbox[31] = 4;
    mbox[32] = 4;
    mbox[33] = 0;

    mbox[34] = TAG_LAST;

    if (!mbox_call(MBOX_CHAN_PROP))
        return 0;
    if (mbox[20] != 32 || mbox[29] == 0)
        return 0;

    pitch = mbox[33];
    // next19: pitch妥当性検証。異常値のままflushするとFB範囲外へ書き、
    // バス/GPU状態を壊して後続描画で止まる経路がある。
    if (pitch < width * 4 || (unsigned long)pitch * height > mbox[29])
        pitch = width * 4;
    if ((unsigned long)pitch * height > mbox[29])
        return 0;
    lfb = (unsigned char *)(unsigned long)(mbox[28] & 0x3FFFFFFF);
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

// バックバッファの一部（四角い範囲）だけを画面へ写す。
// コアごとに担当エリアが違うので、担当分だけ写せば衝突しない。
static void flush_region(int x0, int y0, int x1, int y1)
{
    int x, y;
    // next18: FBが1920x1080未満のとき固定座標のまま写すと
    // FB範囲外(GPUメモリ)へ書いてしまう。必ず画面内に丸める。
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)fb_w) x1 = (int)fb_w;
    if (y1 > (int)fb_h) y1 = (int)fb_h;
    if (x1 <= x0 || y1 <= y0) return;
    // next11: 64ビット単位（2ピクセルずつ）で写し、FB書き込み回数を半分に
    for (y = y0; y < y1; y++) {
        unsigned long *dst = (unsigned long *)((unsigned int *)(lfb + (unsigned int)y * pitch) + x0);
        unsigned long *src = (unsigned long *)&backbuf[(unsigned int)y * fb_w + (unsigned int)x0];
        for (x = x0; x + 1 < x1; x += 2)
            *dst++ = *src++;
        // next20: 幅が奇数でも右端1列を残さない（全画面flush用）
        if (x < x1)
            ((unsigned int *)dst)[0] = ((unsigned int *)src)[0];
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

// 指定した四角の中だけグラデーションを塗り直す（コアごとの担当分）
static void fill_gradient_region(int x0, int y0, int x1, int y1,
                                 unsigned int top, unsigned int bottom)
{
    int x, y;
    for (y = y0; y < y1; y++) {
        unsigned int c = mix_color(top, bottom, (unsigned int)y, fb_h);
        for (x = x0; x < x1; x++)
            draw_pixel(x, y, c);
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

// 直線を描く（ブレゼンハム法：少しずつ進みながら点を打つ）
static void draw_line(int x0, int y0, int x1, int y1, int thick,
                      unsigned int color)
{
    int dx = x1 - x0;
    int dy = y1 - y0;
    int sx = 1, sy = 1, err;

    if (dx < 0) { dx = -dx; sx = -1; }
    if (dy < 0) { dy = -dy; sy = -1; }
    err = dx - dy;

    for (;;) {
        fill_circle(x0, y0, thick, color);
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = 2 * err;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 < dx)  { err += dx; y0 += sy; }
        }
    }
}

// 汗のしずく（丸を3つ重ねた形）
static void draw_droplet(int x, int y, unsigned int color)
{
    fill_circle(x, y + 7, 7, color);
    fill_circle(x, y, 4, color);
    fill_circle(x, y - 6, 2, color);
}

// ---- 「種」から決まる乱数もどき ----
// 本物の乱数と違い、種が同じなら必ず同じ順番で数が出る。
// だから「同じボードでは同じ絵」になる。
// 状態は呼び出し側が持つ（コアごとに別々の顔を作るため）。
struct rng {
    unsigned long s;
};

static unsigned long rng_next(struct rng *r)
{
    unsigned long x = r->s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    r->s = x;
    return x;
}

// 0 〜 n-1 のどれか1つを（種に従って）返す
static unsigned int rng_range(struct rng *r, unsigned int n)
{
    return (unsigned int)(rng_next(r) % n);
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

// 指定した中心 x にそろえて文字列を描く（画面左半分用など）
static void draw_centered_at(int center_x, int y, const char *s,
                             unsigned int color, int scale)
{
    int x = center_x - text_width(s, scale) / 2;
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
static int fb_ready;   // フレームバッファの準備ができたか（panic 用）
static volatile int g_stage;  // next16: 起動段階（panic表示用）
void display_set_stage(int stage) { g_stage = stage; }

// シェルで打たれたコマンド（画面の隅に出す）
static char shell_line[48];

// kernel.c のシェルから呼ばれる：表示するコマンド文字列を受け取る
void display_set_shell_line(const char *s)
{
    int i;
    for (i = 0; s[i] && i < 47; i++)
        shell_line[i] = s[i];
    shell_line[i] = '\0';
}

// ---- next21: 画面シェル（コンソール） ----
// UARTへ出る文字をすべてここにも流し、画面左上に
// ターミナル風パネルとして描く。プロンプト・打った文字・
// コマンドの出力がそのまま画面で見える（入力は当面UART経由、
// USBキーボード対応は次段階）。
#define CON_COLS 40
#define CON_ROWS 16
static char con_buf[CON_ROWS][CON_COLS + 1];
static int con_row;          // 現在書いている行
static int con_col;          // 現在の列
static int con_esc;          // ESCシーケンス読み飛ばし中

static void con_newline(void)
{
    int r, c;
    con_col = 0;
    if (con_row < CON_ROWS - 1) {
        con_row++;
        return;
    }
    // 最下行：全体を1行上にずらす（スクロール）
    for (r = 0; r < CON_ROWS - 1; r++)
        for (c = 0; c <= CON_COLS; c++)
            con_buf[r][c] = con_buf[r + 1][c];
    for (c = 0; c <= CON_COLS; c++)
        con_buf[CON_ROWS - 1][c] = '\0';
}

static void con_clear(void)
{
    int r, c;
    for (r = 0; r < CON_ROWS; r++)
        for (c = 0; c <= CON_COLS; c++)
            con_buf[r][c] = '\0';
    con_row = 0;
    con_col = 0;
}

void display_console_putc(char c)
{
    if (con_esc) {
        // ESC [ ... の最後の英字まで読み飛ばす。J なら画面クリア。
        if (c >= '@' && c <= '~') {
            if (c == 'J')
                con_clear();
            con_esc = 0;
        }
        return;
    }
    if (c == 0x1B) {            // ESC
        con_esc = 1;
        return;
    }
    if (c == '\n') {
        con_newline();
        return;
    }
    if (c == '\r') {
        con_col = 0;
        return;
    }
    if (c == '\b' || c == 0x7F) {
        if (con_col > 0) {
            con_col--;
            con_buf[con_row][con_col] = '\0';
        }
        return;
    }
    if (c == '\t')
        c = ' ';
    if (c < ' ' || c >= 0x7F)
        return;
    if (con_col >= CON_COLS)
        con_newline();
    con_buf[con_row][con_col++] = c;
    con_buf[con_row][con_col] = '\0';
}

// コンソールパネルを描く（render_main の最後、flush の直前）
static void draw_console(unsigned long tick, unsigned int accent)
{
    const unsigned int PANEL = 0x000A1420;   // 濃い紺
    const unsigned int TEXT = 0x00E6FCF5;    // 白に近い緑
    int W = (int)fb_w, H = (int)fb_h;
    int scale = H >= 650 ? 2 : 1;
    int char_w = 9 * scale, line_h = 10 * scale;
    int pad = 12 * scale;
    int pw = CON_COLS * char_w + pad * 2;
    int ph = CON_ROWS * line_h + pad * 2;
    int px = 24, py = 24;
    int r;

    if (pw > W - 48)
        pw = W - 48;
    if (ph > H - 48)
        ph = H - 48;

    // パネル本体と枠
    fill_rect(px, py, pw, ph, PANEL);
    fill_rect(px, py, pw, 2, accent);
    fill_rect(px, py + ph - 2, pw, 2, accent);
    fill_rect(px, py, 2, ph, accent);
    fill_rect(px + pw - 2, py, 2, ph, accent);

    for (r = 0; r < CON_ROWS; r++) {
        if (con_buf[r][0])
            draw_string(px + pad, py + pad + r * line_h,
                        con_buf[r], TEXT, scale);
    }

    // カーソル：現在の入力位置で点滅（0.5秒周期）
    if ((tick % 10) < 5) {
        int cxp = px + pad + con_col * char_w;
        int cyp = py + pad + con_row * line_h;
        if (cxp + char_w - scale < px + pw - pad)
            fill_rect(cxp, cyp + 8 * scale, char_w - scale, 2 * scale,
                      accent);
    }
}

// 顔を1つ描く（本体の顔にも、コアごとの小さい顔にも使う共通部品）。
// dots_base は衛星ドットの数の下限、dot_speed は回る速さ。
static void draw_face(struct rng *rng, int cx, int cy, int R,
                      const struct palette *pal, unsigned long tick,
                      int sweat, int hot, int dots_base, int dot_speed)
{
    const unsigned int WHITE = 0x00FFFFFF;
    int i, n_dots;

    // 周りを回る衛星ドット（tick で角度が進む＝回って見える）
    n_dots = dots_base + (int)rng_range(rng, 5);
    for (i = 0; i < n_dots; i++) {
        int ang = i * 360 / n_dots + (int)rng_range(rng, 40)
                + (int)(tick * dot_speed);
        int orbit = R + R * 27 / 100 + (int)rng_range(rng, (unsigned int)(R * 17 / 100 + 1));
        int x = cx + cos_deg(ang) * orbit / 1024;
        int y = cy + sin_deg(ang) * orbit / 1024;
        int r = R * 3 / 100 + (int)rng_range(rng, (unsigned int)(R * 7 / 100 + 1));
        fill_circle(x, y, r, pal->acc[i % 4]);
    }

    // 顔の輪郭（太い円）
    draw_arc(cx, cy, R, R * 6 / 100 + (int)rng_range(rng, (unsigned int)(R * 4 / 100 + 1)),
             0, 359, pal->acc[0]);

    // 顔の内側の円盤
    fill_circle(cx, cy, R * 45 / 100, pal->acc[1]);

    // 目：普段は丸、約4秒に1回まばたきする（閉じると横棒になる）。
    // 暑い（65°C以上）ときも横棒＝ぐったりした目になる。
    {
        int eye_r = R * 7 / 100 + (int)rng_range(rng, (unsigned int)(R * 4 / 100 + 1));
        int eye_dx = R * 38 / 100;
        int eye_y = cy - R * 8 / 100;
        if ((tick % 40) >= 37 || hot) {
            // 閉じた目：横棒
            fill_rect(cx - eye_dx - eye_r, eye_y - 2, eye_r * 2, 5, WHITE);
            fill_rect(cx + eye_dx - eye_r, eye_y - 2, eye_r * 2, 5, WHITE);
        } else {
            fill_circle(cx - eye_dx, eye_y, eye_r, WHITE);
            fill_circle(cx + eye_dx, eye_y, eye_r, WHITE);
        }
    }

    // 口：普段は笑顔の円弧。暑いときは真一文字。
    if (hot) {
        fill_rect(cx - R * 30 / 100, cy + R * 38 / 100, R * 60 / 100, 8, WHITE);
    } else {
        draw_arc(cx, cy, R * 58 / 100,
                 R * 5 / 100 + (int)rng_range(rng, 5), 25, 155, WHITE);
    }

    // 汗マーク：45°C以上で右上に1つ、65°C以上で両側に（本体の顔だけ）
    if (sweat) {
        int d = R + 22;
        draw_droplet(cx + cos_deg(315) * d / 1024,
                     cy + sin_deg(315) * d / 1024, 0x0066CCFF);
        if (hot)
            draw_droplet(cx + cos_deg(225) * d / 1024,
                         cy + sin_deg(225) * d / 1024, 0x0066CCFF);
    }
}

// コア0 のフレーム：FB実解像度の全画面に本体の顔＋名前などを描く
// next20: 旧レイアウトは左1280px固定で、1920px幅では右640pxが
// 余白になっていた（右側はコア1〜3用だったが現在Core0単独）。
// 背景・星・中心・文字位置をfb_w/fb_hに比例させ、右余白をなくす。
static void render_main(unsigned long tick)
{
    const unsigned int WHITE = 0x00FFFFFF;
    const unsigned int GRAY = 0x008899AA;
    const unsigned int STAR = 0x00445566;
    const struct palette *pal;
    struct rng rng;
    int W = (int)fb_w, H = (int)fb_h;
    int cx = W / 2, cy = H * 400 / 1080;
    int name_scale = H >= 1000 ? (W >= 1600 ? 16 : 13) : (H >= 650 ? 9 : 6);
    int sub_scale = H >= 650 ? 3 : 2;
    int R, i;
    unsigned int temp_mc = 0;
    int temp_ok = 0, sweat, hot;
    char seed_line[24];
    char tick_line[16];
    const char hexd[] = "0123456789ABCDEF";
    unsigned long v;

    // 種をセットして、数回空回し（最初の値の偏りをならす）。
    // 毎フレーム同じ手順で始めるので、顔の基本形は変わらない。
    rng.s = saved_seed | 1;
    for (i = 0; i < 8; i++)
        rng_next(&rng);

    pal = &palettes[rng_range(&rng, 4)];

    // CPU の温度を読む。45°C以上で汗、65°C以上で本格的に暑い顔になる。
#ifdef FORCE_TEMP
    temp_mc = FORCE_TEMP;
    temp_ok = 1;
#else
    temp_mc = board_temp_milli(&temp_ok);
#endif
    sweat = temp_ok && temp_mc >= 45000;
    hot = temp_ok && temp_mc >= 65000;

    // 全画面の背景を塗り直す
    fill_gradient_region(0, 0, W, H, pal->bg_top, pal->bg_bottom);

    // 星空のような点々（全幅に散らす。個数は顔の種を変えないよう固定）
    for (i = 0; i < 110; i++) {
        int x = (int)rng_range(&rng, (unsigned int)(W > 40 ? W - 40 : W));
        int y = (int)rng_range(&rng, (unsigned int)(H * 760 / 1080));
        int r = 1 + (int)rng_range(&rng, 2);
        fill_circle(x, y, r, STAR);
    }

    // 顔の大きさは種で決まる（縦解像度に比例。横に伸ばすと上下にはみ出す）
    R = (170 + (int)rng_range(&rng, 70)) * H / 1080;
    if (R < 40)
        R = 40;
    draw_face(&rng, cx, cy, R, pal, tick, sweat, hot, 5, 2);

    // OS名
    draw_centered_at(cx, H * 780 / 1080, saved_name, WHITE, name_scale);

    // 種（＝ボードの番号）を16進数で表示する。「この顔のDNA」の表示。
    seed_line[0] = 'S';
    seed_line[1] = 'E';
    seed_line[2] = 'E';
    seed_line[3] = 'D';
    seed_line[4] = ' ';
    for (i = 0; i < 16; i++)
        seed_line[5 + i] = hexd[(saved_seed >> (60 - i * 4)) & 0xF];
    seed_line[21] = '\0';
    draw_centered_at(cx, H * 915 / 1080, seed_line, GRAY, sub_scale);
    draw_centered_at(cx, H * 965 / 1080, "GENERATIVE BOOT ART - ONE OF ONE", pal->acc[2], sub_scale);

    // CPU の温度（読めたときだけ、画面下に小さく出す）
    if (temp_ok) {
        char tline[12];
        unsigned int deg = temp_mc / 1000;
        unsigned int frac = (temp_mc % 1000) / 100;
        tline[0] = 'C';
        tline[1] = 'P';
        tline[2] = 'U';
        tline[3] = ' ';
        tline[4] = deg >= 10 ? (char)('0' + deg / 10) : ' ';
        tline[5] = (char)('0' + deg % 10);
        tline[6] = '.';
        tline[7] = (char)('0' + frac);
        tline[8] = 'C';
        tline[9] = '\0';
        draw_centered_at(cx, H * 1012 / 1080, tline, pal->acc[3], 2);
    }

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
    draw_string(24, H * 1024 / 1080, tick_line, GRAY, 2);

    // next21: 画面シェル（左上パネルにプロンプトと出力を表示）
    (void)shell_line;
    draw_console(tick, pal->acc[0]);

    // 全画面を画面へ
    flush_region(0, 0, W, H);
}

// コア1〜3 のフレーム：旧レイアウトでは画面右側の自分の段に小さい顔を描いた。
// next20: メインアートが全画面になったため、右段への描画は
// 全画面アートと競合する。secondary coreは現在無効（next12）なので、
// 再有効化するまでは描画しない（レイアウト再設計時に復活させる）。
void display_mini_frame(int core, unsigned long tick)
{
    (void)core;
    (void)tick;
    return;
#if 0
    const unsigned int GRAY = 0x008899AA;
    const struct palette *pal;
    struct rng rng;
    int y0 = (core - 1) * 360;
    int i, R;
    char label[8];

    rng.s = (saved_seed ^ (0x9E3779B97F4A7C15UL * (unsigned long)core)) | 1;
    for (i = 0; i < 8; i++)
        rng_next(&rng);

    pal = &palettes[rng_range(&rng, 4)];

    // 自分の段の背景を塗り直す
    fill_gradient_region(1280, y0, 1920, y0 + 360, pal->bg_top, pal->bg_bottom);

    R = 85 + (int)rng_range(&rng, 20);
    draw_face(&rng, 1600, y0 + 180, R, pal, tick, 0, 0, 3, 3);

    // コア番号のラベル
    label[0] = 'C';
    label[1] = 'O';
    label[2] = 'R';
    label[3] = 'E';
    label[4] = ' ';
    label[5] = (char)('0' + core);
    label[6] = '\0';
    draw_string(1300, y0 + 14, label, GRAY, 2);

    flush_region(1280, y0, 1920, y0 + 360);
#endif
}

// 初期化＋最初のフレーム
// 起動段階チェックポイント：先にフレームバッファを確保して単色で塗る。
// 止まった段階が画面色で分かる（緑=mailbox成功、シアン=UART後、
// 青=MMU後、マゼンタ=シリアル取得後）。
static int fb_allocated;
int display_checkpoint_at(unsigned int color, int seg)
{
    unsigned int x, y;
    if (!fb_allocated) {
        if (!fb_init(1920, 1080) && !fb_init(1280, 720) && !fb_init(640, 480))
            return 0;
        fb_allocated = 1;
    }
    // next7: 64ビット単位（2ピクセルずつ）で塗る。非キャッシュ領域への
    // 書き込み回数を半分にする。
    {
        // next10: seg位置は実機で判定が壊れたため使わない。
        // 左上バンドを最後の段階色で上書きする（色＝段階）。
        unsigned long pair = ((unsigned long)color << 32) | color;
        unsigned int bw = fb_w / 2, bh = fb_h / 6;
        unsigned int x0 = 0;
        (void)seg;
        unsigned int eff_pitch = pitch;
        if (eff_pitch < fb_w * 4 || eff_pitch > 32768)
            eff_pitch = fb_w * 4;
        for (y = 0; y < bh; y++) {
            unsigned long *dst = (unsigned long *)(lfb + y * eff_pitch) + x0 / 2;
            for (x = 0; x + 1 < bw; x += 2)
                *dst++ = pair;
        }
        __asm__ volatile("" ::: "memory"); // next19: FB完了待ち(dsb sy)をしない
    }
    return 1;
}

int display_init(const char *os_name, unsigned long seed)
{
    if (!fb_allocated && !fb_init(1920, 1080))
        return 0;
    fb_allocated = 1;
    saved_name = os_name;
    saved_seed = seed;
    fb_ready = 1;

    // next18: 全画面グラデーション+flushは非キャッシュで数百万回
    // アクセスし実機で秒単位かかる。render_mainが左側を描くので、
    // 右側だけ地の色を塗って済ませる。
    // next19: 起動アート描画はここではしない。全画面flushが
    // seg8到達前にバスを飽和させる経路を消す。アートは
    // display_frame(0)で描く。
    return 1;
}

// tick に応じたフレームを描く（コア0用）
void display_frame(unsigned long tick)
{
    render_main(tick);
}

// ---- クラッシュ画面（自作パニック画面） ----
// 例外で落ちたときに、原因の手がかり（ELR/ESR/FAR）と一緒に
// 「落ちた顔」を出す。無言で止まるより、ずっとマシな死に方。
void display_panic(unsigned long elr, unsigned long esr, unsigned long far)
{
    const unsigned int WHITE = 0x00FFFFFF;
    const unsigned int RED = 0x00FF6666;
    const unsigned int GRAY = 0x00AAAAAA;
    const char hexd[] = "0123456789ABCDEF";
    char line[24];
    int i, cx = 960, cy = 360;

    // next16: display_init前(fb_ready=0)でも、FB確保済みなら情報を出す。
    // 旧版は赤帯だけで、例外の種類も場所も分からなかった。
    if (!fb_allocated)
        return;
    (void)fb_ready;

    // 暗い赤の背景
    fill_gradient(0x00180000, 0x003D0000);

    // 顔の輪郭
    draw_arc(cx, cy, 170, 14, 0, 359, RED);

    // ×× の目（直線2本ずつ）
    draw_line(cx - 87, cy - 52, cx - 43, cy - 8, 5, WHITE);
    draw_line(cx - 87, cy - 8, cx - 43, cy - 52, 5, WHITE);
    draw_line(cx + 43, cy - 52, cx + 87, cy - 8, 5, WHITE);
    draw_line(cx + 43, cy - 8, cx + 87, cy - 52, 5, WHITE);

    // 口は真一文字（困った顔）
    fill_rect(cx - 60, cy + 95, 120, 9, WHITE);

    draw_centered(300, "PANIC", RED, 12);
    {
        // next16: 段階番号とESRのEC(例外クラス)を大きく出す
        char sline[24];
        const char *p = "STAGE ";
        int n = 0;
        while (*p) sline[n++] = *p++;
        if (g_stage >= 10) sline[n++] = (char)('0' + g_stage / 10);
        sline[n++] = (char)('0' + g_stage % 10);
        p = "  EC ";
        while (*p) sline[n++] = *p++;
        sline[n++] = hexd[((esr >> 26) >> 4) & 0xF];
        sline[n++] = hexd[(esr >> 26) & 0xF];
        sline[n] = '\0';
        draw_centered(430, sline, WHITE, 6);
    }

    // 例外の情報（どこで・なぜ落ちたかの手がかり）
    {
        const char *labels[3] = { "ELR ", "ESR ", "FAR " };
        unsigned long vals[3];
        int k;
        vals[0] = elr;
        vals[1] = esr;
        vals[2] = far;
        for (k = 0; k < 3; k++) {
            for (i = 0; i < 4; i++)
                line[i] = labels[k][i];
            for (i = 0; i < 16; i++)
                line[4 + i] = hexd[(vals[k] >> (60 - i * 4)) & 0xF];
            line[20] = '\0';
            draw_centered(540 + k * 70, line, WHITE, 4);
        }
    }

    flush();
}

int display_checkpoint(unsigned int color)
{
    return display_checkpoint_at(color, 0);
}

// next14: 段階マーカー。帯の下(y=240)に横並びの小さい四角。
// fb_wが1280でも見える位置にし、塗り量を最小化する。
void display_marker(unsigned int color, int slot)
{
    // next18: 位置・大きさを画面サイズ比例にする。
    // 旧版は固定座標(x=slot*140,y=240)で、FBが640x480だと
    // slot6/7が画面外になりマーカー自体が見えなかった。
    unsigned int x, y;
    unsigned int mw = fb_w / 10, mh = fb_h / 18;
    unsigned int x0 = (unsigned int)slot * (fb_w / 8);
    unsigned int y0 = fb_h / 4;
    unsigned int eff_pitch = pitch;
    if (!fb_allocated)
        return;
    if (eff_pitch < fb_w * 4 || eff_pitch > 32768)
        eff_pitch = fb_w * 4;
    for (y = 0; y < mh && y0 + y < fb_h; y++) {
        unsigned int *dst = (unsigned int *)(lfb + (y0 + y) * eff_pitch) + x0;
        for (x = 0; x < mw && x0 + x < fb_w; x++)
            dst[x] = color;
    }
    __asm__ volatile("" ::: "memory"); // next19: dsb sy待ちをしない
}

// next18: FB情報を直接FBへ文字で出す（写真で読める診断）。
// バックバッファ経由の起動アートが見えない実機でも、
// 解像度とpitchが分かれば切り分けが一気に進む。
static void fb_direct_char(int x, int y, char c, unsigned int color, int scale)
{
    const char *glyph = font8x8_basic[(unsigned char)c];
    unsigned int eff_pitch = pitch;
    int row, col, dx, dy;
    if (eff_pitch < fb_w * 4 || eff_pitch > 32768)
        eff_pitch = fb_w * 4;
    for (row = 0; row < 8; row++) {
        unsigned char bits = (unsigned char)glyph[row];
        for (col = 0; col < 8; col++) {
            if (!(bits & (1 << col)))
                continue;
            for (dy = 0; dy < scale; dy++)
                for (dx = 0; dx < scale; dx++) {
                    int px = x + col * scale + dx;
                    int py = y + row * scale + dy;
                    if (px >= 0 && py >= 0 && px < (int)fb_w && py < (int)fb_h)
                        *(unsigned int *)(lfb + (unsigned int)py * eff_pitch + (unsigned int)px * 4) = color;
                }
        }
    }
}

void display_fb_info(void)
{
    char buf[40];
    int n = 0, i;
    unsigned int vals[3];
    const char *labels[3] = { "FB ", "x", " P" };
    if (!fb_allocated)
        return;
    vals[0] = fb_w; vals[1] = fb_h; vals[2] = pitch;
    for (i = 0; i < 3; i++) {
        const char *p = labels[i];
        unsigned int v = vals[i];
        char tmp[12]; int t = 0;
        while (*p) buf[n++] = *p++;
        if (v == 0) tmp[t++] = (char)48;
        while (v > 0) { tmp[t++] = (char)(48 + v % 10); v /= 10; }
        while (t > 0) buf[n++] = tmp[--t];
    }
    buf[n] = 0;
    {
        int scale = fb_w >= 1280 ? 6 : 3;
        int x = 16, y = (int)(fb_h / 4 + fb_h / 18 + 24);
        for (i = 0; buf[i]; i++) {
            fb_direct_char(x, y, buf[i], 0x00FFFFFF, scale);
            x += 9 * scale;
        }
    }
    __asm__ volatile("" ::: "memory"); // next19: dsb sy待ちをしない
}

// next14: FB先頭付近へ1ピクセル書いてdsb後に読み戻す検証。
// 戻り値 1=読み戻し一致（FBアドレス/pitch正常）、0=不一致。
int display_fb_probe(void)
{
    unsigned int eff_pitch = pitch;
    volatile unsigned int *px;
    if (!fb_allocated)
        return 0;
    if (eff_pitch < fb_w * 4 || eff_pitch > 32768)
        eff_pitch = fb_w * 4;
    px = (volatile unsigned int *)(lfb + 400 * eff_pitch);
    *px = 0x00FF00FF;
    __asm__ volatile("dsb sy" ::: "memory");
    return *px == 0x00FF00FF;
}
