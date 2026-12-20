/*
 * usbkey_pico — JieLi BR23 USB_KEY (0x16EF) injector for Raspberry Pi Pico /
 * RP2040, with a 3.3 V open-drain bus interface and switchable pull-ups.
 *
 * The controller's boot ROM looks for the 16-bit key bit-serially on D+/D-
 * right after reset/power-on.  When it matches it ACKs by holding both lines
 * low for 1-2 ms, then needs a real USB host on the bus to send 1 ms SOFs so
 * it can calibrate its oscillator before enumerating as 4c4a:2342 (UBOOT1.00).
 *
 * This firmware is only the key injector.  The PC (CPC or Mac) remains wired
 * to the controller through a tapped USB cable and becomes the host after the
 * ACK; this board gets off the bus within microseconds of confirming the ACK.
 *
 * Wiring (see README.md; two 1 kOhm and two 220 Ohm resistors, no soldering
 * if using screw-terminal USB breakouts and a breadboard):
 *
 *   Pico GP2  --------------------------+---- 220R --- USB D- (white / D-)
 *   Pico GP3  --------------------------+---- 220R --- USB D+ (green / D+)
 *   Pico GP4  --- 1k --- D- node (same as GP2/220R junction)
 *   Pico GP5  --- 1k --- D+ node (same as GP3/220R junction)
 *   Pico GND  -------------------------------- USB GND (black)
 *   USB VBUS (red) is passed straight through; never connect it to the Pico.
 *
 * GP2/GP3 are open-drain: output low, or input (high-Z) for release/sense.
 * GP4/GP5 are output high (3.3 V pull-up through 1k) or input (pull-up gone).
 * Do not fit the 1k resistors to 3V3 directly: they must be switchable off
 * before the PC host takes over.
 *
 * Serial console over the Pico's own USB port (115200 8N1):
 *   r       restart keying
 *   l       listen mode (release everything, report D+/D- changes)
 *   1..6    lock one keying mode
 *   a       rotate through all modes again
 *
 * Board: Raspberry Pi Pico (RP2040), Arduino-Pico core, FQBN
 * rp2040:rp2040:rpipico.  Built-in LED (GP25) is off while keying and on
 * after an ACK.
 */
#include <Arduino.h>
#include <pico/stdlib.h>
#include <hardware/gpio.h>

// GPIO numbers (not physical header pin numbers).  Override with
// -DG7_USBKEY_PIN_* when reusing a board whose USB header is already wired
// to different GPIOs (e.g. GP0=D+, GP1=D-, as on a Pico-PIO-USB adapter).
#ifndef G7_USBKEY_PIN_DM
#define G7_USBKEY_PIN_DM 2          // USB D- open-drain drive + sense
#endif
#ifndef G7_USBKEY_PIN_DP
#define G7_USBKEY_PIN_DP 3          // USB D+ open-drain drive + sense
#endif
#ifndef G7_USBKEY_PIN_PU_DM
#define G7_USBKEY_PIN_PU_DM 4       // -> 1k -> D- node; high = pull-up on
#endif
#ifndef G7_USBKEY_PIN_PU_DP
#define G7_USBKEY_PIN_PU_DP 5       // -> 1k -> D+ node; high = pull-up on
#endif

static const uint8_t PIN_DM = G7_USBKEY_PIN_DM;
static const uint8_t PIN_DP = G7_USBKEY_PIN_DP;
static const uint8_t PIN_PU_DM = G7_USBKEY_PIN_PU_DM;
static const uint8_t PIN_PU_DP = G7_USBKEY_PIN_PU_DP;

#ifndef LED_BUILTIN
#define LED_BUILTIN 25
#endif

static const uint16_t USB_KEY = 0x16EF;

// A real BR23 ACK holds both lines low for about 1-2 ms.  A USB host port
// reset holds them low for 10 ms or more; rejecting a low that lasts past
// SOF_DETECT_US keeps host resets from looking like an ACK.
static const uint32_t ACK_CONFIRM_US = 400;
static const uint32_t SOF_DETECT_US = 6000;

struct Mode {
  uint8_t clk, dat;    // GPIO numbers
  uint16_t half_us;    // half bit period
  const char *name;
};

enum Sense { S_HIGH, S_LOW, S_MIXED };

// Same rotation as c2-open-firmware's usbkey-mega2560 sketch.  The known BR23
// ACKs were clock D+, data D-, 3 or 30 us, so those come first.
static const Mode MODES[] = {
  {PIN_DP, PIN_DM, 3,  "clock D+, data D-, 3 us"},
  {PIN_DP, PIN_DM, 30, "clock D+, data D-, 30 us"},
  {PIN_DP, PIN_DM, 10, "clock D+, data D-, 10 us"},
  {PIN_DM, PIN_DP, 10, "clock D-, data D+, 10 us"},
  {PIN_DM, PIN_DP, 3,  "clock D-, data D+, 3 us"},
  {PIN_DM, PIN_DP, 30, "clock D-, data D+, 30 us"},
};
static const int NMODES = sizeof(MODES) / sizeof(MODES[0]);
static const int WORDS_PER_BURST = 24;

static bool keying = true;
static int mode = 0;
static bool locked = false;
static bool listening = false;
static uint32_t high_windows = 0;   // chip has been seen listening (line high)
static uint32_t last_report = 0;

static inline uint32_t now_us() { return time_us_32(); }

// Open-drain data/clock pins.  Put the latch low before enabling the output so
// there is never a short 3.3 V drive onto the USB bus.
static inline void line_release(uint8_t pin) {
  gpio_set_dir(pin, GPIO_IN);
}
static inline void line_low(uint8_t pin) {
  gpio_put(pin, 0);
  gpio_set_dir(pin, GPIO_OUT);
}
static inline bool line_read(uint8_t pin) {
  return gpio_get(pin);
}

// Pull-up switch pins: high output = 3.3 V through the 1k resistor; input =
// high-Z (pull-up completely removed from the bus).
static inline void pu_on(uint8_t pin) {
  gpio_put(pin, 1);
  gpio_set_dir(pin, GPIO_OUT);
}
static inline void pu_off(uint8_t pin) {
  gpio_set_dir(pin, GPIO_IN);
}

static void all_release() {
  line_release(PIN_DM);
  line_release(PIN_DP);
}
static void pullups_on() {
  pu_on(PIN_PU_DM);
  pu_on(PIN_PU_DP);
}
static void pullups_off() {
  pu_off(PIN_PU_DM);
  pu_off(PIN_PU_DP);
}

static void tap_pins_init() {
  const uint8_t pins[] = {PIN_DM, PIN_DP, PIN_PU_DM, PIN_PU_DP};
  for (uint8_t pin : pins) {
    gpio_init(pin);
    gpio_set_pulls(pin, false, false);   // no internal 50k pull-up/down
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_IN);
  }
  all_release();
  pullups_off();
}

static void start_keying() {
  digitalWrite(LED_BUILTIN, LOW);
  if (!locked) mode = 0;
  high_windows = 0;
  listening = false;
  all_release();
  pullups_off();
  delayMicroseconds(20);

  // With the pull-ups on and both lines released, both nodes should read high
  // unless something is actively holding the bus low.  Do not refuse on a low
  // reading (a powered controller may briefly drive the lines); just report it.
  pullups_on();
  delayMicroseconds(50);
  bool dm = line_read(PIN_DM);
  bool dp = line_read(PIN_DP);
  // Leave the pull-ups ON; the keying loop starts from pulled-up, released
  // lines and then drives clock/data low as needed.

  if (Serial) {
    Serial.print(F("\nline check with pull-ups: D- "));
    Serial.print(dm ? F("high") : F("LOW"));
    Serial.print(F(", D+ "));
    Serial.println(dp ? F("high") : F("LOW"));
    Serial.println(F("keying: sending 0x16EF; reset or power-cycle the controller now"));
  }

  keying = true;
  high_windows = 0;
  if (Serial) {
    Serial.print(F("mode: "));
    Serial.println(MODES[mode].name);
  }
}

// One key, MSB first: data changes while clock is low, rising edge samples.
static void send_key(const Mode &m) {
  for (int i = 15; i >= 0; i--) {
    if ((USB_KEY >> i) & 1u) line_release(m.dat);
    else line_low(m.dat);
    delayMicroseconds(m.half_us);
    line_release(m.clk);           // clock high via pull-up
    delayMicroseconds(m.half_us);
    line_low(m.clk);
  }
}

// After a key: keep clock low, release data, and sample the data line for
// ~90 us.  A powered listening chip leaves data high; an ACK pulls it low.
static Sense sense_data(const Mode &m) {
  line_release(m.dat);
  delayMicroseconds(8);
  int lows = 0, highs = 0;
  for (int n = 0; n < 12; n++) {
    if (line_read(m.dat)) highs++;
    else lows++;
    delayMicroseconds(10);
  }
  if (highs == 12) return S_HIGH;
  // An ACK can start part-way through the sample window; let confirm_both_low
  // decide if the low was real.  Ignore a single stale sample right after
  // release.
  if (lows >= 2) return S_LOW;
  return S_MIXED;
}

// Seen data low after a key.  Release both lines, keep the pull-ups on, and
// check that *both* D+ and D- stay low for ACK_CONFIRM_US.  A real ACK pulls
// both lines low; a single stuck line or noise fails here.
static bool confirm_both_low(const Mode &m) {
  line_release(m.dat);
  line_release(m.clk);
  delayMicroseconds(8);
  uint32_t t0 = now_us();
  while ((uint32_t)(now_us() - t0) < ACK_CONFIRM_US) {
    if (line_read(PIN_DM) || line_read(PIN_DP)) return false;
    delayMicroseconds(5);
  }
  return true;
}

// Wait for the chip's own D+ pull-up to appear after the ACK ends.  This is
// also what rejects a host port reset: that holds both lines low for >=10 ms,
// so D+ will not rise within SOF_DETECT_US.
static bool wait_for_dp_up() {
  uint32_t t0 = now_us();
  while ((uint32_t)(now_us() - t0) < SOF_DETECT_US) {
    if (line_read(PIN_DP)) return true;
    delayMicroseconds(5);
  }
  return false;
}

static void acknowledged(const Mode &m) {
  all_release();
  pullups_off();
  digitalWrite(LED_BUILTIN, HIGH);
  keying = false;
  Serial.print(F("\nACK received (mode: "));
  Serial.print(m.name);
  Serial.println(F(", both lines low, then D+ rose)."));
  Serial.println(F("This board is off the bus; the PC should see 4c4a:2342 now."));
  Serial.println(F("On CPC: run jl-uboot-tool write with your image."));
  Serial.println(F("Send 'r' to key again."));
}

static void start_listening() {
  keying = false;
  listening = true;
  all_release();
  pullups_off();
  digitalWrite(LED_BUILTIN, LOW);
  Serial.println(F("\nlistening: lines released; printing D+/D- changes ('r' to key again)"));
}

static void listen_step() {
  static uint8_t lv_dp = 2, lv_dm = 2;
  static uint32_t since = 0;
  bool dp = line_read(PIN_DP);
  bool dm = line_read(PIN_DM);
  if (dp != lv_dp) {
    uint32_t now = millis();
    if (lv_dp == 2) Serial.print(F("  D+ -> "));
    else Serial.print(F("  D+ changed -> "));
    Serial.print(dp ? F("high") : F("low"));
    if (lv_dp != 2) {
      Serial.print(F(" (after "));
      Serial.print(now - since);
      Serial.print(F(" ms)"));
    }
    Serial.println();
    lv_dp = dp;
    since = now;
  }
  if (dm != lv_dm) {
    uint32_t now = millis();
    if (lv_dm == 2) Serial.print(F("  D- -> "));
    else Serial.print(F("  D- changed -> "));
    Serial.print(dm ? F("high") : F("low"));
    if (lv_dm != 2) {
      Serial.print(F(" (after "));
      Serial.print(now - since);
      Serial.print(F(" ms)"));
    }
    Serial.println();
    lv_dm = dm;
    since = now;
  }
}

static void handle_serial() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\r' || c == '\n') continue;
    if (c == 'r' || c == 'R') {
      start_keying();
    } else if (c == 'l' || c == 'L') {
      start_listening();
    } else if (c >= '1' && c < '1' + NMODES) {
      locked = true;
      mode = c - '1';
      start_keying();
    } else if (c == 'a' || c == 'A') {
      locked = false;
      mode = 0;
      start_keying();
    }
  }
}

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);
  tap_pins_init();
  Serial.begin(115200);
  delay(50);
  Serial.println(F("\nusbkey_pico: BR23 USB_KEY injector (0x16EF)"));
  start_keying();
}

void loop() {
  handle_serial();
  if (listening) {
    listen_step();
    delay(1);
    return;
  }
  if (!keying) {
    delay(10);
    return;
  }

  const Mode &m = MODES[mode];

  for (int w = 0; w < WORDS_PER_BURST; w++) {
    // Each word starts from both lines low and pull-ups on.
    line_low(m.clk);
    line_low(m.dat);
    delayMicroseconds(m.half_us);

    send_key(m);
    Sense s = sense_data(m);
    if (s == S_HIGH) {
      high_windows++;
    } else if (s == S_LOW && high_windows >= 3) {
      // Only after the line has been seen high: an unpowered chip can read low
      // through its protection diodes and must not look like an ACK.
      if (confirm_both_low(m)) {
        // Both lines low for ~500 us: that is an ACK (or a host port reset).
        // Remove our pull-ups immediately so the host sees a clean SE0 while
        // the chip finishes its 1-2 ms ACK.  Then watch for the chip's own D+
        // pull-up, which the ROM enables for its SOF check.
        all_release();
        pullups_off();
        if (wait_for_dp_up()) {
          acknowledged(m);
          return;
        }
        Serial.println(F("\nboth lines low, but D+ never rose: not an ACK (host reset?). Re-arming."));
        high_windows = 0;
        start_keying();
        return;
      }
      // Clock or data came back high during confirm: not a real ACK.
      high_windows = 0;
    }
  }

  if (!locked) {
    mode = (mode + 1) % NMODES;
  }

  if (millis() - last_report > 2000 && Serial && Serial.availableForWrite() > 64) {
    last_report = millis();
    Serial.print(F("keying... line seen high in "));
    Serial.print(high_windows);
    Serial.print(F(" windows, mode: "));
    Serial.println(m.name);
  }
}
