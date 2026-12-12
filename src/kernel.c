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
static volatile int g_art_ready; // next9: 二次コア描画は本体ループ開始後

// 起動アートの種（シェルの seed コマンドでも使う）
static unsigned long g_seed;

// 起動回数（SD カードの BOOTCNT.TXT に保存される）
static unsigned long g_boot_count;

// 例外で落ちたときに boot.S の panic_entry から呼ばれる。
// 原因の手がかりをシリアルに出し、クラッシュ画面を描いて止まる。
void panic_c(unsigned long elr, unsigned long esr, unsigned long far)
{
    static int in_panic;
    // 表示初期化前でも例外が見えるように、まず画面を赤にする。
    // 再帰panic（panic中のuart_putsで再度例外）でも止まらないよう一度だけ。
    if (!in_panic) {
        in_panic = 1;
        display_checkpoint(0x00C00000);      // 赤: 例外発生
    }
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
        display_set_stage(6);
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
// next7: 待ちはレジスタだけで回す。旧版は volatile 変数（スタック）を
// 3000万回読み書きしており、MMU後の通常メモリは非キャッシュ属性のため
// 実機では1回ごとにDRAM往復になり、青のまま分単位で止まって見えた。
// レジスタループならメモリに触れず、約0.2秒で終わる。
static void ckpt_delay(void){
    unsigned long n = 3000000UL; // next18: 待ちは短く（止まって見える要因を消す）
    __asm__ volatile("1: subs %0, %0, #1; b.ne 1b" : "+r"(n));
}
void kernel_main(void)
{    unsigned long serial, seed;
    unsigned long last;

    // 段階チェックポイント（止まったら最後の色で段階が分かる）
    display_set_stage(1);
    display_checkpoint(0x0000C000);          // 緑: mailbox+FB確保 成功
    display_set_stage(2);
    uart_init();   // 受信割り込みの準備（最初の出力より前に）
    display_checkpoint(0x00C0C000);          // 黄: UART初期化 成功（送信前）
    uart_putc('X');                          // ロック無しの1文字送信テスト
    display_checkpoint(0x00FFFFFF);          // 白: uart_putc 成功（ロック前）
    uart_puts(OS_NAME " booting on AArch64...\n");
    display_checkpoint(0x0000C0C0);          // シアン: UART初期化+送信 成功

    // 仮想メモリを ON にする（この後は全部ページテーブル経由のアクセス）
    display_set_stage(3);
    mmu_init();
    uart_puts("mmu: ON\n");
    display_checkpoint(0x000000C0); ckpt_delay(); // 青: MMU有効化 成功
#ifdef MMU_TEST
    // テスト用：テーブルに無いアドレスを触って、例外になるか確かめる
    *(volatile unsigned long *)0x8000000000UL = 1;
    uart_puts("mmu: TEST FAILED (no fault!)\n");
#endif

    // このボードだけの番号を読む。これが起動アートの「種」になる。
    display_checkpoint(0x006600FF); ckpt_delay(); // 紫青: serial取得 直前
    display_set_stage(4);
    serial = board_serial();
    display_checkpoint(0x00FF00FF); ckpt_delay(); // 明マゼンタ: serial取得 完了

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


    display_checkpoint(0x00C000C0); ckpt_delay(); // マゼンタ: シリアル取得 成功
    display_set_stage(5);
    if (!display_init(OS_NAME, seed)) {
        uart_puts("HDMI framebuffer: FAILED\n");
        display_checkpoint(0x00C00000);      // 赤: FB確保失敗
        while (1) {
        }
    }
    uart_puts("HDMI framebuffer: OK\n");
    display_checkpoint_at(0x00FF8000, 8); // 橙 seg8（next18: 直後に遅延を入れない）
    display_marker(0x00FFFFFF, 0);        // 白マーカー: seg8塗りから戻った証拠
    display_fb_info();                    // 解像度とpitchを画面に文字で出す

    // next18: 温度mailbox+UARTログはこの窓から外した（温度は起動アート内でも取得済み）。
    // seg8〜timer_initの間にmailbox/UART/遅延を挟まない。
    display_marker(0x0000FF80, 1);         // 春緑マーカー: timer直前
    display_checkpoint_at(0x0000FF80, 8); // 春緑: timer直前
    // タイマ割り込み開始（100ミリ秒ごとにティックが進む）
    display_set_stage(7);
    timer_init();
    uart_puts("timer: OK\n");
    display_checkpoint_at(0x008000FF, 9); ckpt_delay(); // 紫 seg9

    // 起動ジングル（種から作る3音）。QEMU では鳴らない（実機のみ）。
    display_set_stage(8);
    pwm_init();
    pwm_jingle(g_seed);
    uart_puts("pwm: jingle played (real hardware only)\n");
    display_checkpoint_at(0x00FF0080, 10); ckpt_delay(); // ピンク seg10

    // 寝ているコア1〜3を起こす。
    // スピンテーブルは 0xD8 から8バイトずつ並んでいて、
    // 0xD8=コア0、0xE0=コア1、0xE8=コア2、0xF0=コア3 の行き先入れ。
    // next12: Core 0単独起動（チャッピーの見立てによる最優先切り分け）。
    // secondary core起動自体を無効化し、SMP競合・WFE待機・
    // 二次コアのスタック破壊をまとめて除外する。
    if (0) {
        *(volatile unsigned long *)0xE0 = (unsigned long)secondary_entry;
        *(volatile unsigned long *)0xE8 = (unsigned long)secondary_entry;
        *(volatile unsigned long *)0xF0 = (unsigned long)secondary_entry;
        __asm__ volatile("sev");
    }
    uart_puts("cores online: 0 (next12 core0 only)\n");

    // メモリ管理の初期化（kmalloc が使えるようになる）
    display_set_stage(9);
    heap_init();
    uart_puts("heap: OK\n");
    display_checkpoint_at(0x0080FF00, 11); ckpt_delay(); // 黄緑 seg11

    // スケジューラ：数えるだけのタスクを2つ作って切り替え開始。
    // 本体（この流れ）はタスク0「shell」として動き続ける。
    display_set_stage(10);
    sched_init();
    sched_create(task_counter_a, "counter-a");
    sched_create(task_counter_b, "counter-b");
    // next8: sched_start は SD段階の後（空色で止まる問題の切り分け）
    uart_puts("sched: OK\n");
    // next13: 空色を塗る前にIRQをマスクする。空色〜茶の間には
    // 命令がほぼ無く、停止は空色塗りの中か、その最中の割り込み。
    // マスクして進めば割り込み経路、止まれば塗り/戻り/スタック側。
    // next14: 大きな帯塗り(86k回FB書き込み)をやめ、小マーカーで段階表示。
    // 塗り量が原因ならこれで起動アートまで進む。
    display_marker(0x0000FF00, 0);         // 緑: sched_init完了
    display_marker(display_fb_probe() ? 0x0000FF00 : 0x00FF0000, 1); // FB検証 緑=正常/赤=異常
    __asm__ volatile("msr daifset, #2");
    display_marker(0x000080FF, 2);         // 空色: daifset後

    // next10: SD段階は一旦スキップして起動アート到達を証明する。
    // next9は空色（sched_init完了）の次で止まっており、SD初期化が
    // 最有力。SDは後でタイムアウト付きで戻す。
    display_marker(0x00804000, 3);         // 茶: SD段階 直前
    if (0 && sd_init()) {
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
                (void)bcstr; (void)len;
                // next5: FAT破損再発防止のため BOOTCNT 書き戻しは無効化
                uart_puts("boot count: ");
                uart_putdec(g_boot_count);
                uart_putc('\n');
            }
        } else {
            uart_puts("fat: FAILED\n");
        }
    } else {
        // next11: 窓の中のuart_puts（ロック+送信待ち）を外す
    }

    display_marker(0x00808080, 4);         // 灰: SD段階 完了
    // next10: プリエンプション開始前に起動アートを1枚描く。
    // 二次コア描画は競合切り分けのため次版まで待たせる。
    display_set_stage(11);
    display_frame(0);
    display_marker(0x00FFFFFF, 5);         // 白: アート描画から戻った
    g_art_ready = 1; // next11: next10で立て忘れていた。二次コア解放
    __asm__ volatile("sev");
    __asm__ volatile("msr daifclr, #2");   // next13: ここでIRQ再開
    display_set_stage(12);
    sched_start();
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
    while (!g_art_ready) { __asm__ volatile("wfe"); } // next11: 非キャッシュ変数のタイトループでバスを塞がない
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
