// uart.h ― シリアル（UART0）の宣言
// カーネルのどこからでも文字の送受信ができるよう、
// UART の部品はこのファイルに集めた。

void uart_putc(char c);
void uart_puts(const char *s);
void uart_puthex(unsigned long v);
void uart_putdec(unsigned long v);
int uart_rx_ready(void);
char uart_rx_char(void);

// 起動時に1回：受信割り込みの準備をする
void uart_init(void);
// 割り込みが来たときに呼ばれる受信係（FIFO → リングバッファ）
void uart_irq_handler(void);
// UART の割り込みが何回来たか（動作確認用）
unsigned long uart_irq_count(void);
