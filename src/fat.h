// fat.h ― FAT32 ファイルシステム（読み取り）の宣言

// SD の初期化のあとに呼ぶ。成功したら 1。
int fat_init(void);

// ルートディレクトリの idx 番目のファイルを取り出す。
// name_out には "HELLO.TXT" の形で入る（13バイト以上の箱を用意）。
// 見つからなければ 0。
int fat_dir_entry(int idx, char *name_out, unsigned long *size,
                  unsigned int *cluster);

// 名前（"HELLO.TXT" 形式）でファイルを探して buf に読む。
// 戻り値：読み込んだバイト数。失敗は -1。
long fat_load(const char *name, unsigned char *buf, unsigned long max);

// 名前でファイルを書く（なければ作り、あれば中身を差し替える）。
// 成功したら 1。
int fat_write_file(const char *name, const unsigned char *buf,
                   unsigned long len);
