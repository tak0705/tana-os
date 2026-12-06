// ============================================================
// boot.S ― 電源を入れた直後、最初に動くプログラム（アセンブリ言語）
//
// やること：
//   1. コア0だけを動かす（他は止める）
//   2. スタック（作業机）を用意する
//   3. .bss（初期値ゼロの変数置き場）をゼロで埋める
//   4. 実行レベルを EL1 に落とす（OS が動く標準のレベル）
//   5. 割り込みベクタ（割り込みが来たときの飛び先表）を登録する
//   6. C言語の kernel_main() を呼ぶ
// ============================================================

    .section ".text.boot"       // このコードは先頭に置く、という印
    .global _start              // _start が入口だと外に宣言

_start:
    // --- コア0だけを動かす ---
    mrs     x0, mpidr_el1       // 自分のコア番号を読む
    and     x0, x0, #3          // 下位2ビットだけ取り出す（0〜3）
    cbnz    x0, halt            // 0でなければ halt へ

    // --- スタックを用意する ---
    // 今いるレベルのスタックだけ設定する。EL1 用のスタックは、
    // レベルを落とす直前に各 drop 経路の中で設定する。
    // （注意：sp_el2 は EL2 自身からは触れない。触ると未定義命令
    // 　例外で落ちる。自分のスタックは mov sp で設定するのが決まり）
    ldr     x0, =_start         // スタックは _start（0x80000）の下向き
    mov     sp, x0

    // --- .bss 領域をゼロで埋める ---
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
bss_loop:
    cmp     x0, x1
    b.ge    bss_done
    str     xzr, [x0], #8
    b       bss_loop
bss_done:

    // --- 実行レベルを EL1 に落とす ---
    // 起動直後は EL3 か EL2 にいる。OS の本体は EL1 で動かすのが標準。
    // 「上のレベルで設定を書いて eret（例外から戻る命令）で降りる」
    // というのが、レベルを下げる唯一の正規の方法。
    mrs     x0, CurrentEL
    lsr     x0, x0, #2          // レベル番号（1,2,3）を取り出す
    cmp     x0, #3
    b.eq    drop_el3
    cmp     x0, #2
    b.eq    drop_el2
    b       at_el1

drop_el3:
    ldr     x1, =_start         // EL1 用スタックを先に設定
    msr     sp_el1, x1
    mov     x0, #0x401          // SCR_EL3: 下を AArch64 に、セキュア解除
    msr     scr_el3, x0
    mov     x0, #0x3c9          // SPSR_EL3: 割り込み全部マスク + EL2h
    msr     spsr_el3, x0
    adr     x0, drop_el2        // 降りた先のアドレス
    msr     elr_el3, x0
    eret

drop_el2:
    ldr     x1, =_start         // EL1 用スタックを先に設定
    msr     sp_el1, x1
    mov     x0, #(1 << 31)      // HCR_EL2.RW: EL1 を AArch64 に
    msr     hcr_el2, x0
    mov     x0, #0x3c5          // SPSR_EL2: 割り込み全部マスク + EL1h
    msr     spsr_el2, x0
    adr     x0, at_el1
    msr     elr_el2, x0
    eret

at_el1:
    // --- 割り込みベクタを登録する ---
    ldr     x0, =vectors
    msr     vbar_el1, x0

    bl      kernel_main         // C言語の本体を呼ぶ

halt:
    wfe                         // 省電力で待機
    b       halt

// ============================================================
// 割り込みベクタ表（2048バイト境界にそろえる決まり）
// 割り込みや例外が起きると、種類に応じてこの表の決まった位置に
// CPU が自動で飛んでくる。1枠 = 128バイト。
// 今回使うのは「現在のレベル（EL1h）で IRQ が来た」ときの枠だけ。
// それ以外は exc_handler（止まるだけ）へ。
// ============================================================

    .section ".text.vectors"
    .align 11
    .global vectors
vectors:
    b       panic_entry         // EL1t 同期例外
    .align 7
    b       panic_entry         // EL1t IRQ
    .align 7
    b       panic_entry         // EL1t FIQ
    .align 7
    b       panic_entry         // EL1t エラー
    .align 7
    b       panic_entry         // EL1h 同期例外
    .align 7
    b       irq_entry           // EL1h IRQ ← タイマ割り込みはここに来る
    .align 7
    b       panic_entry         // EL1h FIQ
    .align 7
    b       panic_entry         // EL1h エラー
    .align 7
    b       panic_entry         // 下位レベル（AArch64）同期例外
    .align 7
    b       panic_entry         // 下位レベル IRQ
    .align 7
    b       panic_entry         // 下位レベル FIQ
    .align 7
    b       panic_entry         // 下位レベル エラー
    .align 7
    b       panic_entry         // 下位レベル（AArch32）同期例外
    .align 7
    b       panic_entry         // 下位レベル IRQ
    .align 7
    b       panic_entry         // 下位レベル FIQ
    .align 7
    b       panic_entry         // 下位レベル エラー

// ============================================================
// panic_entry ― 想定外の例外が来たときの入口（自作クラッシュ画面）
// 例外の情報（どこで・なぜ落ちたか）をレジスタから拾って
// C の panic_c() に渡す。panic_c は戻ってこない。
// ============================================================

    .section ".text"
    .global panic_entry
panic_entry:
    mrs     x0, elr_el1         // 落ちた場所（戻りアドレス）
    mrs     x1, esr_el1         // 落ちた理由
    mrs     x2, far_el1         // 関係したアドレス（メモリ系の例外）
    bl      panic_c
    b       panic_entry         // 万一戻ってきたら、ここで止まる

// ============================================================
// irq_entry ― IRQ が来たときの入口
// 作業中のレジスタ（計算に使う手元の値）を全部スタックに退避して
// C の irq_handler_c() を呼び、終わったら元に戻して eret で復帰する。
// これをやらないと、割り込みの前後で計算が壊れる。
// ============================================================

    .section ".text"
    .global irq_entry
irq_entry:
    sub     sp, sp, #256
    stp     x0, x1, [sp, #0]
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    stp     x8, x9, [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]
    str     x30, [sp, #240]

    bl      irq_handler_c       // C側の処理（timer.c）

    ldr     x30, [sp, #240]
    ldp     x28, x29, [sp, #224]
    ldp     x26, x27, [sp, #208]
    ldp     x24, x25, [sp, #192]
    ldp     x22, x23, [sp, #176]
    ldp     x20, x21, [sp, #160]
    ldp     x18, x19, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8, x9, [sp, #64]
    ldp     x6, x7, [sp, #48]
    ldp     x4, x5, [sp, #32]
    ldp     x2, x3, [sp, #16]
    ldp     x0, x1, [sp, #0]
    add     sp, sp, #256
    eret                        // 割り込み前の場所に戻る

// ============================================================
// secondary_entry ― コア1〜3 の入口
// ファームウェアは、スピンテーブル（0xD8 / 0xE0 / 0xE8 番地）に
// 行き先アドレスが書かれるまで、他のコアを待機させている。
// コア0 が kernel_main の中でこのアドレスを書くと、
// 待っていたコアがここから動き出す。
// ============================================================

    .section ".text"
    .global secondary_entry
secondary_entry:
    mrs     x19, mpidr_el1      // 自分のコア番号（x19 に保持）
    and     x19, x19, #3

    // スタック：コアごとに _start の下を 4KB ずつずらして使う
    ldr     x0, =_start
    sub     x0, x0, x19, lsl #12
    mov     sp, x0
    msr     sp_el1, x0

    // EL1 に落とす（コア0 と同じ手順）
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    cmp     x0, #2
    b.ne    sec_el1
    mov     x0, #(1 << 31)
    msr     hcr_el2, x0
    mov     x0, #0x3c5
    msr     spsr_el2, x0
    adr     x0, sec_el1
    msr     elr_el2, x0
    eret

sec_el1:
    ldr     x0, =vectors
    msr     vbar_el1, x0
    mov     x0, x19             // 第1引数 = コア番号
    bl      secondary_main      // C側の本体（kernel.c）
    b       halt
