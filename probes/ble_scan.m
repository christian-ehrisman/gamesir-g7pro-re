// ble_scan: list nearby BLE advertisers the Mac hears (CoreBluetooth), optionally filtered by
// name substring. Prints name, RSSI, connectable flag, advertised services and appearance-ish
// data; never identifiers or addresses.
//
//   clang -fobjc-arc -framework Foundation -framework CoreBluetooth probes/ble_scan.m -o "$TMPDIR/ble_scan"
//   "$TMPDIR/ble_scan" [seconds=10] [name-substring]
// Needs Bluetooth permission for the terminal app.
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>

@interface Scan : NSObject <CBCentralManagerDelegate>
@property(strong) CBCentralManager *cm;
@property(copy) NSString *filter;
@property(strong) NSMutableDictionary<NSUUID *, NSNumber *> *seen;
@end

@implementation Scan
- (void)centralManagerDidUpdateState:(CBCentralManager *)c
{
    printf("central state %ld\n", (long)c.state);
    if (c.state == CBManagerStatePoweredOn) {
        [c scanForPeripheralsWithServices:nil
                                  options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    }
}

- (void)centralManager:(CBCentralManager *)c
    didDiscoverPeripheral:(CBPeripheral *)p
        advertisementData:(NSDictionary *)ad
                     RSSI:(NSNumber *)rssi
{
    (void)c;
    NSString *name = ad[CBAdvertisementDataLocalNameKey] ?: p.name ?: @"";
    if (self.filter.length && [name rangeOfString:self.filter options:NSCaseInsensitiveSearch].location == NSNotFound)
        return;
    NSNumber *cnt = self.seen[p.identifier];
    self.seen[p.identifier] = @(cnt.intValue + 1);
    if (cnt) return;                          // print each advertiser once
    NSArray *svc = ad[CBAdvertisementDataServiceUUIDsKey];
    NSMutableArray *s = [NSMutableArray array];
    for (CBUUID *u in svc) [s addObject:u.UUIDString];
    printf("%-24s rssi %4d conn %d svc [%s]\n", name.UTF8String, rssi.intValue,
           [ad[CBAdvertisementDataIsConnectable] intValue], [s componentsJoinedByString:@","].UTF8String);
}
@end

int main(int argc, char **argv)
{
    @autoreleasepool {
        double secs = argc > 1 ? atof(argv[1]) : 10;
        Scan *s = [Scan new];
        s.filter = argc > 2 ? @(argv[2]) : @"";
        s.seen = [NSMutableDictionary dictionary];
        s.cm = [[CBCentralManager alloc] initWithDelegate:s queue:nil];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:secs]];
        int total = 0;
        for (NSNumber *n in s.seen.allValues) total += n.intValue;
        printf("advertisers %lu, advertisements %d in %.0f s\n", (unsigned long)s.seen.count, total, secs);
    }
    return 0;
}
