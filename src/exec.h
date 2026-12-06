// exec.h ― ELFローダとユーザープログラム実行の宣言

// ELF ファイル（メモリ上のバイト列）をユーザー領域に読み込んで、
// EL0（ユーザーモード）で実行する。戻り値：プログラムの終了コード。
// 形式がおかしければ -1。
long exec_run(const unsigned char *img, unsigned long size);
