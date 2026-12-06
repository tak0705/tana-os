// exec.c ― ELFローダ＋システムコール
//
// 「OS の上で別のプログラムが動く」ための仕組み。
// 1. ELF ファイル（プログラムの配布形式）を解釈して、
//    ユーザー領域（0x20000000 の 2MB）に中身を並べる
// 2. 実行レベルを EL0（ユーザーモード）に落として実行する
// 3. プログラムが OS に用事があるときは SVC 命令で呼び出す
//    （システムコール）。窓口はここだけに絞るのが OS の基本。
//
// システムコール一覧（番号は x8、引数は x0・x1）：
//   0 = 終了（x0 = 終了コード）
//   1 = 書き出し（x0 = 文字列の場所、x1 = 長さ）→ 戻り値：書いた長さ

#include "exec.h"
#include "uart.h"

// mmu.c の割り当てと同じ、ユーザー領域の場所と大きさ
#define USER_BASE 0x20000000UL
#define USER_SIZE 0x200000UL

// ELF64 のヘッダ（先頭の設計図）
struct elf_ehdr {
    unsigned char ident[16];
    unsigned short type, machine;
    unsigned int version;
    unsigned long entry, phoff, shoff;
    unsigned int flags;
    unsigned short ehsize, phentsize, phnum;
    unsigned short shentsize, shnum, shstrndx;
};

// ELF64 のプログラムヘッダ（「どこをどこへ並べるか」の表）
struct elf_phdr {
    unsigned int type, flags;
    unsigned long offset, vaddr, paddr;
    unsigned long filesz, memsz, align;
};

// boot.S にある、EL0 へ降りる関数
extern long enter_user(unsigned long entry, unsigned long sp);

// 終了時に戻ってくるための、カーネルのスタック位置（boot.S が使う）
unsigned long user_return_sp;
// ユーザーへ降りる前の割り込みマスク状態（boot.S が使う）。
// SVC で戻るときは eret を使わないので、マスクは手で戻す必要がある。
unsigned long user_saved_daif;

// boot.S の svc_entry が保存したレジスタ一式（x0 が先頭に並ぶ）
struct trap_frame {
    unsigned long x[31];
};

// システムコールの窓口。戻り値：0 = ユーザーへ復帰、1 = 終了
long svc_dispatch(struct trap_frame *f)
{
    unsigned long num = f->x[8];

    if (num == 0) {
        // 終了：x0 に入っている終了コードが、そのまま
        // enter_user の戻り値になる（boot.S の終了経路が拾う）
        return 1;
    }
    if (num == 1) {
        // 書き出し：ユーザーの文字列をシリアルに出す。
        // ユーザー領域の中だけ許可する（OS のメモリは読ませない）。
        const char *p = (const char *)f->x[0];
        unsigned long i, len = f->x[1];
        if (len > USER_SIZE ||
            f->x[0] < USER_BASE ||
            f->x[0] > USER_BASE + USER_SIZE - len) {
            f->x[0] = (unsigned long)-1;
            return 0;
        }
        for (i = 0; i < len; i++)
            uart_putc(p[i]);
        f->x[0] = len;
        return 0;
    }
    f->x[0] = (unsigned long)-1;   // 知らない番号
    return 0;
}

long exec_run(const unsigned char *img, unsigned long size)
{
    const struct elf_ehdr *eh = (const struct elf_ehdr *)img;
    int i;

    if (size < sizeof(*eh))
        return -1;
    // マジック（0x7F 'E' 'L' 'F'）、64ビット、AArch64 か確かめる
    if (eh->ident[0] != 0x7F || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F')
        return -1;
    if (eh->ident[4] != 2 || eh->machine != 0xB7)
        return -1;

    // プログラムヘッダの表に従って、並べるもの（PT_LOAD）を並べる
    for (i = 0; i < eh->phnum; i++) {
        const struct elf_phdr *ph = (const struct elf_phdr *)
            (img + eh->phoff + (unsigned long)i * eh->phentsize);
        unsigned long j;
        if (ph->type != 1)
            continue;   // PT_LOAD 以外は飛ばす
        if (ph->vaddr < USER_BASE ||
            ph->vaddr + ph->memsz > USER_BASE + USER_SIZE)
            return -1;
        if (ph->offset + ph->filesz > size)
            return -1;
        for (j = 0; j < ph->filesz; j++)
            ((unsigned char *)ph->vaddr)[j] = img[ph->offset + j];
        for (j = ph->filesz; j < ph->memsz; j++)
            ((unsigned char *)ph->vaddr)[j] = 0;
    }

    if (eh->entry < USER_BASE || eh->entry >= USER_BASE + USER_SIZE)
        return -1;

    // ユーザーのスタックは領域のいちばん上。EL0 へ降りて実行する。
    return enter_user(eh->entry, USER_BASE + USER_SIZE);
}
