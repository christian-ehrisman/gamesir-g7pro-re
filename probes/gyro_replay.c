/* Replay an `imu rec` recording through the real gyro engine (host).
 *
 *   cc -std=gnu11 -O1 -Iimpl/g7pro-fw/include probes/gyro_replay.c \
 *      impl/g7pro-fw/src/core/g7_gyro.c -o /tmp/gyro_replay
 *   /tmp/gyro_replay rec.log [p1 p2 p3 p4 p5 p6 space] > ticks.tsv
 *
 * Input: CDC log lines "... R seq dt gx gy gz ax ay az dx dy act".
 * Output (TSV per tick): seq dt yaw pitch roll (deg/s) up_x up_y up_z (Q12)
 *   proj (deg/s, relaxed projection) cap (deg/s) branch(P=projection,C=cap)
 *   xgain (horizontal output / |yaw,roll|) dx dy (engine) dev_dx dev_dy.
 * With p2=p3=p6=0 (no boost/tightening/smoothing) it also reports the
 * engine's own X gain for the chosen space (0 yaw+roll, 3 player).
 * Summary on stderr. Missing seq numbers (log ring drops) are reported. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "g7_gyro.h"

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s rec.log [p1..p6 space]\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "r");
    if (!f) { perror(argv[1]); return 1; }
    g7_gyro_cfg_t c = { G7_GYRO_MOUSE, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_WORLD,
                        25, 20, 6, 75, 0, 80, 15 };
    if (argc >= 9) {
        c.p1 = (uint8_t)atoi(argv[2]); c.p2 = (uint8_t)atoi(argv[3]); c.p3 = (uint8_t)atoi(argv[4]);
        c.p4 = (uint8_t)atoi(argv[5]); c.p5 = (uint8_t)atoi(argv[6]); c.p6 = (uint8_t)atoi(argv[7]);
        c.space = (uint8_t)atoi(argv[8]);
    }
    g7_gyro_t g; g7_gyro_init(&g);
    g.bias_valid = 1; g.bias_src = G7_BIAS_LEARNED;   /* bias estimated below */
    char line[256];
    long n = 0, drops = 0, last = -1, nproj = 0, nfast = 0;
    double gsum = 0, gmin = 9, gmax = 0;
    /* engine X gain on fast ticks: |mouse_dx| / (|(yaw, roll)| * 0.1 s * counts per deg) */
    double esum = 0, esq = 0; long ne = 0;
    int16_t raws[8000][6]; unsigned dts[8000]; int dxs[8000], dys[8000]; long seqs[8000];
    long cnt = 0;
    while (fgets(line, sizeof line, f) && cnt < 8000) {
        char *p = strstr(line, " R ");
        if (!p) continue;
        long seq; unsigned dt; int v[6], dx, dy, act;
        if (sscanf(p + 3, "%ld %u %d %d %d %d %d %d %d %d %d", &seq, &dt, &v[0], &v[1], &v[2],
                   &v[3], &v[4], &v[5], &dx, &dy, &act) != 11) continue;
        if (last >= 0 && seq != last + 1) drops += seq - last - 1;
        last = seq;
        for (int i = 0; i < 6; i++) raws[cnt][i] = (int16_t)v[i];
        dts[cnt] = dt; dxs[cnt] = dx; dys[cnt] = dy; seqs[cnt] = seq; cnt++;
    }
    /* bias: mean of the quietest 50 ticks (recording should start still) */
    double b[3] = {0, 0, 0};
    int nb = cnt < 50 ? (int)cnt : 50;
    for (int k = 0; k < nb; k++) for (int i = 0; i < 3; i++) b[i] += raws[k][i];
    for (int i = 0; i < 3; i++) g.bias[i] = (int32_t)lround(b[i] / (nb ? nb : 1) * 16);
    g7_input_t in; memset(&in, 0, sizeof in);
    printf("seq\tdt\tyaw\tpitch\troll\tup_x\tup_y\tup_z\tproj\tcap\tbr\txgain\tdx\tdy\tdev_dx\tdev_dy\n");
    for (long k = 0; k < cnt; k++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&g, &c, raws[k], dts[k], &in, 0, 0, &o);
        double yaw = g.yaw_mdps / 1000.0, pitch = g.pitch_mdps / 1000.0, roll = g.roll_mdps / 1000.0;
        double gx = g.grav[0] / 16.0, gy = g.grav[1] / 16.0, gz = g.grav[2] / 16.0;
        double gn = sqrt(gx * gx + gy * gy + gz * gz); if (gn < 1) gn = 1;
        double ux = gx / gn, uy = gy / gn, uz = gz / gn;
        double proj = fabs(yaw * ux + roll * uz) * 1.41, cap = sqrt(yaw * yaw + roll * roll);
        int pbr = proj < cap;
        double xg = cap > 1 ? (pbr ? proj : cap) / cap : 0;
        if (cap > 50) {
            nfast++; nproj += pbr; gsum += xg;
            if (xg < gmin) gmin = xg;
            if (xg > gmax) gmax = xg;
        }
        if (cap > 50 && c.p2 == 0 && c.p3 == 0 && c.p6 == 0) {
            double want = cap * dts[k] / 1000.0 * c.p1 * 0.4;
            double eg = fabs((double)o.mouse_dx) / want;
            esum += eg; esq += eg * eg; ne++;
        }
        printf("%ld\t%u\t%.1f\t%.1f\t%.1f\t%.0f\t%.0f\t%.0f\t%.1f\t%.1f\t%c\t%.2f\t%d\t%d\t%d\t%d\n",
               seqs[k], dts[k], yaw, pitch, roll, ux * 4096, uy * 4096, uz * 4096, proj, cap,
               pbr ? 'P' : 'C', xg, o.mouse_dx, o.mouse_dy, dxs[k], dys[k]);
        n++;
    }
    fprintf(stderr, "ticks=%ld drops=%ld fast(>50dps)=%ld projection-branch=%ld (%.0f%%) "
            "xgain mean=%.2f min=%.2f max=%.2f\n", n, drops, nfast, nproj,
            nfast ? 100.0 * nproj / nfast : 0, nfast ? gsum / nfast : 0, gmin, gmax);
    if (ne) {
        double m = esum / ne;
        fprintf(stderr, "engine xgain (space %u, needs p2=p3=p6=0): mean=%.2f sd=%.2f over %ld fast ticks\n",
                c.space, m, sqrt(esq / ne - m * m), ne);
    }
    return 0;
}
