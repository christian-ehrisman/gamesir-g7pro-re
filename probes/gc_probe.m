// gc_probe: what macOS presents for a game controller (notes/29).
//
//   clang -fobjc-arc -framework Foundation -framework GameController -framework IOKit -framework AppKit \
//         probes/gc_probe.m -o "$TMPDIR/gc_probe"
//   "$TMPDIR/gc_probe"            # IOKit view + GameController view, then exit
//   "$TMPDIR/gc_probe" watch 60   # also print presses (buttons, axes past 0.5) for 60 s
//
// IOKit part: every HID device with a vendor ID we use or pose as (GameSir 3537,
// SteelSeries BT 0111, 8BitDo 2dc8, Microsoft 045e): IDs, transport, primary
// usage, the GameController* properties macOS sets and which driver class sits on
// each HID interface (IOHIDEventDriver = keyboard/mouse/joystick path,
// AppleGCHIDUserEventDriver = GameController path).  No serial numbers or
// addresses are printed.
//
// GameController part: each controller's vendor name, product category, class,
// every physical button/axis/dpad with all aliases, and whether the names WoW and
// SDL (Moonlight) read for extra buttons exist: "Paddle 1".."Paddle 4".
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDKeys.h>

static NSString *prop(io_registry_entry_t e, NSString *key)
{
    CFTypeRef v = IORegistryEntryCreateCFProperty(e, (__bridge CFStringRef)key, kCFAllocatorDefault, 0);
    if (!v) return nil;
    id o = CFBridgingRelease(v);
    if ([o isKindOfClass:[NSNumber class]]) {
        long n = [o longValue];
        return [NSString stringWithFormat:@"%ld (0x%lx)", n, n];
    }
    return [[o description] stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
}

static void children(io_registry_entry_t e, int depth)
{
    io_iterator_t it;
    if (IORegistryEntryGetChildIterator(e, kIOServicePlane, &it) != KERN_SUCCESS) return;
    io_registry_entry_t c;
    while ((c = IOIteratorNext(it))) {
        io_name_t cls;
        IOObjectGetClass(c, cls);
        printf("%*s- %s\n", depth * 2 + 4, "", cls);
        if (depth < 2) children(c, depth + 1);
        IOObjectRelease(c);
    }
    IOObjectRelease(it);
}

static void iokit_view(void)
{
    printf("== IOKit HID devices\n");
    io_iterator_t it;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it) != KERN_SUCCESS) return;
    io_registry_entry_t d;
    int n = 0;
    while ((d = IOIteratorNext(it))) {
        NSNumber *vid = CFBridgingRelease(IORegistryEntryCreateCFProperty(d, CFSTR(kIOHIDVendorIDKey), kCFAllocatorDefault, 0));
        long v = vid ? vid.longValue : -1;
        if (v == 0x3537 || v == 0x0111 || v == 0x2dc8 || v == 0x045e) {
            n++;
            printf("  %s\n", [prop(d, @kIOHIDProductKey) UTF8String] ?: "?");
            for (NSString *k in @[@kIOHIDVendorIDKey, @kIOHIDProductIDKey, @kIOHIDVersionNumberKey,
                                  @"VendorIDSource", @kIOHIDTransportKey, @kIOHIDPrimaryUsagePageKey,
                                  @kIOHIDPrimaryUsageKey, @"GameControllerSupportedHIDDevice",
                                  @"GameControllerCategory", @"GameControllerType", @"GameControllerSupport",
                                  @"HIDServiceSupport"]) {
                NSString *s = prop(d, k);
                if (s) printf("    %s = %s\n", k.UTF8String, s.UTF8String);
            }
            printf("    drivers:\n");
            children(d, 0);
        }
        IOObjectRelease(d);
    }
    IOObjectRelease(it);
    if (!n) printf("  (none with vendor 3537 / 0111 / 2dc8 / 045e)\n");
}

static NSString *names(GCControllerElement *e)
{
    NSMutableArray *a = [NSMutableArray array];
    if (e.localizedName) [a addObject:e.localizedName];
    for (NSString *s in e.aliases)
        if (![a containsObject:s]) [a addObject:s];
    return [a componentsJoinedByString:@" | "];
}

static void gc_view(void)
{
    printf("== GameController\n");
    NSArray<GCController *> *cs = GCController.controllers;
    if (!cs.count) printf("  no controllers (macOS does not present any)\n");
    for (GCController *c in cs) {
        printf("  vendorName=%s productCategory=%s class=%s extendedGamepad=%s\n",
               c.vendorName.UTF8String ?: "-", c.productCategory.UTF8String ?: "-",
               NSStringFromClass([c class]).UTF8String,
               c.extendedGamepad ? NSStringFromClass([c.extendedGamepad class]).UTF8String : "nil");
        GCPhysicalInputProfile *p = c.physicalInputProfile;
        NSArray *bs = [p.allButtons.allObjects sortedArrayUsingComparator:^NSComparisonResult(id x, id y) {
            return [names(x) compare:names(y)];
        }];
        printf("  buttons (%lu):\n", (unsigned long)bs.count);
        for (GCControllerButtonInput *b in bs)
            printf("    %s%s\n", names(b).UTF8String, b.isAnalog ? "  [analog]" : "");
        for (GCControllerAxisInput *x in p.allAxes) printf("  axis: %s\n", names(x).UTF8String);
        for (GCControllerDirectionPad *dp in p.allDpads) printf("  dpad: %s\n", names(dp).UTF8String);
        printf("  names WoW/SDL read for extra buttons:");
        for (NSString *k in @[GCInputXboxPaddleOne, GCInputXboxPaddleTwo, GCInputXboxPaddleThree,
                              GCInputXboxPaddleFour, GCInputButtonShare, GCInputButtonHome])
            printf("  %s=%s", k.UTF8String, p.buttons[k] ? "yes" : "no");
        printf("\n");
        if ([c.extendedGamepad isKindOfClass:[GCXboxGamepad class]]) {
            GCXboxGamepad *x = (GCXboxGamepad *)c.extendedGamepad;
            printf("  GCXboxGamepad paddleButton1..4: %s %s %s %s\n",
                   x.paddleButton1 ? names(x.paddleButton1).UTF8String : "nil",
                   x.paddleButton2 ? names(x.paddleButton2).UTF8String : "nil",
                   x.paddleButton3 ? names(x.paddleButton3).UTF8String : "nil",
                   x.paddleButton4 ? names(x.paddleButton4).UTF8String : "nil");
        }
    }
}

static void watch(double secs)
{
    const CFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent();
    printf("== watching %.0f s: press buttons\n", secs);
    NSMutableDictionary *state = [NSMutableDictionary dictionary];
    for (GCController *c in GCController.controllers) {
        c.physicalInputProfile.valueDidChangeHandler = ^(GCPhysicalInputProfile *p, GCControllerElement *e) {
            NSString *key = names(e);
            int now;
            if ([e isKindOfClass:[GCControllerButtonInput class]]) {
                now = ((GCControllerButtonInput *)e).isPressed;
            } else if ([e isKindOfClass:[GCControllerAxisInput class]]) {
                float v = ((GCControllerAxisInput *)e).value;
                now = v > 0.5f ? 1 : v < -0.5f ? -1 : 0;
            } else if ([e isKindOfClass:[GCControllerDirectionPad class]]) {
                GCControllerDirectionPad *d = (GCControllerDirectionPad *)e;
                now = (d.up.isPressed ? 1 : 0) | (d.down.isPressed ? 2 : 0) |
                      (d.left.isPressed ? 4 : 0) | (d.right.isPressed ? 8 : 0);
            } else {
                return;
            }
            if ([state[key] intValue] == now && state[key]) return;
            state[key] = @(now);
            printf("  %8.3f  %-40s %d\n", CFAbsoluteTimeGetCurrent() - t0, key.UTF8String, now);
            fflush(stdout);
        };
    }
    // GameController hands input only to the active app (a plain command-line
    // process got none, 2026-12-31): become an accessory app, activate, and
    // also poll every button in case the change handler stays silent.
    [NSApp activateIgnoringOtherApps:YES];
    NSMutableDictionary *polled = [NSMutableDictionary dictionary];
    [NSTimer scheduledTimerWithTimeInterval:0.02 repeats:YES block:^(NSTimer *t) {
        for (GCController *c in GCController.controllers) {
            [c.physicalInputProfile.buttons enumerateKeysAndObjectsUsingBlock:^(NSString *k, GCControllerButtonInput *b, BOOL *stop) {
                int now = b.isPressed;
                if ([polled[k] intValue] == now) return;
                polled[k] = @(now);
                printf("  %8.3f  poll %-35s %d\n", CFAbsoluteTimeGetCurrent() - t0, k.UTF8String, now);
                fflush(stdout);
            }];
        }
    }];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:secs]];
}

int main(int argc, const char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        GCController.shouldMonitorBackgroundEvents = YES;
        // Let GameController finish its first discovery pass.
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:2.0]];
        iokit_view();
        gc_view();
        if (argc >= 2 && strcmp(argv[1], "watch") == 0)
            watch(argc >= 3 ? atof(argv[2]) : 30.0);
    }
    return 0;
}
