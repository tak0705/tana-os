#pragma once

// ボード固有のシリアル番号を GPU ファームウェアから取得する。
// 取得できなければ 0 を返す。
unsigned long board_serial(void);

// HDMI フレームバッファを初期化し、起動アートの最初のフレームを描く。
// 戻り値：成功 1 / 失敗 0。
int display_init(const char *os_name, unsigned long seed);

// tick（100ミリ秒単位の経過）に応じたアニメーション画面を描く。
void display_frame(unsigned long tick);
