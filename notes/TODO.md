# To do

Open items, most useful first. Add new ones here; move finished ones to the note that
records the result (and delete them here).

## Workbench

- [ ] **App manifest** so Chrome/Edge offer "Install" and the workbench opens in its own window
  (hosted copy https://christian-ehrisman.github.io/gamesir-g7pro-re/ and local `scripts/g7.sh ui`):
  `manifest.webmanifest` + icons, linked from `index.html`, added to the Pages workflow's site
  files and to `scripts/g7-ui-cpc.sh` FILES.
- [ ] **First connect from the hosted page** (Mac Chrome and Windows Edge): Connect, settings
  load, Firmware page status. Only one tab/app can hold the controller's port.
- [ ] **Show and edit what the firmware can already do:** shift buttons that also send their own
  key while held (dual-role / own-layer) are set by `g7-config` but not shown on the page.
- [ ] Split `tools/g7-workbench/index.html` (~4,000 lines).

## Firmware: never tested live

- [ ] Home+Options combo on running firmware (enters UBOOT; recovery path).
- [ ] Wired USB gamepad mode (`G7_WIRED_HID`, `impl/g7pro-fw/Makefile`).

## Small fixes and cleanup

- [ ] Reword "Shift N turned on" (`tools/g7-config/g7-config.js`, `case 'layer'`).
- [ ] Remove the unused legacy `impl/g7pro-fw/src/core/g7_engine.c`.
- [ ] `g7-config` talking to the controller from Windows.
