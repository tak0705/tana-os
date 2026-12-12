// ============================================================
// timer.c ― タイマ割り込み（「時間で動く」ための土台）
//
// CPU 内蔵の汎用タイマを 100ミリ秒ごとに鳴らす。
// 鳴るたびに割り込みが発生し、boot.S の irq_entry 経由で
// irq_handler_c() が呼ばれる。ここでは次のタイマを仕掛けて
// ティック数（経過カウンタ）を1つ進めるだけ。
// 実際の描画などの重い仕事は、本体ループ側がティック数の
// 変化を見て行う（割り込み処理は短く保つのが鉄則）。
//
// Pi 3 では、タイマ割り込みは QA7 という割り込み係の回路を
// 通って届く。その住所（0x40000040 など）もここで設定する。
// ============================================================

#include "timer.h"

// QA7（コアごとの割り込み係）のレジスタ
#define CORE0_TIMER_IRQCNTL ((volatile unsigned int *)0x40000040)
#define CORE0_IRQ_SOURCE    ((volatile unsigned int *)0x40000060)
#define CNTP_IRQ_BIT        (1 << 1)   // EL1 物理タイマの割り込み番号

static unsigned long interval;         // 100ミリ秒ぶんのカウント数
static volatile unsigned long ticks;   // 経過ティック数

// CPU の特殊レジスタ（システムレジスタ）の読み書き
static unsigned long read_cntfrq(void)
{
    unsigned long v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static void write_cntp_tval(unsigned long v)
{
    __asm__ volatile("msr cntp_tval_el0, %0" ::"r"(v));
}

static void write_cntp_ctl(unsigned long v)
{
    __asm__ volatile("msr cntp_ctl_el0, %0" ::"r"(v));
}

void timer_init(void)
{
    // タイマの時計は 1秒間に何カウント進むかが機種で違うので、
    // まず周波数を読んで「100ミリ秒ぶん」を計算する。
    unsigned long freq = read_cntfrq();
    // next15: 実機ファームウェアがCNTFRQ未設定(0)だとinterval=0で
    // タイマIRQが即時再発火し続け、IRQ有効化直後に固まる。
    if (freq == 0)
        freq = 19200000UL;             // Pi3の標準値で代用
    interval = freq / 10;              // 100ミリ秒
    if (interval == 0)
        interval = 1920000UL;

    ticks = 0;
    write_cntp_tval(interval);         // 最初のタイマを仕掛ける
    write_cntp_ctl(1);                 // タイマ有効化（割り込みマスク解除）

    *CORE0_TIMER_IRQCNTL = CNTP_IRQ_BIT;   // QA7 でタイマ割り込みを通す

    // next15: IRQ有効化はここではしない。旧版はtimer_init直後に
    // daifclrしており、保留中IRQ(UART受信タイムアウト等)や
    // interval=0のタイマIRQ嵐でseg9到達前に固まる疑いがあった。
    // 有効化はkernel_mainのsched_start直前(daifclr)で行う。
}

unsigned long timer_ticks(void)
{
    return ticks;
}

// 割り込みハンドラ本体（sched.c の irq_handler_c から呼ばれる）
void timer_irq_handler(void)
{
    // タイマからの割り込みか確認する
    if (*CORE0_IRQ_SOURCE & CNTP_IRQ_BIT) {
        write_cntp_tval(interval);     // 次の100ミリ秒を仕掛け直す
        ticks++;                       // 経過を1つ進める
    }
}
