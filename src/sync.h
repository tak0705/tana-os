// sync.h ― スピンロック
//
// 複数のコアやタスクが「同じもの」を同時に触ると壊れる。
// スピンロックは、そのための一番単純な交通整理：
// 先に旗を立てた者だけが進み、他は旗が下りるまでその場で待つ。
// 持っている間は短く、が鉄則（待つ側は空回しし続けるので）。

#pragma once

typedef struct {
    volatile unsigned int locked;
} spinlock_t;

static inline void spin_lock(spinlock_t *lock)
{
    unsigned int tmp, val;
    // ldaxr/stlxr は「誰も触っていない一瞬にだけ書き込む」命令の組。
    // 取れるまで繰り返す。
    __asm__ volatile(
        "1: ldaxr %w[val], [%[ptr]]\n"
        "   cbnz  %w[val], 1b\n"
        "   stlxr %w[tmp], %w[one], [%[ptr]]\n"
        "   cbnz  %w[tmp], 1b\n"
        : [tmp] "=&r"(tmp), [val] "=&r"(val)
        : [ptr] "r"(&lock->locked), [one] "r"(1u)
        : "memory");
}

static inline void spin_unlock(spinlock_t *lock)
{
    // stlr は「それまでの書き込みが全部済んでから旗を下ろす」命令
    __asm__ volatile("stlr %w[src], [%[ptr]]"
                     :
                     : [ptr] "r"(&lock->locked), [src] "r"(0u)
                     : "memory");
}
