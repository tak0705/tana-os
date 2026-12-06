// ============================================================
// kernel.c ― tana-OS の本体（C言語）
//
// やること：
//   1. シリアル（UART）に起動メッセージを出す
//   2. ボード固有のシリアル番号を読み、「種」にする
//   3. HDMI に起動アートを出す
//   4. タイマ割り込みを始め、ティックが進むたびに
//      アートを描き直す（＝アニメーション）
// 本体ループは「ティック数が変わったか」を見張るだけ。
// 時間を数える仕事は割り込み側（timer.c）が裏でやっている。
// ============================================================

#include "display.h"
#include "timer.h"
#include "heap.h"
#include "mmu.h"
#include "sd.h"
#include "fat.h"
#include "uart.h"
#include "exec.h"
#include "sched.h"
#include "pwm.h"

// OS の名前。名前を変えたければ、この1行だけ変えればいい。
#define OS_NAME "tana-OS"

// boot.S にあるコア1〜3 の入口
extern void secondary_entry(void);

// 起動したコアの印（コア自身が 1 にする）
static volatile int core_online[4];

// 起動アートの種（シェルの seed コマンドでも使う）
static unsigned long g_seed;

// 起動回数（SD カードの BOOTCNT.TXT に保存される）
static unsigned long g_boot_count;

// 例外で落ちたときに boot.S の panic_entry から呼ばれる。
// 原因の手がかりをシリアルに出し、クラッシュ画面を描いて止まる。
void panic_c(unsigned long elr, unsigned long esr, unsigned long far)
{
    uart_puts("\nPANIC: exception\nELR: ");
    uart_puthex(elr);
    uart_puts("\nESR: ");
    uart_puthex(esr);
    uart_puts("\nFAR: ");
    uart_puthex(far);
    uart_putc('\n');

    display_panic(elr, esr, far);

    while (1) {
    }
}

// ---- 簡易シェル（シリアル入力） ----
// 打った文字を1行ためて、Enter でコマンドとして実行する。

// スケジューラの実演用タスク：ただ数を数え続けるだけ。
// 自分から CPU を手放すことは一切しないので、これが進むのは
// タイマ割り込みによる強制切り替え（プリエンプション）のおかげ。
static volatile unsigned long counter_a, counter_b;

static void task_counter_a(void)
{
    for (;;)
        counter_a++;
}

static void task_counter_b(void)
{
    for (;;)
        counter_b++;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

// a が prefix で始まっているか
static int str_starts(const char *a, const char *prefix)
{
    while (*prefix) {
        if (*a++ != *prefix++)
            return 0;
    }
    return 1;
}

// 1行分のコマンドを実行する
static void shell_exec(const char *line)
{
    // 打ったコマンドを HDMI 画面の隅にも出す（"> help" の形で）
    {
        char disp[48];
        int i;
        disp[0] = '>';
        disp[1] = ' ';
        for (i = 0; line[i] && i < 45; i++)
            disp[2 + i] = line[i];
        disp[2 + i] = '\0';
        display_set_shell_line(disp);
    }

    if (str_eq(line, "help")) {
        uart_puts("commands:\n");
        uart_puts("  help   - this list\n");
        uart_puts("  seed   - show the art seed\n");
        uart_puts("  temp   - show cpu temperature\n");
        uart_puts("  tick   - show tick count\n");
        uart_puts("  cores  - show online cores\n");
        uart_puts("  mem    - show heap usage\n");
        uart_puts("  memtest - test the allocator\n");
        uart_puts("  ls     - list files on the SD card\n");
        uart_puts("  cat X  - show file X from the SD card\n");
        uart_puts("  run X  - run ELF program X from the SD card\n");
        uart_puts("  tasks  - show scheduler state\n");
        uart_puts("  irq    - show uart interrupt count\n");
        uart_puts("  boots  - show the boot count (saved on the SD card)\n");
        uart_puts("  panic  - trigger the panic screen\n");
        uart_puts("  clear  - clear the terminal\n");
    } else if (str_eq(line, "seed")) {
        uart_puts("seed: ");
        uart_puthex(g_seed);
        uart_putc('\n');
    } else if (str_eq(line, "temp")) {
        int tok;
        unsigned int tmc = board_temp_milli(&tok);
        if (tok) {
            uart_puts("cpu temp: ");
            uart_putdec(tmc / 1000);
            uart_putc('.');
            uart_putc((char)('0' + (tmc % 1000) / 100));
            uart_puts(" C\n");
        } else {
            uart_puts("cpu temp: unknown\n");
        }
    } else if (str_eq(line, "tick")) {
        uart_puts("tick: ");
        uart_putdec(timer_ticks());
        uart_putc('\n');
    } else if (str_eq(line, "cores")) {
        uart_puts("cores online: 0");
        if (core_online[1])
            uart_puts(" 1");
        if (core_online[2])
            uart_puts(" 2");
        if (core_online[3])
            uart_puts(" 3");
        uart_putc('\n');
    } else if (str_eq(line, "mem")) {
        unsigned long total, used, freeb;
        heap_stats(&total, &used, &freeb);
        uart_puts("heap total: ");
        uart_putdec(total / 1024);
        uart_puts(" KB\nheap used:  ");
        uart_putdec(used / 1024);
        uart_puts(" KB\nheap free:  ");
        uart_putdec(freeb / 1024);
        uart_puts(" KB\n");
    } else if (str_eq(line, "memtest")) {
        uart_puts(heap_memtest() ? "memtest: OK\n" : "memtest: FAIL\n");
    } else if (str_eq(line, "ls")) {
        char nm[16];
        unsigned long sz;
        unsigned int cl;
        int i, any = 0;
        for (i = 0; fat_dir_entry(i, nm, &sz, &cl); i++) {
            uart_puts(nm);
            uart_puts("  ");
            uart_putdec(sz);
            uart_puts(" bytes\n");
            any = 1;
        }
        if (!any)
            uart_puts("(no files)\n");
    } else if (str_starts(line, "cat ")) {
        static unsigned char fbuf[8192];
        long n = fat_load(line + 4, fbuf, sizeof(fbuf) - 1);
        if (n < 0) {
            uart_puts("cat: cannot read ");
            uart_puts(line + 4);
            uart_putc('\n');
        } else {
            long i;
            fbuf[n] = 0;
            for (i = 0; i < n; i++)
                uart_putc((char)fbuf[i]);
            if (n == 0 || fbuf[n - 1] != '\n')
                uart_putc('\n');
        }
    } else if (str_eq(line, "tasks")) {
        int i;
        uart_puts("current task: ");
        uart_putdec((unsigned long)sched_current());
        uart_puts("\nswitches: ");
        uart_putdec(sched_switches());
        uart_putc('\n');
        for (i = 0; i < sched_task_count(); i++) {
            uart_puts("  task ");
            uart_putdec((unsigned long)i);
            uart_puts(": ");
            uart_puts(sched_task_name(i));
            uart_putc('\n');
        }
        uart_puts("counter-a: ");
        uart_putdec(counter_a);
        uart_puts("\ncounter-b: ");
        uart_putdec(counter_b);
        uart_putc('\n');
    } else if (str_eq(line, "irq")) {
        uart_puts("uart interrupts: ");
        uart_putdec(uart_irq_count());
        uart_putc('\n');
    } else if (str_eq(line, "boots")) {
        uart_puts("boot count: ");
        uart_putdec(g_boot_count);
        uart_putc('\n');
    } else if (str_starts(line, "run ")) {
        // SD から ELF を読み込んで、EL0 で実行する
        static unsigned char elfbuf[256 * 1024];
        long n = fat_load(line + 4, elfbuf, sizeof(elfbuf));
        if (n < 0) {
            uart_puts("run: cannot load ");
            uart_puts(line + 4);
            uart_putc('\n');
        } else {
            long rc = exec_run(elfbuf, (unsigned long)n);
            if (rc < 0)
                uart_puts("run: bad ELF file\n");
            else {
                uart_puts("[program exited: ");
                uart_putdec((unsigned long)rc);
                uart_puts("]\n");
            }
        }
    } else if (str_starts(line, "peek ")) {
        // デバッグ用：SD のブロックの先頭を16進数で出す
        static unsigned char pb[512];
        unsigned int lba = 0;
        const char *p = line + 5;
        while (*p >= '0' && *p <= '9')
            lba = lba * 10 + (unsigned int)(*p++ - '0');
        if (!sd_read_block(lba, pb)) {
            extern int sd_dbg_stage;
            extern unsigned int sd_dbg_int, sd_dbg_status;
            uart_puts("peek: read failed, stage ");
            uart_putdec((unsigned long)sd_dbg_stage);
            uart_puts(" int ");
            uart_puthex(sd_dbg_int);
            uart_puts(" status ");
            uart_puthex(sd_dbg_status);
            uart_putc('\n');
        } else {
            int i;
            for (i = 0; i < 64; i++) {
                if (i % 16 == 0 && i)
                    uart_putc('\n');
                uart_putc("0123456789ABCDEF"[pb[i] >> 4]);
                uart_putc("0123456789ABCDEF"[pb[i] & 15]);
                uart_putc(' ');
            }
            uart_puts("\nsig: ");
            uart_putc("0123456789ABCDEF"[pb[510] >> 4]);
            uart_putc("0123456789ABCDEF"[pb[510] & 15]);
            uart_putc(' ');
            uart_putc("0123456789ABCDEF"[pb[511] >> 4]);
            uart_putc("0123456789ABCDEF"[pb[511] & 15]);
            uart_putc('\n');
        }
    } else if (str_eq(line, "panic")) {
        uart_puts("ok, panicking on purpose...\n");
        __asm__ volatile("brk #0");
    } else if (str_eq(line, "clear")) {
        uart_puts("\033[2J\033[H");
    } else {
        uart_puts("unknown command: ");
        uart_puts(line);
        uart_puts("\n(try 'help')\n");
    }
}

static char line_buf[64];
static int line_len;
static int skip_lf;   // \r の直後の \n を読み飛ばすための印

// 受信した1文字をシェルに渡す（エコーと行編集もここ）
static void shell_feed(char c)
{
    if (skip_lf) {
        skip_lf = 0;
        if (c == '\n')
            return;
    }
    if (c == '\r' || c == '\n') {
        if (c == '\r')
            skip_lf = 1;
        uart_putc('\r');
        uart_putc('\n');
        line_buf[line_len] = '\0';
        if (line_len > 0)
            shell_exec(line_buf);
        line_len = 0;
        uart_puts("tana> ");
    } else if (c == 0x7F || c == '\b') {
        // バックスペース：1文字消す
        if (line_len > 0) {
            line_len--;
            uart_puts("\b \b");
        }
    } else if (c >= ' ' && c < 0x7F) {
        if (line_len < 63) {
            line_buf[line_len++] = c;
            uart_putc(c);   // エコー（打った文字をそのまま返す）
        }
    }
}

// boot.S から呼ばれる入口
void kernel_main(void)
{    unsigned long serial, seed;
    unsigned long last;

    uart_init();   // 受信割り込みの準備（最初の出力より前に）
    uart_puts(OS_NAME " booting on AArch64...\n");

    // 仮想メモリを ON にする（この後は全部ページテーブル経由のアクセス）
    mmu_init();
    uart_puts("mmu: ON\n");
#ifdef MMU_TEST
    // テスト用：テーブルに無いアドレスを触って、例外になるか確かめる
    *(volatile unsigned long *)0x8000000000UL = 1;
    uart_puts("mmu: TEST FAILED (no fault!)\n");
#endif

    // このボードだけの番号を読む。これが起動アートの「種」になる。
    serial = board_serial();
    uart_puts("board serial: ");
    uart_puthex(serial);
    uart_putc('\n');

    // 種の決め方：
    //   テスト時（make SEED=...）は指定された値を使う。
    //   通常はボードのシリアル番号そのまま。
    //   読めなかった場合（0）は、固定の予備の種を使う。
#ifdef FORCE_SEED
    seed = (unsigned long)FORCE_SEED;
#else
    seed = serial;
#endif
    if (seed == 0)
        seed = 0x74616E612D4F53ULL;   // "tana-OS" の文字コード
    g_seed = seed;

    uart_puts("art seed: ");
    uart_puthex(seed);
    uart_putc('\n');

    if (!display_init(OS_NAME, seed)) {
        uart_puts("HDMI framebuffer: FAILED\n");
        while (1) {
        }
    }
    uart_puts("HDMI framebuffer: OK\n");

    // CPU の温度をログに出す（顔の表情にも使っている値）
    {
        int tok;
        unsigned int tmc = board_temp_milli(&tok);
        if (tok) {
            uart_puts("cpu temp: ");
            uart_putdec(tmc / 1000);
            uart_putc('.');
            uart_putc((char)('0' + (tmc % 1000) / 100));
            uart_puts(" C\n");
        } else {
            uart_puts("cpu temp: unknown\n");
        }
    }

    // タイマ割り込み開始（100ミリ秒ごとにティックが進む）
    timer_init();
    uart_puts("timer: OK\n");

    // 起動ジングル（種から作る3音）。QEMU では鳴らない（実機のみ）。
    pwm_init();
    pwm_jingle(g_seed);
    uart_puts("pwm: jingle played (real hardware only)\n");

    // 寝ているコア1〜3を起こす。
    // スピンテーブルは 0xD8 から8バイトずつ並んでいて、
    // 0xD8=コア0、0xE0=コア1、0xE8=コア2、0xF0=コア3 の行き先入れ。
    *(volatile unsigned long *)0xE0 = (unsigned long)secondary_entry;
    *(volatile unsigned long *)0xE8 = (unsigned long)secondary_entry;
    *(volatile unsigned long *)0xF0 = (unsigned long)secondary_entry;
    __asm__ volatile("sev");
    {
        // 全員そろうか、2秒（20ティック）だけ待つ
        unsigned long start = timer_ticks();
        while (timer_ticks() - start < 20) {
            if (core_online[1] && core_online[2] && core_online[3])
                break;
        }
        uart_puts("cores online: 0");
        if (core_online[1])
            uart_puts(" 1");
        if (core_online[2])
            uart_puts(" 2");
        if (core_online[3])
            uart_puts(" 3");
        uart_putc('\n');
    }

    // メモリ管理の初期化（kmalloc が使えるようになる）
    heap_init();
    uart_puts("heap: OK\n");

    // スケジューラ：数えるだけのタスクを2つ作って切り替え開始。
    // 本体（この流れ）はタスク0「shell」として動き続ける。
    sched_init();
    sched_create(task_counter_a, "counter-a");
    sched_create(task_counter_b, "counter-b");
    sched_start();
    uart_puts("sched: OK\n");

    // SDカードとファイルシステムの初期化
    if (sd_init()) {
        uart_puts("sd: OK\n");
        if (fat_init()) {
            uart_puts("fat: OK\n");
            // 起動回数を読み、+1 して書き戻す。
            // 電源を切っても残る、この個体の最初の「記憶」。
            {
                static unsigned char bcbuf[32];
                static char bcstr[16];
                long n = fat_load("BOOTCNT.TXT", bcbuf, sizeof(bcbuf) - 1);
                unsigned long v = 0;
                int len = 0;
                if (n > 0) {
                    long i;
                    for (i = 0; i < n && bcbuf[i] >= '0' && bcbuf[i] <= '9'; i++)
                        v = v * 10 + (unsigned long)(bcbuf[i] - '0');
                }
                g_boot_count = v + 1;
                {
                    char rev[16];
                    int rn = 0;
                    unsigned long x = g_boot_count;
                    if (x == 0)
                        rev[rn++] = '0';
                    while (x > 0) {
                        rev[rn++] = (char)('0' + x % 10);
                        x /= 10;
                    }
                    while (rn > 0)
                        bcstr[len++] = rev[--rn];
                    bcstr[len++] = '\n';
                }
                fat_write_file("BOOTCNT.TXT",
                               (const unsigned char *)bcstr,
                               (unsigned long)len);
                uart_puts("boot count: ");
                uart_putdec(g_boot_count);
                uart_putc('\n');
            }
        } else {
            uart_puts("fat: FAILED\n");
        }
    } else {
        uart_puts("sd: FAILED\n");
    }

    // シェルのプロンプトを出して、入力待ちに入る
    uart_puts("tana> ");

    // 本体ループ：ティックが進んだら、その時刻のアートを描く
    last = timer_ticks();
    while (1) {
        unsigned long t;

        // シリアルに文字が来ていたらシェルに渡す
        while (uart_rx_ready())
            shell_feed(uart_rx_char());

        t = timer_ticks();
        if (t != last) {
            last = t;
            display_frame(t);
#ifdef PANIC_TEST
            // テスト用：3秒後にわざと例外を起こして
            // クラッシュ画面を確認する（make PANIC_TEST=1 のときだけ）
            if (t == 30)
                __asm__ volatile("brk #0");
#endif
        }
    }
}

// コア1〜3 の本体（boot.S の secondary_entry から呼ばれる）。
// 起きた印を付けて、自分の担当エリアの顔を描き続ける。
void secondary_main(unsigned long core)
{
    unsigned long last;

    core_online[core] = 1;
    display_mini_frame((int)core, 0);

    last = timer_ticks();
    while (1) {
        unsigned long t = timer_ticks();
        if (t != last) {
            last = t;
            display_mini_frame((int)core, t);
        }
    }
}
