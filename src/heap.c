// heap.c ― メモリ管理の土台（kmalloc / kfree）
//
// 仕組み：ヒープ（貸し出し用のメモリ領域）を「ブロック」の列として管理する。
// 各ブロックは [管理情報 | 中身] の形で、中身だけを貸し出す。
// 貸すときは空きブロックを探し（最初に見つかったものを使う＝first-fit）、
// 大きすぎたら後ろを切り分けて新しい空きブロックにする。
// 返すときは、隣のブロックが空いていれば合体させて大きな空きに戻す。
//
// ヒープの置き場所：カーネルの BSS の直後から HEAP_SIZE バイト。
// 始まりのアドレスはリンカスクリプト（link.ld）の __heap_start が決める。

#include "heap.h"

extern char __heap_start[];

#define HEAP_SIZE (32UL * 1024 * 1024)   // 32 MB

// ブロックの管理情報（中身の直前に置く）
struct block {
    unsigned long size;    // 中身の大きさ（バイト、16の倍数）
    struct block *next;    // 次のブロック（アドレス順につなぐ）
    unsigned long free;    // 1 = 空き、0 = 使用中
    unsigned long _pad;    // 管理情報を32バイトにして、中身を16バイト境界にそろえる
};

static struct block *heap_head;

#define ALIGN16(x) (((x) + 15) & ~15UL)
#define MIN_SPLIT 32   // 切り分けの余りがこれ未満なら分割しない

void heap_init(void)
{
    // 最初はヒープ全体が1つの大きな空きブロック
    heap_head = (struct block *)__heap_start;
    heap_head->size = HEAP_SIZE - sizeof(struct block);
    heap_head->next = 0;
    heap_head->free = 1;
}

void *kmalloc(unsigned long size)
{
    struct block *b;

    if (size == 0)
        return 0;
    size = ALIGN16(size);

    for (b = heap_head; b; b = b->next) {
        if (!b->free || b->size < size)
            continue;

        // 余りが十分大きければ、後ろを新しい空きブロックに切り分ける
        if (b->size - size >= sizeof(struct block) + MIN_SPLIT) {
            struct block *rest =
                (struct block *)((char *)(b + 1) + size);
            rest->size = b->size - size - sizeof(struct block);
            rest->free = 1;
            rest->next = b->next;
            b->next = rest;
            b->size = size;
        }
        b->free = 0;
        return (void *)(b + 1);
    }
    return 0;   // 空きが足りない
}

void kfree(void *p)
{
    struct block *b, *prev;

    if (!p)
        return;
    b = ((struct block *)p) - 1;
    b->free = 1;

    // 後ろのブロックが空きなら合体させる
    if (b->next && b->next->free) {
        b->size += sizeof(struct block) + b->next->size;
        b->next = b->next->next;
    }

    // 前のブロックが空きなら、そちらに合体させる
    prev = heap_head;
    if (prev != b) {
        while (prev && prev->next != b)
            prev = prev->next;
        if (prev && prev->free) {
            prev->size += sizeof(struct block) + b->size;
            prev->next = b->next;
        }
    }
}

void heap_stats(unsigned long *total, unsigned long *used,
                unsigned long *free_bytes)
{
    unsigned long u = 0, f = 0;
    struct block *b;

    for (b = heap_head; b; b = b->next) {
        if (b->free)
            f += b->size;
        else
            u += b->size;
    }
    *total = HEAP_SIZE;
    *used = u;
    *free_bytes = f;
}

int heap_memtest(void)
{
    unsigned char *a, *b, *c, *big;
    unsigned long i;

    // 3つのブロックを確保して、別々の模様を書く
    a = (unsigned char *)kmalloc(100);
    b = (unsigned char *)kmalloc(1000);
    c = (unsigned char *)kmalloc(5000);
    if (!a || !b || !c)
        return 0;
    for (i = 0; i < 100; i++)
        a[i] = 0xA5;
    for (i = 0; i < 1000; i++)
        b[i] = 0x5A;
    for (i = 0; i < 5000; i++)
        c[i] = (unsigned char)i;

    // 隣のブロックに混ざっていないか確認する
    for (i = 0; i < 100; i++)
        if (a[i] != 0xA5)
            return 0;
    for (i = 0; i < 1000; i++)
        if (b[i] != 0x5A)
            return 0;
    for (i = 0; i < 5000; i++)
        if (c[i] != (unsigned char)i)
            return 0;

    // 真ん中を返して、同じくらいの大きさがまた取れるか確認する
    kfree(b);
    b = (unsigned char *)kmalloc(900);
    if (!b)
        return 0;
    for (i = 0; i < 900; i++)
        b[i] = 0xC3;
    for (i = 0; i < 900; i++)
        if (b[i] != 0xC3)
            return 0;
    kfree(b);

    // 全部返したら、大きな塊が取れるはず（合体の確認）
    kfree(a);
    kfree(c);
    big = (unsigned char *)kmalloc(1024 * 1024);
    if (!big)
        return 0;
    kfree(big);
    return 1;
}
