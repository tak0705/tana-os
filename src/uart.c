// uart.c ― シリアル（UART0）の実装
// このアドレスに文字を書くと、1文字ずつ外へ送信される。

#include "uart.h"
#include "sync.h"
#include "display.h"   // next21: 画面シェルにも同じ文字を流す

#define UART0_DR ((volatile unsigned int *)0x3F201000)
#define UART0_FR ((volatile unsigned int *)0x3F201018)
#define UART0_IFLS ((volatile unsigned int *)0x3F201034)
#define UART0_IMSC ((volatile unsigned int *)0x3F201038)
#define UART0_LCRH ((volatile unsigned int *)0x3F20102C)
#define UART0_CR ((volatile unsigned int *)0x3F201030)

// 割り込み係（ARMCTRL）。UART0 は GPU 割り込みの 57 番 = 係その2 の 25 ビット。
#define IRQ_PENDING_2 ((volatile unsigned int *)0x3F00B208)
#define IRQ_ENABLE_2 ((volatile unsigned int *)0x3F00B214)
#define UART_IRQ_BIT (1U << 25)

// 出力の交通整理（複数コア・タスクから同時に書いて文字が混ざらないように）
static spinlock_t uart_lock;

// 1文字送る
void uart_putc(char c)
{
    // 送信FIFO待ちは有限回数で打ち切る（実機でUART未初期化だと
    // ここで永久に止まり、画面が虹色のままになるため）
    // next17: TX FIFOが排出されない実機では、1文字ごとに100万回の
    // MMIO読みで止まって見える。一度タイムアウトしたら以後は待たない。
    static int tx_dead;
    unsigned int n = 20000;
    // next21: UART送信が死んでいても画面シェルには出す
    display_console_putc(c);
    if (tx_dead)
        return;
    while ((*UART0_FR & (1 << 5)) && n > 0)
        n--;
    if (n == 0) {
        tx_dead = 1;
        return;
    }
    *UART0_DR = (unsigned int)c;
}

// 文字列を送る（1行が途中で他と混ざらないよう、ロックしてから書く）
void uart_puts(const char *s)
{
    spin_lock(&uart_lock);
    while (*s) {
        if (*s == '\n')
            uart_putc('\r');
        uart_putc(*s++);
    }
    spin_unlock(&uart_lock);
}

// --- 受信は割り込み方式 ---
// 文字が届くと割り込みが来て、uart_irq_handler が FIFO から
// リングバッファ（環状の置き場）へ移す。本体はバッファを見るだけ。
// 以前の「見張りっぱなし（ポーリング）」と違い、届いた瞬間に動ける。

#define RX_RING_SIZE 256
static volatile unsigned char rx_ring[RX_RING_SIZE];
static volatile unsigned int rx_head;   // 割り込み側が書く位置
static volatile unsigned int rx_tail;   // 本体側が読む位置
static volatile unsigned long irq_count;

// ハードウェアの FIFO にデータが来ているか（割り込み処理専用）
static int hw_rx_ready(void)
{
    return (*UART0_FR & (1 << 4)) == 0;
}

#define GPFSEL1 ((volatile unsigned int *)0x3F200004)
#define GPPUD ((volatile unsigned int *)0x3F200094)
#define GPPUDCLK0 ((volatile unsigned int *)0x3F200098)
#define UART0_IBRD ((volatile unsigned int *)0x3F201024)
#define UART0_FBRD ((volatile unsigned int *)0x3F201028)
#define UART0_ICR ((volatile unsigned int *)0x3F201044)

static void uart_delay(unsigned int n)
{
    while (n-- > 0)
        __asm__ volatile("nop");
}

void uart_init(void)
{
    // PL011 を最初から初期化する（ファームウェア任せにしない）。
    // GPIO14/15 を ALT0（UART0）にし、プルアップ/ダウンを解除。
    *UART0_CR = 0;
    {
        unsigned int v = *GPFSEL1;
        v &= ~((7U << 12) | (7U << 15));
        v |= (4U << 12) | (4U << 15);   // ALT0
        *GPFSEL1 = v;
    }
    *GPPUD = 0;
    uart_delay(150);
    *GPPUDCLK0 = (1U << 14) | (1U << 15);
    uart_delay(150);
    *GPPUDCLK0 = 0;
    *UART0_ICR = 0x7FF;
    // ボーレート 115200（UARTクロック 3MHz 前提、enable_uart=1）
    *UART0_IBRD = 1;
    *UART0_FBRD = 40;
    // 8bit・パリティなし・ストップ1・FIFO有効
    *UART0_LCRH = (1U << 4) | (3U << 5);
    // 受信 FIFO の割り込みタイミングを一番敏感に（少し溜まったら知らせる）
    *UART0_IFLS &= ~(7U << 3);
    // FIFO を有効化（LCRH の FEN ビット）
    *UART0_LCRH |= (1U << 4);
    // 割り込みの許可：受信（bit4）と受信タイムアウト（bit6）
    *UART0_IMSC = (1U << 4) | (1U << 6);
    // 溜まっていた文字は捨てて、割り込み係に UART を登録する
    {
        unsigned int drain = 1024;
        while (hw_rx_ready() && drain-- > 0)
            (void)*UART0_DR;
    }
    *IRQ_ENABLE_2 = UART_IRQ_BIT;
    // UARTEN + TXE + RXE（TXE が無いと送信FIFOが満杯で止まる）
    *UART0_CR = (1U << 0) | (1U << 8) | (1U << 9);
    rx_head = rx_tail = 0;
    irq_count = 0;
}

// 割り込み係：FIFO が空になるまでリングバッファへ移す
void uart_irq_handler(void)
{
    if (!(*IRQ_PENDING_2 & UART_IRQ_BIT))
        return;   // UART からの割り込みではない
    irq_count++;
    // next13: 受信タイムアウト割り込みはDR読みだけでは消えない。
    // ICRで明示的に消さないとIRQが再発火し続け、CPUが割り込みの
    // 出入りだけで固まる（実機で空色停止の有力候補）。
    *UART0_ICR = 0x7FF;
    while (hw_rx_ready()) {
        unsigned int next = (rx_head + 1) % RX_RING_SIZE;
        char c = (char)(*UART0_DR & 0xFF);
        if (next != rx_tail) {   // 満杯なら諦める（上書きはしない）
            rx_ring[rx_head] = (unsigned char)c;
            rx_head = next;
        }
    }
}

unsigned long uart_irq_count(void)
{
    return irq_count;
}

// リングバッファにデータが来ているか
int uart_rx_ready(void)
{
    return rx_head != rx_tail;
}

// リングバッファから1文字取り出す（uart_rx_ready が真のときだけ呼ぶ）
char uart_rx_char(void)
{
    char c = (char)rx_ring[rx_tail];
    rx_tail = (rx_tail + 1) % RX_RING_SIZE;
    return c;
}

// 64ビットの数を16進数で送る（ログ用）
void uart_puthex(unsigned long v)
{
    const char hexd[] = "0123456789ABCDEF";
    int i;
    uart_puts("0x");
    for (i = 15; i >= 0; i--)
        uart_putc(hexd[(v >> (i * 4)) & 0xF]);
}

// 数を10進数で送る（ログ用）
void uart_putdec(unsigned long v)
{
    char buf[20];
    int n = 0;
    if (v == 0) {
        uart_putc('0');
        return;
    }
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0)
        uart_putc(buf[--n]);
}
