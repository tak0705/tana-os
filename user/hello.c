// hello.c ― ユーザープログラムの例
//
// このプログラムは OS の一部ではなく、「OS の上で動くアプリ」。
// EL0（ユーザーモード）で動き、OS のメモリには触れない。
// OS への依頼は SVC 命令（システムコール）だけが窓口。
//
// システムコール：番号は x8、引数は x0・x1
//   0 = 終了（x0 = 終了コード）
//   1 = 書き出し（x0 = 文字列、x1 = 長さ）

// SVC 命令を1回打つ小さな関数
static long svc(long num, long a, long b)
{
    register long x8 __asm__("x8") = num;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1)
                     : "memory");
    return x0;
}

void _start(void)
{
    static const char msg[] = "Hello from user mode (EL0)!\n";
    svc(1, (long)msg, (long)(sizeof(msg) - 1));   // 書き出し
    svc(0, 42, 0);                                // 終了コード 42 で終わる
    for (;;) {
    }
}
