# Wiring

Two 28BYJ-48 steppers on ULN2003 driver boards (X113647), driven by the
diymore ESP32-S3-WROOM CAM (N16R8). Pin numbers match `config.h`.

Board header positions below are counted from the top (antenna end), with the
camera facing you and the two USB-C ports at the bottom.

```
                         ESP32-S3-CAM (camera facing you, USB at bottom)

                        LEFT HEADER                 RIGHT HEADER
                     1  3V3                         GPIO43   1   (TTL TX, keep free)
                     2  RST                         GPIO44   2   (TTL RX, keep free)
                     3  GPIO4  (cam)      YAW IN1 ◄── GPIO1    3
                     4  GPIO5  (cam)      YAW IN2 ◄── GPIO2    4   (onboard LED flickers)
                     5  GPIO6  (cam)      YAW IN3 ◄── GPIO42   5
                     6  GPIO7  (cam)      YAW IN4 ◄── GPIO41   6
                     7  GPIO15 (cam)                GPIO40   7   (SD)
                     8  GPIO16 (cam)                GPIO39   8   (SD)
                     9  GPIO17 (cam)                GPIO38   9   (SD)
                    10  GPIO18 (cam)                GPIO37  10   (PSRAM)
                    11  GPIO8  (cam)                GPIO36  11   (PSRAM)
    PITCH IN4 ◄──   12  GPIO3                       GPIO35  12   (PSRAM)
                    13  GPIO46 (strap)              GPIO0   13   (BOOT)
                    14  GPIO9  (cam)                GPIO45  14   (strap)
                    15  GPIO10 (cam)                GPIO48  15   (WS2812)
                    16  GPIO11 (cam)    PITCH IN1 ◄── GPIO47  16
                    17  GPIO12 (cam)    PITCH IN2 ◄── GPIO21  17
                    18  GPIO13 (cam)                GPIO20  18   (USB D+)
    PITCH IN3 ◄──   19  GPIO14                      GPIO19  19   (USB D-)
                    20  5V  ──► ULN2003 +          GND     20 ──► ULN2003 -
                        (5 V out from USB)

                           [OTG USB]   [TTL USB] ◄═══ USB-C cable
                                                        ║
                                     ┌──────────────────╨───────────┐
                                     │ Power bank or phone charger  │
                                     │ 5 V, at least 2 A            │
                                     │ (PC/COM4 only for flashing)  │
                                     └──────────────────────────────┘

  ┌─────────────────────────┐                 ┌─────────────────────────┐
  │ ULN2003 board "YAW"     │                 │ ULN2003 board "PITCH"   │
  │                         │                 │                         │
  │  IN1 ◄── GPIO1          │                 │  IN1 ◄── GPIO47         │
  │  IN2 ◄── GPIO2          │                 │  IN2 ◄── GPIO21         │
  │  IN3 ◄── GPIO42         │                 │  IN3 ◄── GPIO14         │
  │  IN4 ◄── GPIO41         │                 │  IN4 ◄── GPIO3          │
  │  ON/OFF jumper: ON      │                 │  ON/OFF jumper: ON      │
  │                         │                 │                         │
  │  [5-pin JST] ═══════════╪══► 28BYJ-48     │  [5-pin JST] ═══════════╪══► 28BYJ-48
  │   +      -              │    yaw motor    │   +      -              │    pitch motor
  └───┬──────┬──────────────┘    (3:1 gear)   └───┬──────┬──────────────┘    (6:1 gear)
      │      │                                    │      │
      ●[+C1-]●     C1, C2: 470-1000 uF,           ●[+C2-]●     right at the
      │      │     >= 10 V electrolytic           │      │     ULN2003 power pins
      │      │     (stripe = minus!)              │      │
      ●──────┼────────────────────────────────────●      │        ● = joint
      │      ●───────────────────────────────────────────●
      │      │
      │      └────────► ESP32 GND  (right header pin 20)
      └───────────────► ESP32 5V   (left header pin 20)
```

## Rules

- **Power source: a power bank or phone charger with at least 2 A** into the TTL USB-C
  port (the same port used for flashing). Everything together draws up to about 1 A for
  short moments (ESP32 + camera + Wi-Fi 0.25-0.5 A, each moving motor about 0.24 A,
  idle motors 0 A because the coils are released).
- **A PC USB port is only for flashing and the log** (USB 2.0: 0.5 A, USB 3.0: 0.9 A). If
  both motors start while the camera streams, the voltage dips and the board resets
  (brownout: the serial log shows the boot banner again).
- **Motor power comes from the ESP32 `5V` pin** (left header pin 20), which carries the
  USB 5 V. Check it first: with USB plugged in it should read about 4.7-5 V.
- **One 470-1000 uF electrolytic capacitor (>= 10 V) per ULN2003 board**, across `+` and
  `-` right at the board. It buffers the current spikes when the coils switch, which
  keeps the 5 V stable and the camera image free of noise. Mind the polarity: the
  stripe marks minus.
- **Never connect a second supply to the `5V` pin while USB is plugged in** (it would
  feed back into the power bank / PC).
- **Common ground**: ULN2003 `-` goes to an ESP32 `GND` pin, otherwise the IN signals
  have no reference.
- **No 3xAA**: 3.6-4.5 V is too little for the board's 3.3 V regulator (brownouts) and
  leaves the motors weak after the ~1 V drop in the ULN2003. If you want AA cells, use
  4xNiMH (about 4.8 V), never 4x alkaline (6 V).
- Alternative: a separate 5 V supply (>= 1 A) for the ULN2003 boards. Then leave the
  ESP32 `5V` pin unconnected and only join the grounds.
- 3.3 V logic from the ESP32 is enough for the ULN2003 inputs; no level shifter needed.
- Keep GPIO43/44 free: they belong to the TTL (CH340) USB port used for flashing and the log.
- If an axis turns the wrong way, swap nothing: set `YAW_INVERT` / `PITCH_INVERT` in `config.h`.
- Power-on position = 0°. Centre the camera by hand (coils are released) before powering up.
