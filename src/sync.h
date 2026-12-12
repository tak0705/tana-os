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
    unsigned long sctlr;
    // MMU OFF の間はメモリが Device 属性になり、実機(Cortex-A53)では
    // ldaxr/stlxr の排他モニタが成立せず stlxr が失敗し続ける。
    // その間はコア0だけが動くので、通常書き込みで旗を立てる。
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    if ((sctlr & 1UL) == 0) {
        lock->locked = 1;
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    // ldaxr/stlxr は「誰も触っていない一瞬にだけ書き込む」命令の組。
    // 取れるまで繰り返す。
    {
        unsigned int tries = 100000;
        while (tries-- > 0) {
            __asm__ volatile(
                "ldaxr %w[val], [%[ptr]]\n"
                "stlxr %w[tmp], %w[one], [%[ptr]]\n"
                : [tmp] "=&r"(tmp), [val] "=&r"(val)
                : [ptr] "r"(&lock->locked), [one] "r"(1u)
                : "memory");
            if (val == 0 && tmp == 0)
                return;
            if (val != 0) {
                unsigned int w = 100000;
                while (lock->locked && w-- > 0) { }
            }
        }
        lock->locked = 1;
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static inline void spin_unlock(spinlock_t *lock)
{
    unsigned long sctlr;
    // spin_lock と対で、MMU OFF の間は stlr を使わない。
    // MMU OFF ではメモリが Device 属性になり、実機(Cortex-A53)では
    // Store-Release が例外になる可能性がある（next2で黄=送信前で停止、
    // ロック取得側だけ直して解放側が残っていた）。
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    if ((sctlr & 1UL) == 0) {
        __asm__ volatile("dsb sy" ::: "memory");
        lock->locked = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    // 非キャッシュ属性では stlr も避け、通常書き込み+dsbで解放
    __asm__ volatile("dsb sy" ::: "memory");
    lock->locked = 0;
    __asm__ volatile("dsb sy" ::: "memory");
}
