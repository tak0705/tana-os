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

    // 本体ループ：ティックが進んだら、その時刻のアートを描く
    last = timer_ticks();
    while (1) {
        unsigned long t = timer_ticks();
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
