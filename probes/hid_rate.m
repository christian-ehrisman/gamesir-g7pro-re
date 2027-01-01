// hid_rate: time input reports from one HID device on the Mac (IOHIDManager, no driver).
//
//   clang -fobjc-arc -framework Foundation -framework IOKit probes/hid_rate.m -o "$TMPDIR/hid_rate"
//   "$TMPDIR/hid_rate" <vid hex> <pid hex> [seconds=10] [seq_byte=-1] [rid=-1] [transport]
// transport: exact kIOHIDTransportKey, e.g. "Bluetooth Low Energy" or "Bluetooth"
// (Classic and LE can carry the same VID:PID).
//
// Prints report count, rate, inter-arrival gap percentiles and, with seq_byte
// (index into the report incl. report ID), how many sequence steps were skipped.
// Used for the G7 Pro LE test (notes/29): firmware `ble bench 1` puts a counter in
// the last byte of every gamepad report and sends one per app tick.
// Needs Input Monitoring for the terminal app. Prints no device addresses.
#import <Foundation/Foundation.h>
#import <IOKit/hid/IOHIDManager.h>
#include <mach/mach_time.h>
#include <stdlib.h>

#define MAXN 200000
static double g_t[MAXN];
static int g_seq[MAXN];
static long g_n;
static int g_seq_byte = -1, g_rid = -1;
static mach_timebase_info_data_t g_tb;

static void on_report(void *ctx, IOReturn res, void *sender, IOHIDReportType type,
                      uint32_t rid, uint8_t *rpt, CFIndex len)
{
    (void)ctx; (void)res; (void)sender; (void)type;
    if (g_rid >= 0 && (int)rid != g_rid) return;
    if (g_n >= MAXN) return;
    uint64_t now = mach_absolute_time();
    g_t[g_n] = (double)now * g_tb.numer / g_tb.denom / 1e6;
    g_seq[g_n] = (g_seq_byte >= 0 && g_seq_byte < len) ? rpt[g_seq_byte] : -1;
    g_n++;
}

static int cmpd(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc < 3) {
            fprintf(stderr, "usage: %s vid pid [seconds] [seq_byte] [rid] [transport]\n", argv[0]);
            return 2;
        }
        int vid = (int)strtol(argv[1], 0, 16), pid = (int)strtol(argv[2], 0, 16);
        double secs = argc > 3 ? atof(argv[3]) : 10;
        if (argc > 4) g_seq_byte = atoi(argv[4]);
        if (argc > 5) g_rid = atoi(argv[5]);
        mach_timebase_info(&g_tb);

        IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
        NSMutableDictionary *match = [@{@kIOHIDVendorIDKey: @(vid), @kIOHIDProductIDKey: @(pid)} mutableCopy];
        if (argc > 6) match[@kIOHIDTransportKey] = @(argv[6]);
        IOHIDManagerSetDeviceMatching(m, (__bridge CFDictionaryRef)match);
        IOHIDManagerRegisterInputReportCallback(m, on_report, NULL);
        IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        IOReturn r = IOHIDManagerOpen(m, kIOHIDOptionsTypeNone);
        NSSet *devs = (__bridge_transfer NSSet *)IOHIDManagerCopyDevices(m);
        printf("open rc=0x%x, devices %lu\n", r, (unsigned long)devs.count);
        for (id d in devs) {
            IOHIDDeviceRef dev = (__bridge IOHIDDeviceRef)d;
            NSString *tr = (__bridge NSString *)IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDTransportKey));
            NSString *pr = (__bridge NSString *)IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDProductKey));
            NSNumber *up = (__bridge NSNumber *)IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDPrimaryUsageKey));
            printf("  %s | %s | usage 0x%x\n", pr.UTF8String ?: "?", tr.UTF8String ?: "?", up.intValue);
        }
        if (devs.count == 0) return 1;
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, false);

        long n = g_n;
        printf("reports %ld in %.1f s", n, secs);
        if (n < 2) { printf("\n"); return 0; }
        double span = g_t[n - 1] - g_t[0];
        printf(" = %.1f/s over %.0f ms\n", (n - 1) * 1000.0 / span, span);
        double *gap = malloc(sizeof(double) * (size_t)(n - 1));
        for (long i = 1; i < n; i++) gap[i - 1] = g_t[i] - g_t[i - 1];
        qsort(gap, (size_t)(n - 1), sizeof(double), cmpd);
        #define P(q) gap[(long)((q) * (double)(n - 2))]
        printf("gap ms: min %.2f p10 %.2f p50 %.2f p90 %.2f p99 %.2f max %.2f\n",
               gap[0], P(0.10), P(0.50), P(0.90), P(0.99), gap[n - 2]);
        int bins[8] = {0};            // <5, <10, <15, <20, <30, <50, <100, >=100 ms
        double edges[7] = {5, 10, 15, 20, 30, 50, 100};
        for (long i = 0; i < n - 1; i++) {
            int b = 0;
            while (b < 7 && gap[i] >= edges[b]) b++;
            bins[b]++;
        }
        printf("gap hist: <5:%d <10:%d <15:%d <20:%d <30:%d <50:%d <100:%d >=100:%d\n",
               bins[0], bins[1], bins[2], bins[3], bins[4], bins[5], bins[6], bins[7]);
        if (g_seq_byte >= 0) {
            long steps = 0, lost = 0, dup = 0;
            for (long i = 1; i < n; i++) {
                int d = (g_seq[i] - g_seq[i - 1]) & 0xff;
                if (d == 0) dup++;
                else { steps += d; lost += d - 1; }
            }
            printf("seq: sent %ld, received %ld, skipped %ld (%.2f%%), repeats %ld\n",
                   steps + 1, n, lost, steps ? 100.0 * lost / (steps + 1) : 0.0, dup);
        }
        free(gap);
    }
    return 0;
}
