// heap.h ― メモリ管理（kmalloc / kfree）の宣言
//
// OS が「メモリを貸し借りする」ための土台。
// プログラムは必要な分だけメモリを借り（kmalloc）、
// 使い終わったら返す（kfree）。

// ヒープの初期化（起動時に1回だけ呼ぶ）
void heap_init(void);

// size バイトのメモリを確保する。失敗したら 0 を返す。
void *kmalloc(unsigned long size);

// kmalloc で確保したメモリを返却する
void kfree(void *p);

// ヒープの使用状況（バイト数）を返す
void heap_stats(unsigned long *total, unsigned long *used,
                unsigned long *free_bytes);

// 自己テスト：確保・書き込み・返却が正しく動くか調べる。OK なら 1。
int heap_memtest(void);
