// mmu.c ― 仮想メモリ（MMU）
//
// MMU は「アドレス変換の機械」。CPU が出すアドレス（仮想アドレス）を、
// ページテーブルに従って本物のアドレス（物理アドレス）に変換する。
// テーブルに載っていないアドレスに触ると例外（フォールト）になり、
// パニック画面に FAR（触ったアドレス）が出る。
//
// このOSの割り当て（今は仮想＝物理の等値写像、いわゆる identity map）：
//   0x00000000〜0x3F000000 : RAM（通常メモリ）
//   0x3F000000〜0x40000000 : 周辺機器（デバイスメモリ）
//   0x40000000〜0x80000000 : 周辺機器その2（QA7 など）
//   0x20000000 の 2MB だけ : ユーザープログラム用（EL0 からも触れる）
//
// 粒度は 4KB、テーブルは2段（L1 が 1GB ずつ、L2 が 2MB ずつ）。

#include "mmu.h"

// メモリ属性の番号（MAIR レジスタに並べる）
//   0番 = デバイス（キャッシュなし・並び替えなし。機器のレジスタ用）
//   1番 = 通常メモリ（キャッシュなし。安全側に倒した設定）
#define ATTR_DEVICE 0
#define ATTR_NORMAL 1
#define ATTR_NC 2

// ブロック記述子の部品
#define BLOCK_VALID (1UL << 0)        // 有効
#define BLOCK_AF    (1UL << 10)       // アクセス済みフラグ（これが無いと例外になる）
#define BLOCK_SH_INNER (3UL << 8)     // 通常メモリの共有設定
#define BLOCK_AP_EL0 (1UL << 6)       // EL0（ユーザーモード）からも触れる

// RAM 用（カーネルだけ）と、ユーザー用と、デバイス用の3種
#define DESC_NORMAL_KERNEL \
    (BLOCK_VALID | BLOCK_AF | BLOCK_SH_INNER | (ATTR_NORMAL << 2))
#define DESC_NORMAL_USER \
    (DESC_NORMAL_KERNEL | BLOCK_AP_EL0)
#define DESC_DEVICE \
    (BLOCK_VALID | BLOCK_AF | (ATTR_DEVICE << 2))
// next19: GPU/FB領域(0x3C000000-)は非キャッシュ通常メモリ
#define DESC_NC \
    (BLOCK_VALID | BLOCK_AF | BLOCK_SH_INNER | (ATTR_NC << 2))

// ページテーブル本体（4KB 境界にそろえる。BSS なので起動時にゼロ済み）
static unsigned long l1_table[512] __attribute__((aligned(4096)));
static unsigned long l2_table[512] __attribute__((aligned(4096)));

#define USER_BASE 0x20000000UL   // ユーザープログラムを置く場所

void mmu_init(void)
{
    int i;
    unsigned long v;

    // L2：最初の 1GB を 2MB ずつに区切る
    for (i = 0; i < 512; i++) {
        unsigned long addr = (unsigned long)i * 0x200000UL;
        unsigned long desc;
        if (addr >= 0x3F000000UL)
            desc = DESC_DEVICE;              // 周辺機器の領域
        else if (addr >= 0x3C000000UL)
            desc = DESC_NC;                  // next19: GPU/FB領域
        else if (addr == USER_BASE)
            desc = DESC_NORMAL_USER;         // ユーザー用 RAM
        else
            desc = DESC_NORMAL_KERNEL;       // 普通の RAM
        l2_table[i] = addr | desc;
    }

    // L1：0〜1GB は L2 テーブルへ、1〜2GB はデバイスの大きなブロック
    l1_table[0] = (unsigned long)l2_table | 3UL;   // テーブル記述子
    l1_table[1] = 0x40000000UL | DESC_DEVICE;      // QA7 など

    // MAIR：属性の対応表（0番=デバイス、1番=通常）
    __asm__ volatile("msr mair_el1, %0" :: "r"((0x44UL << 16) | (0xFFUL << 8) | 0x00UL) /* next19: 1=WB,2=NC */);

    // TCR：仮想アドレスは 39 ビット分使う（T0SZ=25）、粒は 4KB、
    // TTBR1 側は使わない（EPD1=1）
    __asm__ volatile("msr tcr_el1, %0" :: "r"(25UL | (1UL << 23)));

    // TTBR0：L1 テーブルの場所を教える
    __asm__ volatile("msr ttbr0_el1, %0" :: "r"((unsigned long)l1_table));

    // ページテーブルを RAM へ書き戻してから有効化（実機キャッシュ対策）
    {
        unsigned long a;
        for (a = (unsigned long)l2_table; a < (unsigned long)l2_table + 4096; a += 64)
            __asm__ volatile("dc civac, %0" :: "r"(a));
        for (a = (unsigned long)l1_table; a < (unsigned long)l1_table + 4096; a += 64)
            __asm__ volatile("dc civac, %0" :: "r"(a));
        __asm__ volatile("dsb sy" ::: "memory");
    }
    // 古い変換キャッシュ（TLB）を捨てて、反映を待つ
    __asm__ volatile("tlbi vmalle1");
    __asm__ volatile("dsb ish");
    __asm__ volatile("isb");

    // SCTLR：M ビット（MMU 有効）と I ビット（命令キャッシュ）を立てる
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(v));
    v |= (1UL << 0) | (1UL << 12) | (1UL << 2); // next19: D-cache有効(RAMはWB、FBはNC)
    __asm__ volatile("msr sctlr_el1, %0" :: "r"(v));
    __asm__ volatile("isb");
}
