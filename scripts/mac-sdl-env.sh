#!/bin/sh
# Lets SDL apps on this Mac (Moonlight) read the G7 Pro over Bluetooth.
#
# macOS tags the pad as an MFi game controller, so SDL leaves it to Apple's
# GameController framework, which never hands out an uncertified pad
# (notes/19, HYPOTHESES #32). SDL_JOYSTICK_MFI=0 makes SDL read it over IOKit
# instead, and SDL_GAMECONTROLLERCONFIG gives SDL the button map.
# A login item (LaunchAgent) sets both for every app started after login.
#
#   scripts/mac-sdl-env.sh install     write + load the login item (applies now)
#   scripts/mac-sdl-env.sh uninstall   remove it and clear the variables
#   scripts/mac-sdl-env.sh status      show what is set
#
# Apps already running keep their old environment: quit and reopen them.
set -eu

LABEL=local.g7pro.sdl-env
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
# SDL index order with the 253 B BT descriptor, measured 2026-12-29 (notes/19).
# Buttons sort by usage: mouse 1-5 / pad 1-5 interleave, then pad 6-17, then
# the 124 media usages: A b1, B b3, X b5, Y b7, LB b9, RB b10, View b11,
# Menu b12, LS b13, RS b14, Home b15, Share b16, L4 b17, R4 b18, L5 b19,
# R5 b20, M b21. Axes: a0 mouse X, a1 LX, a2 mouse Y, a3 LY, a4 LT, a5 RX,
# a6 RY, a7 RT, a8 wheel. GUID with name CRC 0: SDL then matches the pad
# whether or not macOS has its name (it is sometimes empty after pairing).
MAPPING='03000000373500002210000055020000,GameSir G7 Pro (Bluetooth),a:b1,b:b3,x:b5,y:b7,leftshoulder:b9,rightshoulder:b10,back:b11,start:b12,leftstick:b13,rightstick:b14,guide:b15,misc1:b16,paddle1:b18,paddle2:b17,paddle3:b20,paddle4:b19,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,leftx:a1,lefty:a3,lefttrigger:a4,rightx:a5,righty:a6,righttrigger:a7,platform:Mac OS X,'

case "${1:-status}" in
install)
    mkdir -p "$HOME/Library/LaunchAgents"
    cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key>
  <array>
    <string>/bin/sh</string><string>-c</string>
    <string>/bin/launchctl setenv SDL_JOYSTICK_MFI 0; /bin/launchctl setenv SDL_GAMECONTROLLERCONFIG "\$0"</string>
    <string>$MAPPING</string>
  </array>
  <key>RunAtLoad</key><true/>
</dict>
</plist>
EOF
    plutil -lint "$PLIST" >/dev/null
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
    launchctl bootstrap "gui/$(id -u)" "$PLIST"
    sleep 1
    "$0" status
    ;;
uninstall)
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
    rm -f "$PLIST"
    launchctl unsetenv SDL_JOYSTICK_MFI
    launchctl unsetenv SDL_GAMECONTROLLERCONFIG
    "$0" status
    ;;
status)
    if [ -f "$PLIST" ]; then echo "login item: $PLIST"; else echo "login item: not installed"; fi
    echo "SDL_JOYSTICK_MFI=$(launchctl getenv SDL_JOYSTICK_MFI)"
    m=$(launchctl getenv SDL_GAMECONTROLLERCONFIG)
    if [ "$m" = "$MAPPING" ]; then echo "SDL_GAMECONTROLLERCONFIG: G7 Pro map set"
    elif [ -n "$m" ]; then echo "SDL_GAMECONTROLLERCONFIG: set, but not this script's map"
    else echo "SDL_GAMECONTROLLERCONFIG: not set"; fi
    ;;
*)
    echo "usage: $0 install|uninstall|status" >&2
    exit 2
    ;;
esac
