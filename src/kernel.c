// ============================================================
// kernel.c ― tana-OS の本体（C言語）
//
// やること：
//   1. シリアル（UART）に起動メッセージを出す
//   2. ボード固有のシリアル番号を読み、「種」にする
//   3. HDMI に起動アートを出す
//   4. タイマ割り込みを始め、ティックが進むたびに
//      アートを描き直す（＝アニメーション）
// 本体ループは「ティック数が変わったか」を見張るだけ。
// 時間を数える仕事は割り込み側（timer.c）が裏でやっている。
// ============================================================

#include "display.h"
#include "timer.h"
#include "heap.h"

// UART0（シリアル通信の機械）のレジスタのアドレス。
// このアドレスに文字を書くと、1文字ずつ外へ送信される。
#define UART0_DR ((volatile unsigned int *)0x3F201000)
#define UART0_FR ((volatile unsigned int *)0x3F201018)

// OS の名前。名前を変えたければ、この1行だけ変えればいい。
#define OS_NAME "tana-OS"

// boot.S にあるコア1〜3 の入口
extern void secondary_entry(void);

// 起動したコアの印（コア自身が 1 にする）
static volatile int core_online[4];

// 起動アートの種（シェルの seed コマンドでも使う）
static unsigned long g_seed;

// 1文字送る
static void uart_putc(char c)
{
    while (*UART0_FR & (1 << 5)) {
    }
    *UART0_DR = (unsigned int)c;
}

// 文字列を送る
static void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n')
            uart_putc('\r');
        uart_putc(*s++);
    }
}

// 受信 FIFO にデータが来ているか（FR の RXFE ビットが 0 = データあり）
static int uart_rx_ready(void)
{
    return (*UART0_FR & (1 << 4)) == 0;
}

// 受信した1文字を取り出す（uart_rx_ready が真のときだけ呼ぶ）
static char uart_rx_char(void)
{
    return (char)(*UART0_DR & 0xFF);
}

// 64ビットの数を16進数で送る（ログ用）
static void uart_puthex(unsigned long v)
{
    const char hexd[] = "0123456789ABCDEF";
    int i;
    uart_puts("0x");
    for (i = 15; i >= 0; i--)
        uart_putc(hexd[(v >> (i * 4)) & 0xF]);
}

// 数を10進数で送る（ログ用）
static void uart_putdec(unsigned long v)
{
    char buf[20];
    int n = 0;
    if (v == 0) {
        uart_putc('0');
        return;
    }
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0)
        uart_putc(buf[--n]);
}

// 例外で落ちたときに boot.S の panic_entry から呼ばれる。
// 原因の手がかりをシリアルに出し、クラッシュ画面を描いて止まる。
void panic_c(unsigned long elr, unsigned long esr, unsigned long far)
{
    uart_puts("\nPANIC: exception\nELR: ");
    uart_puthex(elr);
    uart_puts("\nESR: ");
    uart_puthex(esr);
    uart_puts("\nFAR: ");
    uart_puthex(far);
    uart_putc('\n');

    display_panic(elr, esr, far);

    while (1) {
    }
}

// ---- 簡易シェル（シリアル入力） ----
// 打った文字を1行ためて、Enter でコマンドとして実行する。

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

// 1行分のコマンドを実行する
static void shell_exec(const char *line)
{
    // 打ったコマンドを HDMI 画面の隅にも出す（"> help" の形で）
    {
        char disp[48];
        int i;
        disp[0] = '>';
        disp[1] = ' ';
        for (i = 0; line[i] && i < 45; i++)
            disp[2 + i] = line[i];
        disp[2 + i] = '\0';
        display_set_shell_line(disp);
    }

    if (str_eq(line, "help")) {
        uart_puts("commands:\n");
        uart_puts("  help   - this list\n");
        uart_puts("  seed   - show the art seed\n");
        uart_puts("  temp   - show cpu temperature\n");
        uart_puts("  tick   - show tick count\n");
        uart_puts("  cores  - show online cores\n");
        uart_puts("  mem    - show heap usage\n");
        uart_puts("  memtest - test the allocator\n");
        uart_puts("  panic  - trigger the panic screen\n");
        uart_puts("  clear  - clear the terminal\n");
    } else if (str_eq(line, "seed")) {
        uart_puts("seed: ");
        uart_puthex(g_seed);
        uart_putc('\n');
    } else if (str_eq(line, "temp")) {
        int tok;
        unsigned int tmc = board_temp_milli(&tok);
        if (tok) {
            uart_puts("cpu temp: ");
            uart_putdec(tmc / 1000);
            uart_putc('.');
            uart_putc((char)('0' + (tmc % 1000) / 100));
            uart_puts(" C\n");
        } else {
            uart_puts("cpu temp: unknown\n");
        }
    } else if (str_eq(line, "tick")) {
        uart_puts("tick: ");
        uart_putdec(timer_ticks());
        uart_putc('\n');
    } else if (str_eq(line, "cores")) {
        uart_puts("cores online: 0");
        if (core_online[1])
            uart_puts(" 1");
        if (core_online[2])
            uart_puts(" 2");
        if (core_online[3])
            uart_puts(" 3");
        uart_putc('\n');
    } else if (str_eq(line, "mem")) {
        unsigned long total, used, freeb;
        heap_stats(&total, &used, &freeb);
        uart_puts("heap total: ");
        uart_putdec(total / 1024);
        uart_puts(" KB\nheap used:  ");
        uart_putdec(used / 1024);
        uart_puts(" KB\nheap free:  ");
        uart_putdec(freeb / 1024);
        uart_puts(" KB\n");
    } else if (str_eq(line, "memtest")) {
        uart_puts(heap_memtest() ? "memtest: OK\n" : "memtest: FAIL\n");
    } else if (str_eq(line, "panic")) {
        uart_puts("ok, panicking on purpose...\n");
        __asm__ volatile("brk #0");
    } else if (str_eq(line, "clear")) {
        uart_puts("\033[2J\033[H");
    } else {
        uart_puts("unknown command: ");
        uart_puts(line);
        uart_puts("\n(try 'help')\n");
    }
}

static char line_buf[64];
static int line_len;
static int skip_lf;   // \r の直後の \n を読み飛ばすための印

// 受信した1文字をシェルに渡す（エコーと行編集もここ）
static void shell_feed(char c)
{
    if (skip_lf) {
        skip_lf = 0;
        if (c == '\n')
            return;
    }
    if (c == '\r' || c == '\n') {
        if (c == '\r')
            skip_lf = 1;
        uart_putc('\r');
        uart_putc('\n');
        line_buf[line_len] = '\0';
        if (line_len > 0)
            shell_exec(line_buf);
        line_len = 0;
        uart_puts("tana> ");
    } else if (c == 0x7F || c == '\b') {
        // バックスペース：1文字消す
        if (line_len > 0) {
            line_len--;
            uart_puts("\b \b");
        }
    } else if (c >= ' ' && c < 0x7F) {
        if (line_len < 63) {
            line_buf[line_len++] = c;
            uart_putc(c);   // エコー（打った文字をそのまま返す）
        }
    }
}

// boot.S から呼ばれる入口
void kernel_main(void)
{    unsigned long serial, seed;
    unsigned long last;

    uart_puts(OS_NAME " booting on AArch64...\n");

    // このボードだけの番号を読む。これが起動アートの「種」になる。
    serial = board_serial();
    uart_puts("board serial: ");
    uart_puthex(serial);
    uart_putc('\n');

    // 種の決め方：
    //   テスト時（make SEED=...）は指定された値を使う。
    //   通常はボードのシリアル番号そのまま。
    //   読めなかった場合（0）は、固定の予備の種を使う。
#ifdef FORCE_SEED
    seed = (unsigned long)FORCE_SEED;
#else
    seed = serial;
#endif
    if (seed == 0)
        seed = 0x74616E612D4F53ULL;   // "tana-OS" の文字コード
    g_seed = seed;

    uart_puts("art seed: ");
    uart_puthex(seed);
    uart_putc('\n');

    if (!display_init(OS_NAME, seed)) {
        uart_puts("HDMI framebuffer: FAILED\n");
        while (1) {
        }
    }
    uart_puts("HDMI framebuffer: OK\n");

    // CPU の温度をログに出す（顔の表情にも使っている値）
    {
        int tok;
        unsigned int tmc = board_temp_milli(&tok);
        if (tok) {
            uart_puts("cpu temp: ");
            uart_putdec(tmc / 1000);
            uart_putc('.');
            uart_putc((char)('0' + (tmc % 1000) / 100));
            uart_puts(" C\n");
        } else {
            uart_puts("cpu temp: unknown\n");
        }
    }

    // タイマ割り込み開始（100ミリ秒ごとにティックが進む）
    timer_init();
    uart_puts("timer: OK\n");

    // 寝ているコア1〜3を起こす。
    // スピンテーブルは 0xD8 から8バイトずつ並んでいて、
    // 0xD8=コア0、0xE0=コア1、0xE8=コア2、0xF0=コア3 の行き先入れ。
    *(volatile unsigned long *)0xE0 = (unsigned long)secondary_entry;
    *(volatile unsigned long *)0xE8 = (unsigned long)secondary_entry;
    *(volatile unsigned long *)0xF0 = (unsigned long)secondary_entry;
    __asm__ volatile("sev");
    {
        // 全員そろうか、2秒（20ティック）だけ待つ
        unsigned long start = timer_ticks();
        while (timer_ticks() - start < 20) {
            if (core_online[1] && core_online[2] && core_online[3])
                break;
        }
        uart_puts("cores online: 0");
        if (core_online[1])
            uart_puts(" 1");
        if (core_online[2])
            uart_puts(" 2");
        if (core_online[3])
            uart_puts(" 3");
        uart_putc('\n');
    }

    // メモリ管理の初期化（kmalloc が使えるようになる）
    heap_init();
    uart_puts("heap: OK\n");

    // シェルのプロンプトを出して、入力待ちに入る
    uart_puts("tana> ");

    // 本体ループ：ティックが進んだら、その時刻のアートを描く
    last = timer_ticks();
    while (1) {
        unsigned long t;

        // シリアルに文字が来ていたらシェルに渡す
        while (uart_rx_ready())
            shell_feed(uart_rx_char());

        t = timer_ticks();
        if (t != last) {
            last = t;
            display_frame(t);
#ifdef PANIC_TEST
            // テスト用：3秒後にわざと例外を起こして
            // クラッシュ画面を確認する（make PANIC_TEST=1 のときだけ）
            if (t == 30)
                __asm__ volatile("brk #0");
#endif
        }
    }
}

// コア1〜3 の本体（boot.S の secondary_entry から呼ばれる）。
// 起きた印を付けて、自分の担当エリアの顔を描き続ける。
void secondary_main(unsigned long core)
{
    unsigned long last;

    core_online[core] = 1;
    display_mini_frame((int)core, 0);

    last = timer_ticks();
    while (1) {
        unsigned long t = timer_ticks();
        if (t != last) {
            last = t;
            display_mini_frame((int)core, t);
        }
    }
}
