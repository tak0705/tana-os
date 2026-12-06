#pragma once

// 100ミリ秒周期のタイマ割り込みを開始する。
void timer_init(void);

// 起動してからのティック数（100ミリ秒 = 1ティック）を返す。
unsigned long timer_ticks(void);

// 割り込みが来たときに boot.S から呼ばれる処理。
// 自分で呼ぶためのものではない。
void irq_handler_c(void);
