// sched.c ― スケジューラ（タスクの切り替え係）
//
// タイマ割り込みが来るたびに、今のタスクの状態（レジスタ一式）を
// スタックに退避したフレームごと覚えておき、次のタスクの
// フレームに差し替える。タスク側が「譲る」操作をしなくても
// 強制的に切り替わるので、プリエンプティブ（横取り型）と呼ぶ。
//
// フレームの形は boot.S の irq_entry との約束：
//   272 バイト、x0〜x30 のあと 248 番地に ELR、256 番地に SPSR。

#include "sched.h"
#include "timer.h"
#include "heap.h"
#include "uart.h"

#define MAX_TASKS 8
#define TASK_STACK_SIZE (16 * 1024)
#define FRAME_SIZE 272
#define FRAME_ELR 248
#define FRAME_SPSR 256

struct task {
    unsigned long sp;      // 退避中フレームの位置
    const char *name;
    int runnable;
};

static struct task tasks[MAX_TASKS];
static int task_count;
static int current_task;
static unsigned long switch_count;
static int sched_active;

void sched_init(void)
{
    // タスク0 = 今動いている本体（シェル）。
    // sp は最初の切り替えのときに記録される。
    tasks[0].name = "shell";
    tasks[0].runnable = 1;
    tasks[0].sp = 0;
    task_count = 1;
    current_task = 0;
    switch_count = 0;
    sched_active = 0;
}

int sched_create(void (*entry)(void), const char *name)
{
    struct task *t;
    unsigned char *stack;
    unsigned long *frame;
    int i;

    if (task_count >= MAX_TASKS)
        return -1;
    stack = (unsigned char *)kmalloc(TASK_STACK_SIZE);
    if (!stack)
        return -1;

    t = &tasks[task_count];
    // スタックのてっぺんに「割り込みから戻るときと同じ形」の
    // 作り物のフレームを置く。最初の切り替えで、irq_entry が
    // これを本物と区別なく復元して、タスクの入口から動き出す。
    frame = (unsigned long *)(stack + TASK_STACK_SIZE - FRAME_SIZE);
    for (i = 0; i < FRAME_SIZE / 8; i++)
        frame[i] = 0;
    frame[FRAME_ELR / 8] = (unsigned long)entry;  // 戻り先 = 入口
    frame[FRAME_SPSR / 8] = 0x5;                  // EL1h、割り込み許可
    t->sp = (unsigned long)frame;
    t->name = name;
    t->runnable = 1;
    return task_count++;
}

void sched_start(void)
{
    sched_active = 1;
}

// 割り込みのたびに呼ばれる切り替え判断。
// 戻り値：次に復帰すべきフレームの位置（切り替えなければ今のまま）。
static unsigned long sched_tick(unsigned long cur_sp)
{
    int next;

    if (!sched_active)
        return cur_sp;
    tasks[current_task].sp = cur_sp;

    // 順番に次のタスクへ（ラウンドロビン）
    next = current_task;
    do {
        next = (next + 1) % task_count;
    } while (!tasks[next].runnable && next != current_task);
    if (next == current_task)
        return cur_sp;

    current_task = next;
    switch_count++;
    return tasks[next].sp;
}

// 割り込みの入口（boot.S の irq_entry から呼ばれる）。
// 第1引数 = 割り込まれたタスクのフレームの位置。
// 戻り値 = 復帰に使うフレームの位置（タスクが切り替われば別のもの）。
unsigned long irq_handler_c(unsigned long cur_sp)
{
    timer_irq_handler();          // タイマの後片付けとティック進行
    uart_irq_handler();           // 文字が届いていれば受け取る
    return sched_tick(cur_sp);    // ついでにタスクを切り替えるかも
}

int sched_current(void)
{
    return current_task;
}

int sched_task_count(void)
{
    return task_count;
}

const char *sched_task_name(int i)
{
    return tasks[i].name;
}

unsigned long sched_switches(void)
{
    return switch_count;
}
