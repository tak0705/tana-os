#pragma once

// 100ミリ秒周期のタイマ割り込みを開始する。
void timer_init(void);

// 起動してからのティック数（100ミリ秒 = 1ティック）を返す。
unsigned long timer_ticks(void);

// タイマ割り込みの中身（次のタイマを仕掛けてティックを進める）。
// 割り込みの入口そのものは sched.c の irq_handler_c が担う。
void timer_irq_handler(void);
