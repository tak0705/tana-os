// pwm.c ― 音声（PWM）ドライバ
//
// Pi 3 のイヤホンジャックは、PWM（パルス幅変調）という回路で鳴る。
// 高速でオン・オフを繰り返す幅の比率で波形を作る仕組み。
// ここでは矩形波のビープ音を出す：周期の半分だけオンにすれば、
// その周期の音の高さになる。
//
// QEMU は PWM と時計マネージャを再現していないので、
// このドライバは QEMU では「鳴らない・確認できない」。
// 実機（イヤホンジャック）でのみ音が出る。待ち処理には全部
// タイムアウトを付け、QEMU でも固まらないようにしてある。

#define PWM_BASE 0x3F20C000UL
#define PREG(off) (*(volatile unsigned int *)(PWM_BASE + (off)))
#define PWM_CTL PREG(0x00)
#define PWM_STA PREG(0x04)
#define PWM_RNG1 PREG(0x10)
#define PWM_DAT1 PREG(0x14)

// 時計マネージャ（PWM 用の時計を作る回路）。書くときは合言葉が要る。
#define CM_PWMCTL (*(volatile unsigned int *)0x3F1010A0)
#define CM_PWMDIV (*(volatile unsigned int *)0x3F1010A4)
#define CM_PASSWD 0x5A000000U

// GPIO の機能選択（40番と45番がイヤホンジャック行きの PWM）
#define GPFSEL4 (*(volatile unsigned int *)0x3F200010)

// PWM の元時計：19.2MHz の発振器を 38 分周して約 505kHz
#define PWM_STEP_HZ (19200000U / 38U)

// カウンタ（CNTVCT）でマイクロ秒待ちする
static unsigned long read_cntvct(void)
{
unsigned long v;
__asm__ volatile("mrs %0, cntvct_el0": "=r"(v));
return v;
}

static unsigned long read_cntfrq(void)
{
unsigned long v;
__asm__ volatile("mrs %0, cntfrq_el0": "=r"(v));
return v;
}

static void wait_us(unsigned long us)
{
unsigned long freq = read_cntfrq();
unsigned long until = read_cntvct() + (freq / 1000000UL) * us;
while (read_cntvct() < until) {
}
}

void pwm_init(void)
{
int t;

// GPIO 40/45 を PWM 出力（ALT0）に切り替える
GPFSEL4 &= ~((7U << 0) | (7U << 15));
GPFSEL4 |= (4U << 0) | (4U << 15);

// 時計を止めてから分周比を設定し、発振器で再始動する
CM_PWMCTL = CM_PASSWD | (1U << 5); // KILL
t = 100000;
while ((CM_PWMCTL & (1U << 7)) && t > 0) // BUSY が下りるまで
t--;
CM_PWMDIV = CM_PASSWD | (38U << 12);
CM_PWMCTL = CM_PASSWD | 1U | (1U << 4); // SRC=発振器, ENAB

PWM_CTL = 0;
PWM_STA = 0xFF; // 状態フラグを消す
}

void pwm_tone(unsigned int freq_hz, unsigned int ms)
{
unsigned int period;

if (freq_hz == 0) { // 休符
wait_us((unsigned long)ms * 1000UL);
return;
}
period = PWM_STEP_HZ / freq_hz;
PWM_RNG1 = period;
PWM_DAT1 = period / 2; // 半分オン = 矩形波
PWM_CTL = (1U << 0) | (1U << 7); // PWEN1 + MSEN1
wait_us((unsigned long)ms * 1000UL);
PWM_CTL = 0;
}

void pwm_jingle(unsigned long seed)
{
// ドレミファソラ（C メジャーの階段）から、種で3音選ぶ
static const unsigned int scale[6] = {262, 294, 330, 392, 440, 523};
int i;
for (i = 0; i < 3; i++) {
unsigned int note = scale[(seed >> (i * 4)) % 6];
pwm_tone(note, i == 2? 300: 150);
pwm_tone(0, 30); // 音と音の間に少し隙間
}
}
