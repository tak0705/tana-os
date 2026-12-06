// sd.h ― SDカード（EMMCコントローラ）の宣言

// カードを初期化する。成功したら 1。
int sd_init(void);

// 512バイトのブロックを1つ読む。成功したら 1。
int sd_read_block(unsigned int lba, unsigned char *buf);

// 512バイトのブロックを1つ書く。成功したら 1。
int sd_write_block(unsigned int lba, const unsigned char *buf);
