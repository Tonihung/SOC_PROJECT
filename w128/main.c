/* main.c - KR260 (Linux) + bf_decoder (B=128, s/e 128 bit) + ZDMA
 * Bien dich tren board:  gcc -O2 -o bf main.c -lm
 * Chay (can quyen root): sudo ./bf
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <math.h>
#include <time.h>
#include "vectors.h"

#define BF_REG_PHYS  0xA0000000UL  /* S00_AXI: 0x00 CTRL/STATUS, 0x04 H, 0x08 CYCLES, 0x0C T */
#define BF_MEM_PHYS  0xA0010000UL  /* S01_AXI: cua s / e cho DMA */

/* Thanh ghi ZDMA (1 kenh) */
#define ZDMA_ISR      0x100
#define ZDMA_CTRL0    0x110
#define ZDMA_DATA_ATTR 0x120      /* ARLEN [17:14], AWLEN [3:0]: 0=1 beat,1=2,2=4,3=8,4=16 */
#define ZDMA_STATUS   0x11C
#define ZDMA_SRC_LO   0x128
#define ZDMA_SRC_HI   0x12C
#define ZDMA_SRC_SIZE 0x130
#define ZDMA_DST_LO   0x138
#define ZDMA_DST_HI   0x13C
#define ZDMA_DST_SIZE 0x140
#define ZDMA_CTRL2    0x200
#define ZDMA_DONE     0x400        /* bit DMA_DONE trong ISR */

static volatile uint32_t *bf;      /* thanh ghi IP     */
static volatile uint32_t *dma;     /* thanh ghi ZDMA   */
static volatile uint32_t *buf;     /* vung DDR cho DMA */
static unsigned long buf_phys;
static uint32_t burst_code = 4;  /* 4 = 16 beat/burst (mac dinh), 0 = 1 beat */

#define RD(p, off)     ((p)[(off) / 4])
#define WR(p, off, v)  ((p)[(off) / 4] = (v))

/* Tim /dev/uioN co ten 'name', tra ve dia chi vat ly va kich thuoc vung map0 */
static int find_uio(const char *name, unsigned long *addr, unsigned long *size)
{
    char path[128], s[64];
    for (int n = 0; n < 32; n++) {
        FILE *f;
        snprintf(path, sizeof path, "/sys/class/uio/uio%d/name", n);
        if (!(f = fopen(path, "r"))) continue;
        s[0] = 0; fgets(s, sizeof s, f); fclose(f);
        s[strcspn(s, "\n")] = 0;
        if (strcmp(s, name)) continue;
        snprintf(path, sizeof path, "/sys/class/uio/uio%d/maps/map0/addr", n);
        f = fopen(path, "r"); fscanf(f, "%lx", addr); fclose(f);
        snprintf(path, sizeof path, "/sys/class/uio/uio%d/maps/map0/size", n);
        f = fopen(path, "r"); fscanf(f, "%lx", size); fclose(f);
        return n;
    }
    return -1;
}

static volatile uint32_t *map_phys(int fd, unsigned long phys, unsigned long size)
{
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    return (volatile uint32_t *)p;
}

/* ZDMA chep len byte tu src sang dst (dia chi vat ly), cho xong */
static void zdma_copy(unsigned long src, unsigned long dst, uint32_t len)
{
    WR(dma, ZDMA_ISR, 0xFFF);                         /* xoa co cu */
    WR(dma, ZDMA_CTRL0, RD(dma, ZDMA_CTRL0) & ~0xF0); /* simple mode, khong over-fetch */
    /* Burst: INCR (01) cho ca doc va ghi, cache = 2 nhu mac dinh,
       ARLEN = AWLEN = burst_code  ->  so beat moi burst = 2^burst_code */
    WR(dma, ZDMA_DATA_ATTR, (1u << 26) | (2u << 22) | (burst_code << 14) |
                            (1u << 12) | (2u << 8)  | (burst_code << 0));
    WR(dma, ZDMA_SRC_LO, (uint32_t)src);
    WR(dma, ZDMA_SRC_HI, (uint32_t)(src >> 32));
    WR(dma, ZDMA_SRC_SIZE, len);
    WR(dma, ZDMA_DST_LO, (uint32_t)dst);
    WR(dma, ZDMA_DST_HI, (uint32_t)(dst >> 32));
    WR(dma, ZDMA_DST_SIZE, len);
    WR(dma, ZDMA_CTRL2, 1);                           /* bat dau */
    for (long t = 0; !(RD(dma, ZDMA_ISR) & ZDMA_DONE); t++)
        if (t > 100000000) { printf("\nZDMA treo! ISR=%08x STATUS=%08x\n",
                             RD(dma, ZDMA_ISR), RD(dma, ZDMA_STATUS)); exit(1); }
    WR(dma, ZDMA_ISR, 0xFFF);
}

static double now_us(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

int main(int argc, char **argv)
{
    unsigned long dma_phys, dma_size, buf_size;
    int mem = open("/dev/mem", O_RDWR | O_SYNC);
    int n, it, i, pass = 0, u;
    char dev[32];

    if (argc > 1) burst_code = atoi(argv[1]) & 0xF;   /* vd: sudo ./bf 0 */
    printf("ZDMA burst = %u beat\n", 1u << (burst_code > 4 ? 4 : burst_code));
    if (mem < 0) { perror("/dev/mem (nho chay bang sudo)"); return 1; }

    /* ZDMA va vung DDR: lay tu uio ma lab da khai bao */
    if (find_uio("dma-controller", &dma_phys, &dma_size) < 0) {
        dma_phys = 0xFD500000UL;  dma_size = 0x1000;  /* GDMA kenh 0 */
    }
    if ((u = find_uio("ddr_high", &buf_phys, &buf_size)) < 0) {
        printf("Khong thay uio 'ddr_high'. Chay: grep . /sys/class/uio/uio*/name\n");
        return 1;
    }
    snprintf(dev, sizeof dev, "/dev/uio%d", u);
    int ufd = open(dev, O_RDWR | O_SYNC);
    if (ufd < 0) { perror(dev); return 1; }
    buf = map_phys(ufd, 0, 0x4000);                    /* map0 cua uio = vung DDR */
    bf  = map_phys(mem, BF_REG_PHYS, 0x1000);
    dma = map_phys(mem, dma_phys, 0x1000);
    printf("ZDMA @%#lx, DDR buffer @%#lx\n", dma_phys, buf_phys);

    unsigned long s_phys = buf_phys, e_phys = buf_phys + 0x2000;
    volatile uint32_t *s_buf = buf, *e_buf = buf + 0x2000 / 4;

    for (n = 0; n < NVEC; n++) {
        int w, ok = 1;

        /* 1. init + nap h */
        WR(bf, 0x00, 1);
        for (i = 0; i < 2 * BF_D; i++) WR(bf, 0x04, vec_h[n][i]);

        /* 2. DMA nap s: DDR -> IP */
        for (i = 0; i < S_WORDS; i++) s_buf[i] = vec_s[n][i];
        double t0 = now_us();
        zdma_copy(s_phys, BF_MEM_PHYS, S_WORDS * 4);
        double t_s = now_us() - t0;

        w = RD(bf, 0x00) & 0xFFFF;
        printf("v%d: w0=%d", n, w);

        /* 3. 7 vong */
        double T0 = 11.101432337243956 + 0.006254868353074983 * w;
        double x  = (T0 - 36) / 3.0;
        for (it = 0; it < BF_NIT; it++) {
            double thr = 11.101432337243956 + 0.006254868353074983 * w;
            double lb  = (it < 3) ? T0 + 3 - it * x : 39;
            if (lb > thr) thr = lb;
            WR(bf, 0x0C, (uint32_t)ceil(thr));        /* T */
            WR(bf, 0x00, 2);                          /* start */
            while (RD(bf, 0x00) & 0x10000) ;          /* cho busy = 0 */
            w = RD(bf, 0x00) & 0xFFFF;
            printf(" %d", w);                         /* weight sau moi vong */
        }

        /* 4. DMA lay e: IP -> DDR, so voi KAT */
        for (i = 0; i < E_WORDS; i++) e_buf[i] = 0;
        t0 = now_us();
        zdma_copy(BF_MEM_PHYS, e_phys, E_WORDS * 4);
        double t_e = now_us() - t0;
        for (i = 0; i < E_WORDS; i++)
            if (e_buf[i] != vec_e[n][i]) ok = 0;

        printf("  | %u chu ky | DMA s %.1f us, e %.1f us | %s\n",
               RD(bf, 0x08), t_s, t_e, ok ? "PASS" : "FAIL");
        pass += ok;
    }
    printf("Tong: %d/%d PASS\n", pass, NVEC);
    return 0;
}
