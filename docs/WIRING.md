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
                    20  5V   (leave open)           GND     20 ◄── common GND (from supply -)

                           [OTG USB]   [TTL USB] ◄── PC (COM4): power + flashing + log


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
      ●──────┼────────────────────────────────────●      │        ● = joint
      │      ●───────────────────────────────────────────●
      │      │
      │      ●──────────────► ESP32 GND (right header pin 20)   <- common ground!
      │      │
  ┌───┴──────┴───┐
  │   +      -   │
  │  5 V supply  │
  │   >= 1 A     │
  └──────────────┘
```

## Rules

- **Common ground is mandatory**: the minus of the 5 V motor supply must be connected
  to an ESP32 `GND` pin, otherwise the IN signals have no reference.
- **Do not power the motors from the ESP32's 5V/3V3 pins.** Two 28BYJ-48 draw about
  0.5 A together; use the separate supply.
- **Leave the ESP32 `5V` pin unconnected** while the board is powered over USB (no back-feeding).
- 3.3 V logic from the ESP32 is enough for the ULN2003 inputs; no level shifter needed.
- Keep GPIO43/44 free: they belong to the TTL (CH340) USB port used for flashing and the log.
- If an axis turns the wrong way, swap nothing: set `YAW_INVERT` / `PITCH_INVERT` in `config.h`.
- Power-on position = 0°. Centre the camera by hand (coils are released) before powering up.
