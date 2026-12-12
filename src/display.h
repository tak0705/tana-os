#pragma once

// ボード固有のシリアル番号を GPU ファームウェアから取得する。
// 取得できなければ 0 を返す。
unsigned long board_serial(void);

// CPU の温度をミリ°C（1000分の1°C）で返す。
// 読めたら *ok に 1、読めなければ 0 を入れる。
unsigned int board_temp_milli(int *ok);

// HDMI フレームバッファを初期化し、起動アートの最初のフレームを描く。
// 戻り値：成功 1 / 失敗 0。
int display_checkpoint(unsigned int color);
int display_checkpoint_at(unsigned int color, int seg);
void display_marker(unsigned int color, int slot);
void display_fb_info(void);
int display_fb_probe(void);
int display_init(const char *os_name, unsigned long seed);

// tick（100ミリ秒単位の経過）に応じたアニメーション画面を描く。
void display_frame(unsigned long tick);

// コア1〜3 用：画面右側の自分の段に、そのコアの顔を描く。
void display_mini_frame(int core, unsigned long tick);

// シェルで打ったコマンドを画面の隅に表示する（"> help" の形で渡す）。
void display_set_shell_line(const char *s);

// next21: 画面シェル。UARTへ出る文字をそのまま画面左上の
// コンソールにも流す（プロンプト・入力エコー・コマンド出力）。
// フレームバッファ確保前でもバッファに溜め、描画時に表示する。
void display_console_putc(char c);

// 例外で落ちたときに呼ばれるクラッシュ画面。
// フレームバッファの準備ができていなければ何もしない。
void display_panic(unsigned long elr, unsigned long esr, unsigned long far);
// next16: 現在の起動段階を記録する（panic画面に表示）
void display_set_stage(int stage);
