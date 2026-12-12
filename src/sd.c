// sd.c ― SDカードドライバ（BCM2835 の EMMC コントローラ）
//
// SDカードは「コマンドを送ると返事とデータが返る」機械。
// 流れ：コントローラをリセット → 低速で時計を出す → カードと挨拶
// （CMD0/CMD8/ACMD41…）→ 高速に切り替えて、ブロック読み書き。
// ブロックは 512 バイト単位。カード側は SDHC（ブロック番地）前提。

#include "display.h"
#define EMMC_BASE 0x3F300000UL

#define REG(off) (*(volatile unsigned int *)(EMMC_BASE + (off)))

#define EMMC_ARG2       REG(0x00)
#define EMMC_BLKSIZECNT REG(0x04)
#define EMMC_ARG1       REG(0x08)
#define EMMC_CMDTM      REG(0x0C)
#define EMMC_RESP0      REG(0x10)
#define EMMC_RESP1      REG(0x14)
#define EMMC_RESP2      REG(0x18)
#define EMMC_RESP3      REG(0x1C)
#define EMMC_DATA       REG(0x20)
#define EMMC_STATUS     REG(0x24)
#define EMMC_CONTROL0   REG(0x28)
#define EMMC_CONTROL1   REG(0x2C)
#define EMMC_INTERRUPT  REG(0x30)
#define EMMC_IRPT_MASK  REG(0x34)
#define EMMC_IRPT_EN    REG(0x38)
#define EMMC_CONTROL2   REG(0x3C)

// STATUS のビット
#define SR_CMD_INHIBIT  (1U << 0)
#define SR_DAT_INHIBIT  (1U << 1)

// CONTROL1 のビット
#define C1_CLK_INTLEN   (1U << 0)
#define C1_CLK_STABLE   (1U << 1)
#define C1_CLK_EN       (1U << 2)
#define C1_SRST_HC      (1U << 24)
#define C1_SRST_CMD     (1U << 25)
#define C1_SRST_DATA    (1U << 26)

// INTERRUPT のビット（書くと消える）
#define INT_CMD_DONE    (1U << 0)
#define INT_DATA_DONE   (1U << 1)
#define INT_WRITE_RDY   (1U << 4)
#define INT_READ_RDY    (1U << 5)
#define INT_ERR         (1U << 15)
#define INT_ALL         0xFFFFFFFFU

// コマンドの組み立て：番号・応答の種類・チェック・データ有無
// ※CMDTM の下位ビットには「転送の向き」も入っている：
//   bit4 = 1 で「読み取り」。これを忘れると読み取りコマンドが
//   書き込み扱いになり、コントローラがデータ待ちで固まる。
#define TM_DIR_READ (1U << 4)
#define RESP_NONE  0
#define RESP_LONG  1
#define RESP_SHORT 2
#define RESP_SHORT_BUSY 3
#define CMD(idx, resp, data) \
    (((unsigned int)(idx) << 24) | ((unsigned int)(resp) << 16) | \
     (1U << 19) | (1U << 20) | ((data) ? (1U << 21) : 0))
#define CMD_NOCRC(idx, resp) \
    (((unsigned int)(idx) << 24) | ((unsigned int)(resp) << 16))

static unsigned int sd_rca;      // カードの住所（CMD3 で決まる）
static int sd_ready;
static int sd_block_addr;   // 1 = ブロック番地（SDHC）、0 = バイト番地（SDSC）

// デバッグ用：読み取りがどの段階で失敗したかと、その時のレジスタ
int sd_dbg_stage;
unsigned int sd_dbg_int, sd_dbg_status;

// 少し待つ（大雑把な空回し）
static void wait_cycles(int n)
{
    // next9: volatileメモリ往復をやめレジスタで回す
    unsigned long v = (unsigned long)n;
    __asm__ volatile("1: subs %0, %0, #1; b.ne 1b" : "+r"(v));
}

// コマンドが送れる状態になるまで待つ
static int wait_not_inhibited(void)
{
    int t = 1000000;
    while ((EMMC_STATUS & (SR_CMD_INHIBIT | SR_DAT_INHIBIT)) && t > 0)
        t--;
    return t > 0;
}

// コマンドを1つ送る。返事は *resp に入る（要らないときは 0 でいい）。
static int sd_cmd(unsigned int cmd, unsigned int arg, unsigned int *resp)
{
    int t;

    if (!wait_not_inhibited())
        return 0;
    EMMC_INTERRUPT = INT_ALL;   // 前の結果を消す
    EMMC_ARG1 = arg;
    EMMC_CMDTM = cmd;

    t = 1000000;
    while (!(EMMC_INTERRUPT & (INT_CMD_DONE | INT_ERR)) && t > 0)
        t--;
    if (t == 0 || (EMMC_INTERRUPT & INT_ERR))
        return 0;
    if (resp)
        *resp = EMMC_RESP0;
    return 1;
}

// 時計の速さを変える（EMMC の元時計は 250MHz）
static int sd_set_clock(unsigned int freq)
{
    unsigned int div, t;

    if (!wait_not_inhibited())
        return 0;

    EMMC_CONTROL1 &= ~C1_CLK_EN;
    wait_cycles(1000);

    // 分周比： SDCLK = 250MHz / (2 × div)
    div = 250000000U / (2U * freq);
    if (div < 1)
        div = 1;
    if (div > 0x3FF)
        div = 0x3FF;
    EMMC_CONTROL1 &= ~((0xFFU << 8) | (0x3U << 6));
    EMMC_CONTROL1 |= ((div & 0xFF) << 8) | (((div >> 8) & 0x3) << 6);
    EMMC_CONTROL1 |= C1_CLK_INTLEN;

    t = 1000000;
    while (!(EMMC_CONTROL1 & C1_CLK_STABLE) && t > 0)
        t--;
    if (t == 0)
        return 0;
    EMMC_CONTROL1 |= C1_CLK_EN;
    wait_cycles(1000);
    return 1;
}

int sd_init(void)
{
    unsigned int resp;
    int t;

    sd_ready = 0;

    // コントローラを丸ごとリセット
    EMMC_CONTROL1 |= C1_SRST_HC;
    t = 1000000;
    while ((EMMC_CONTROL1 & C1_SRST_HC) && t > 0)
        t--;
    if (t == 0)
        return 0;
    EMMC_CONTROL1 &= ~((0xFFU << 8) | (0x3U << 6) | C1_CLK_EN);
    EMMC_CONTROL2 = 0;

    // 割り込みは使わず、状態レジスタで結果を見る（ポーリング方式）
    EMMC_IRPT_EN = 0;
    EMMC_IRPT_MASK = INT_ALL;
    EMMC_INTERRUPT = INT_ALL;

    // まずは遅い時計（400kHz）で挨拶する
    if (!sd_set_clock(400000))
        return 0;

    display_checkpoint_at(0x00FFFF00, 15); // 黄 seg15: SD clock OK
    // CMD0：カードを初期状態へ
    if (!sd_cmd(CMD(0, RESP_NONE, 0), 0, 0))
        return 0;

    // CMD8：電圧と世代の確認（返事のパターンがそのまま返るはず）
    if (!sd_cmd(CMD(8, RESP_SHORT, 0), 0x1AA, &resp))
        return 0;
    if ((resp & 0xFFF) != 0x1AA)
        return 0;

    // ACMD41：カードの電源が安定するまで繰り返し聞く
    // （ACMD は CMD55 の直後に送る決まり）
    // 返事の bit30（CCS）が番地の方式を教えてくれる：
    //   1 = ブロック番地（SDHC）、0 = バイト番地（SDSC）
    t = 20000; // next9: 上限を有限に（旧200000×待ちで長時間化）
    for (;;) {
        unsigned int ocr;
        if (!sd_cmd(CMD(55, RESP_SHORT, 0), 0, 0))
            return 0;
        if (!sd_cmd(CMD_NOCRC(41, RESP_SHORT), 0x40FF8000, &ocr))
            return 0;
        if (ocr & 0x80000000U) {
            sd_block_addr = (ocr & 0x40000000U) != 0;
            break;   // 準備完了
        }
        if (--t == 0)
            return 0;
        wait_cycles(10000);
    }

    // CMD2：製造情報（中身は使わない）、CMD3：住所をもらう
    if (!sd_cmd(CMD(2, RESP_LONG, 0), 0, 0))
        return 0;
    if (!sd_cmd(CMD(3, RESP_SHORT, 0), 0, &resp))
        return 0;
    sd_rca = resp & 0xFFFF0000U;

    // CMD7：このカードを選んで動作状態へ
    if (!sd_cmd(CMD(7, RESP_SHORT_BUSY, 0), sd_rca, 0))
        return 0;

    // 時計を本番の速さ（25MHz）に上げる
    if (!sd_set_clock(25000000))
        return 0;

    // CMD16：ブロック長を 512 に（SDHC では固定だが念のため）
    if (!sd_cmd(CMD(16, RESP_SHORT, 0), 512, 0))
        return 0;

    sd_ready = 1;
    return 1;
}

int sd_read_block(unsigned int lba, unsigned char *buf)
{
    unsigned int *words = (unsigned int *)buf;
    int i, t;

    if (!sd_ready)
        return 0;
    if (!wait_not_inhibited()) {
        sd_dbg_stage = 1;
        return 0;
    }

    EMMC_BLKSIZECNT = (1U << 16) | 512U;
    if (!sd_cmd(CMD(17, RESP_SHORT, 1) | TM_DIR_READ,
                sd_block_addr ? lba : lba * 512U, 0)) {
        sd_dbg_stage = 2;
        sd_dbg_int = EMMC_INTERRUPT;
        sd_dbg_status = EMMC_STATUS;
        return 0;
    }

    // データの用意ができるまで待って、FIFO から 128 ワード読む
    t = 1000000;
    while (!(EMMC_INTERRUPT & (INT_READ_RDY | INT_ERR)) && t > 0)
        t--;
    if (t == 0 || (EMMC_INTERRUPT & INT_ERR)) {
        sd_dbg_stage = 3;
        sd_dbg_int = EMMC_INTERRUPT;
        sd_dbg_status = EMMC_STATUS;
        return 0;
    }
    for (i = 0; i < 128; i++)
        words[i] = EMMC_DATA;

    t = 1000000;
    while (!(EMMC_INTERRUPT & (INT_DATA_DONE | INT_ERR)) && t > 0)
        t--;
    if (t == 0 || (EMMC_INTERRUPT & INT_ERR)) {
        sd_dbg_stage = 4;
        sd_dbg_int = EMMC_INTERRUPT;
        sd_dbg_status = EMMC_STATUS;
        return 0;
    }
    return 1;
}

int sd_write_block(unsigned int lba, const unsigned char *buf)
{
    // next5: FAT破損の再発防止。実機検証中はSD書き込みを全面無効化。
    (void)lba; (void)buf;
    return 0;
#if 0
    const unsigned int *words = (const unsigned int *)buf;
    int i, t;

    if (!sd_ready)
        return 0;
    if (!wait_not_inhibited())
        return 0;

    EMMC_BLKSIZECNT = (1U << 16) | 512U;
    if (!sd_cmd(CMD(24, RESP_SHORT, 1),
                sd_block_addr ? lba : lba * 512U, 0))
        return 0;

    // 書き込みの受け付けを待って、FIFO へ 128 ワード流し込む
    t = 1000000;
    while (!(EMMC_INTERRUPT & (INT_WRITE_RDY | INT_ERR)) && t > 0)
        t--;
    if (t == 0 || (EMMC_INTERRUPT & INT_ERR))
        return 0;
    for (i = 0; i < 128; i++)
        EMMC_DATA = words[i];

    t = 1000000;
    while (!(EMMC_INTERRUPT & (INT_DATA_DONE | INT_ERR)) && t > 0)
        t--;
    return t > 0 && !(EMMC_INTERRUPT & INT_ERR);
}
#endif
}
