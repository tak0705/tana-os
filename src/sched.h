// sched.h ― スケジューラ（タスク切り替え）の宣言

#pragma once

// 本体（シェル）をタスク0として登録する
void sched_init(void);

// 新しいタスクを作る。戻り値：タスク番号（失敗は -1）。
// entry はタスクの入口の関数。タスクは戻らず動き続ける前提。
int sched_create(void (*entry)(void), const char *name);

// 切り替えを開始する
void sched_start(void);

// 状態表示用
int sched_current(void);
int sched_task_count(void);
const char *sched_task_name(int i);
unsigned long sched_switches(void);
