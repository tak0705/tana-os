// pwm.h ― 音（PWM）の宣言

// PWM の準備（時計と GPIO の設定）。起動時に1回呼ぶ。
void pwm_init(void);

// 指定した高さ（Hz）の音を、指定ミリ秒だけ鳴らす。
void pwm_tone(unsigned int freq_hz, unsigned int ms);

// 種から作った3音の起動ジングルを鳴らす（個体ごとに違う並び）。
void pwm_jingle(unsigned long seed);
