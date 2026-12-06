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

// boot.S から呼ばれる入口
void kernel_main(void)
{
    unsigned long serial, seed;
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

    // タイマ割り込み開始（100ミリ秒ごとにティックが進む）
    timer_init();
    uart_puts("timer: OK\n");

    // 本体ループ：ティックが進んだら、その時刻のアートを描く
    last = timer_ticks();
    while (1) {
        unsigned long t = timer_ticks();
        if (t != last) {
            last = t;
            display_frame(t);
        }
    }
}
