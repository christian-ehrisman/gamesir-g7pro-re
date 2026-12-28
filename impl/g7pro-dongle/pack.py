#!/usr/bin/env python3
"""pack.py APP.bin CFG_TOOL.bin LINK_ADDR OUT: the dongle's slot B image, the
flash bytes [0x40000, 0x7D000) (notes/19).

Slot B: directory header 0x40500, app area 0x40520 (ciphered with chip key
0x4317), app.bin at area + 0xC0. Our own VM and BTIF areas sit at the top of
slot B, so the custom firmware never touches stock's (0x7DF00, 0x7EF00) and
restoring slot B restores everything."""
import os, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../third_party/c2-open-firmware/firmware'))
sys.path.insert(0, os.path.join(HERE, '../g7pro-fw/tools'))
import mkimage                                                              # noqa: E402
import g7image                                                              # noqa: E402

KEY, LO, HI, AREA = 0x4317, 0x40000, 0x7D000, 0x40520
VM, VM_SIZE, BTIF, BTIF_SIZE = 0x79000, 0x2000, 0x7B000, 0x1000
STOCK = os.path.join(HERE, '../../binaries/g7pro-official/backups/dongle-v157-full-flash-20261223.bin')


def main():
    app, cfg, addr, out = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read(), int(sys.argv[3], 0), sys.argv[4]
    if addr != 0x1E000C0:
        sys.exit('app linked at %#x, not 0x1E000C0' % addr)
    layout = {'areas': [
        {'name': 'VM', 'off': VM, 'size': VM_SIZE, 'flags': 0x12, 'resvd': 0x81, 'attr': struct.pack('<I', VM_SIZE).hex()},
        {'name': 'PRCT', 'off': 0x1000, 'size': VM - 0x1000, 'flags': 0x92, 'resvd': 0x82, 'attr': b'CODE'.hex()},
        {'name': 'BTIF', 'off': BTIF, 'size': BTIF_SIZE, 'flags': 0x92, 'resvd': 0x81, 'attr': b'AUTO'.hex()}]}
    area = mkimage.app_area(layout, app, addr, cfg)
    enc = mkimage.sfc_copy(area, KEY)
    if AREA + len(enc) > VM:
        sys.exit('app area ends at %#x, past %#x' % (AREA + len(enc), VM))
    head = mkimage.entry('\xff' * 16, mkimage.crc16(area), mkimage.crc16(enc), len(area), 0xff, 0xff, 0xffff)
    fw = bytearray(open(STOCK, 'rb').read())
    fw[AREA - 32:HI] = b'\xff' * (HI - AREA + 32)
    fw[AREA - 32:AREA] = mkimage.enc_copy(head)
    fw[AREA:AREA + len(enc)] = enc
    ok, lines, _ = g7image.verify(bytes(fw), app)          # the independent reader (checked on the stock dump)
    print('\n'.join(l for l in lines if not l.startswith('  top')))
    if not ok:
        sys.exit('VERIFY FAILED')
    open(out, 'wb').write(fw[LO:HI])
    print('VERIFY OK: %s, app %d B, area ends %#x (limit %#x)' % (out, len(app), AREA + len(enc), VM))


main()
