// fat.c ― FAT32 ファイルシステム（読み取り）
//
// 構造：カードの先頭に MBR（パーティション表）、その先に
// パーティションの BPB（設計図）、FAT（クラスタのつながり表）、
// データ領域（実物）が並ぶ。ファイルは「クラスタ」という塊の
// 連なりで、FAT をたどって順番に読む。
// 名前は昔ながらの 8.3 形式（名前8文字＋拡張子3文字）で扱う。

#include "fat.h"
#include "sd.h"

static unsigned char sector[512] __attribute__((aligned(4)));

static unsigned int part_lba;     // パーティションの開始ブロック
static unsigned int fat_lba;      // FAT の開始ブロック
static unsigned int data_lba;     // データ領域の開始ブロック
static unsigned int spc;          // 1クラスタのブロック数
static unsigned int root_cluster; // ルートディレクトリの先頭クラスタ
static unsigned int nfats;        // FAT の個数（書き込みは全部に反映する）
static unsigned int fat_sectors;  // FAT 1個の大きさ（セクタ数）
static int fat_ready;
static int guard;

static unsigned short rd16(const unsigned char *p)
{
    return (unsigned short)(p[0] | (p[1] << 8));
}

static unsigned int rd32(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

// クラスタ番号 → 開始ブロック番号
static unsigned int cluster_lba(unsigned int cluster)
{
    return data_lba + (cluster - 2) * spc;
}

// FAT を見て、次のクラスタを返す（0x0FFFFFF8 以上なら終わり）
static unsigned int fat_next(unsigned int cluster)
{
    unsigned int off = cluster * 4;
    if (!sd_read_block(fat_lba + off / 512, sector))
        return 0x0FFFFFFF;
    return rd32(sector + (off % 512)) & 0x0FFFFFFF;
}

int fat_init(void)
{
    unsigned char *b = sector;
    unsigned int fatsz;

    fat_ready = 0; guard = 0;

    // MBR：先頭ブロック。パーティション1の開始位置を読む。
    if (!sd_read_block(0, b))
        return 0;
    if (b[510] != 0x55 || b[511] != 0xAA)
        return 0;
    if (b[0x1C2] == 0x0B || b[0x1C2] == 0x0C || b[0x1C2] == 0x06)
        part_lba = rd32(b + 0x1C6);
    else
        part_lba = 0;   // パーティションなし（スーパーフロッピー形式）

    // BPB：パーティション先頭の設計図
    if (!sd_read_block(part_lba, b))
        return 0;
    if (rd16(b + 11) != 512)
        return 0;   // この実装は 512 バイト/セクタ専用
    spc = b[13];
    fat_lba = part_lba + rd16(b + 14);
    fatsz = rd32(b + 36);
    nfats = b[16];
    fat_sectors = fatsz;
    data_lba = fat_lba + (unsigned int)b[16] * fatsz;
    root_cluster = rd32(b + 44);
    if (spc == 0 || root_cluster < 2)
        return 0;

    fat_ready = 1;
    return 1;
}

// ディレクトリエントリ（32バイト）から表示名を作る："HELLO   TXT" → "HELLO.TXT"
static void entry_name(const unsigned char *e, char *out)
{
    int i, n = 0;
    for (i = 0; i < 8 && e[i] != ' '; i++)
        out[n++] = (char)e[i];
    if (e[8] != ' ') {
        out[n++] = '.';
        for (i = 8; i < 11 && e[i] != ' '; i++)
            out[n++] = (char)e[i];
    }
    out[n] = '\0';
}

int fat_dir_entry(int idx, char *name_out, unsigned long *size,
                  unsigned int *cluster)
{
    unsigned int cl;
    int count = 0;

    if (!fat_ready)
        return 0;

    // ルートディレクトリのクラスタを順にたどる
    for (cl = root_cluster; cl >= 2 && cl < 0x0FFFFFF8; cl = fat_next(cl)) { if (++guard > 4096) return 0;
        unsigned int s, j;
        for (s = 0; s < spc; s++) {
            if (!sd_read_block(cluster_lba(cl) + s, sector))
                return 0;
            for (j = 0; j < 512; j += 32) {
                const unsigned char *e = sector + j;
                if (e[0] == 0x00)
                    return 0;            // ここから先は空き
                if (e[0] == 0xE5)
                    continue;            // 削除済み
                if ((e[11] & 0x0F) == 0x0F)
                    continue;            // 長い名前の部品
                if (e[11] & 0x18)
                    continue;            // フォルダとボリュームラベルは飛ばす
                if (count == idx) {
                    entry_name(e, name_out);
                    *size = rd32(e + 28);
                    *cluster = ((unsigned int)rd16(e + 20) << 16) |
                               rd16(e + 26);
                    return 1;
                }
                count++;
            }
        }
    }
    return 0;
}

// 表示名 "HELLO.TXT" を 8.3 形式（11文字、空白埋め、大文字）に直す
static void to_83(const char *name, char out[11])
{
    int i = 0, n = 0;
    for (n = 0; n < 11; n++)
        out[n] = ' ';
    n = 0;
    while (name[i] && name[i] != '.' && n < 8) {
        char c = name[i++];
        out[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    if (name[i] == '.') {
        i++;
        n = 8;
        while (name[i] && n < 11) {
            char c = name[i++];
            out[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
        }
    }
}

long fat_load(const char *name, unsigned char *buf, unsigned long max)
{
    char want[11];
    unsigned int cl;
    unsigned int file_cluster = 0;
    unsigned long size = 0, done = 0;
    int found = 0;

    if (!fat_ready)
        return -1;
    to_83(name, want);

    // ルートから名前で探す
    guard = 0; for (cl = root_cluster; cl >= 2 && cl < 0x0FFFFFF8 && !found; cl = fat_next(cl)) { if (++guard > 4096) return -1;
        unsigned int s, j;
        for (s = 0; s < spc && !found; s++) {
            if (!sd_read_block(cluster_lba(cl) + s, sector))
                return -1;
            for (j = 0; j < 512; j += 32) {
                const unsigned char *e = sector + j;
                int k, same = 1;
                if (e[0] == 0x00)
                    return -1;
                if (e[0] == 0xE5 || (e[11] & 0x0F) == 0x0F ||
                    (e[11] & 0x18))
                    continue;
                for (k = 0; k < 11; k++)
                    if (e[k] != (unsigned char)want[k])
                        same = 0;
                if (same) {
                    size = rd32(e + 28);
                    file_cluster = ((unsigned int)rd16(e + 20) << 16) |
                                   rd16(e + 26);
                    found = 1;
                    break;
                }
            }
        }
    }
    if (!found || size > max)
        return -1;

    // クラスタをたどりながら中身を読む
    cl = file_cluster;
    while (done < size && cl >= 2 && cl < 0x0FFFFFF8) {
        unsigned int s;
        for (s = 0; s < spc && done < size; s++) {
            unsigned long chunk, k;
            if (!sd_read_block(cluster_lba(cl) + s, sector))
                return -1;
            chunk = size - done;
            if (chunk > 512)
                chunk = 512;
            for (k = 0; k < chunk; k++)
                buf[done + k] = sector[k];
            done += chunk;
        }
        cl = fat_next(cl);
    }
    return (long)done;
}

// ============================================================
// ここから書き込み側
// ============================================================

static void wr16(unsigned char *p, unsigned short v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)(v >> 8);
}

static void wr32(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

// FAT の1項目を書き換えて、全部の FAT に書き戻す
static int fat_set(unsigned int cluster, unsigned int value)
{
    unsigned int off = cluster * 4;
    unsigned int k;
    if (!sd_read_block(fat_lba + off / 512, sector))
        return 0;
    wr32(sector + (off % 512), value & 0x0FFFFFFF);
    for (k = 0; k < nfats; k++) {
        if (!sd_write_block(fat_lba + k * fat_sectors + off / 512, sector))
            return 0;
    }
    return 1;
}

// 空いているクラスタを1つ探して、終端印を付けて返す（0 = 満杯）
static unsigned int fat_alloc(void)
{
    unsigned int total = fat_sectors * 512 / 4;
    unsigned int cl;
    for (cl = 2; cl < total; cl++) {
        if (fat_next(cl) == 0) {
            if (!fat_set(cl, 0x0FFFFFFF))
                return 0;
            return cl;
        }
    }
    return 0;
}

// クラスタの連なりを全部「空き」に戻す
static void fat_free_chain(unsigned int cl)
{
    while (cl >= 2 && cl < 0x0FFFFFF8) {
        unsigned int next = fat_next(cl);
        fat_set(cl, 0);
        cl = next;
    }
}

// ルートディレクトリから名前で探す。
// 見つかれば、そのエントリのあるセクタ番号とセクタ内オフセットを返す。
static int find_entry(const char want[11], unsigned int *sec_out,
                      unsigned int *off_out, unsigned int *cluster_out)
{
    unsigned int cl;
    for (cl = root_cluster; cl >= 2 && cl < 0x0FFFFFF8; cl = fat_next(cl)) { if (++guard > 4096) return 0;
        unsigned int s, j;
        for (s = 0; s < spc; s++) {
            unsigned int lba = cluster_lba(cl) + s;
            if (!sd_read_block(lba, sector))
                return 0;
            for (j = 0; j < 512; j += 32) {
                const unsigned char *e = sector + j;
                int k, same = 1;
                if (e[0] == 0x00)
                    return 0;
                if (e[0] == 0xE5 || (e[11] & 0x0F) == 0x0F ||
                    (e[11] & 0x18))
                    continue;
                for (k = 0; k < 11; k++)
                    if (e[k] != (unsigned char)want[k])
                        same = 0;
                if (same) {
                    *sec_out = lba;
                    *off_out = j;
                    *cluster_out = ((unsigned int)rd16(e + 20) << 16) |
                                   rd16(e + 26);
                    return 1;
                }
            }
        }
    }
    return 0;
}

// 空いているエントリ置き場を探す（先頭が 0x00 か 0xE5 の場所）
static int find_free_slot(unsigned int *sec_out, unsigned int *off_out)
{
    unsigned int cl;
    for (cl = root_cluster; cl >= 2 && cl < 0x0FFFFFF8; cl = fat_next(cl)) { if (++guard > 4096) return 0;
        unsigned int s, j;
        for (s = 0; s < spc; s++) {
            unsigned int lba = cluster_lba(cl) + s;
            if (!sd_read_block(lba, sector))
                return 0;
            for (j = 0; j < 512; j += 32) {
                if (sector[j] == 0x00 || sector[j] == 0xE5) {
                    *sec_out = lba;
                    *off_out = j;
                    return 1;
                }
            }
        }
    }
    return 0;
}

int fat_write_file(const char *name, const unsigned char *buf,
                   unsigned long len)
{
    static unsigned char wbuf[512];
    char want[11];
    unsigned int dir_sec, dir_off, old_cluster = 0;
    unsigned int first_cluster = 0, prev = 0;
    unsigned long need, i;
    int exists;

    if (!fat_ready)
        return 0;
    to_83(name, want);

    exists = find_entry(want, &dir_sec, &dir_off, &old_cluster);
    if (!exists && !find_free_slot(&dir_sec, &dir_off))
        return 0;

    // 新しい中身ぶんのクラスタを確保して、鎖につなぐ
    need = (len + 512UL * spc - 1) / (512UL * spc);
    for (i = 0; i < need; i++) {
        unsigned int cl = fat_alloc();
        if (!cl) {
            fat_free_chain(first_cluster);
            return 0;
        }
        if (prev)
            fat_set(prev, cl);
        else
            first_cluster = cl;
        prev = cl;
    }

    // データを書き込む（最後のクラスタの余りはゼロで埋める）
    {
        unsigned int cl = first_cluster;
        unsigned long done = 0;
        while (cl >= 2 && cl < 0x0FFFFFF8) {
            unsigned int s;
            for (s = 0; s < spc; s++) {
                unsigned long k;
                for (k = 0; k < 512; k++) {
                    unsigned long pos = done + k;
                    wbuf[k] = pos < len ? buf[pos] : 0;
                }
                if (!sd_write_block(cluster_lba(cl) + s, wbuf))
                    return 0;
                done += 512;
            }
            cl = fat_next(cl);
        }
    }

    // 古い中身のクラスタを解放する（新しい鎖と混ざらないよう後回しにした）
    if (exists && old_cluster >= 2)
        fat_free_chain(old_cluster);

    // ディレクトリエントリを書き込む
    if (!sd_read_block(dir_sec, sector))
        return 0;
    {
        unsigned char *e = sector + dir_off;
        int k;
        for (k = 0; k < 32; k++)
            e[k] = 0;
        for (k = 0; k < 11; k++)
            e[k] = (unsigned char)want[k];
        e[11] = 0x20;   // 通常ファイル
        wr16(e + 20, (unsigned short)(first_cluster >> 16));
        wr16(e + 26, (unsigned short)(first_cluster & 0xFFFF));
        wr32(e + 28, (unsigned int)len);
    }
    return sd_write_block(dir_sec, sector);
}
