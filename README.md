# Yolochka Remastered

36-key ZMK keyboard with two LED groups.

| Group | LEDs | Pin | Config |
|---|---|---|---|
| Underglow | 36 | P0.06 (`spi3`) | ZMK's own `rgb_ug` options |
| Status | 5 | P0.08 (`spi1`, SCK P0.09) | `ZMK_STATUS_LEDS` |

SCK must be routed: SPIM1 will not clock WS2812 data out of it otherwise.

## Configuration options

Set in `config/yolochka_remastered.conf`.

| Option | Default | Meaning |
|---|---|---|
| `ZMK_STATUS_LEDS` | `y` | Enables the status group |
| `ZMK_STATUS_LEDS_GARLAND_COLOURS` | `FF0000,00FF80,0000FF,00FFFF,00FF00` | 1–16 `RRGGBB` values, comma/space separated. Invalid input falls back to the default |
| `ZMK_STATUS_LEDS_GARLAND_BRIGHTNESS` | `45` | 1–100, percentage of each palette colour |
| `ZMK_STATUS_LEDS_GARLAND_STEP_MS` | `500` | 50–10000, ms each colour is held before shifting |

Colours are solid and step, never blended. Through the turquoise case green and blue pass while red dulls, so orange reads green, purple blue and white cyan. Set your own list for another case.

## Lighting scheme

Dark by default. Status events flash over it and then it returns to whatever mode is active.

**Bluetooth profile** — all lit LEDs blue, `0.1 s` on / `0.1 s` off.

| Profile | LEDs |
|---|---|
| 1 | 1 |
| 2 | 3, 4 |
| 3 | 1, 2, 5 |
| 4 | 2, 3, 4, 5 |
| 5+ | all five |

Selecting blinks twice, `&bt_clear` twice, `&bt_clear_all` four times all five. Built for three profiles; 4 and 5 are for builds that pair more.

**Layer** — amber (dim green through the case), lit while the key is held, off on release. Only the highest held layer is drawn.

| Layer | LEDs |
|---|---|
| 1 | 2, 5 |
| 2 | 3 |
| 3 | 4 |
| 4 | 3, 4 |
| 5 | control layer, runs the glow instead |

**Battery** — bar of `1.5 s`, showing which LEDs light rather than how many.

| Level | LEDs | Colour |
|---|---|---|
| 80–100% | 1, 2, 3, 4, 5 (all) | green |
| 60–79% | 2, 3, 4, 5 | green |
| 40–59% | 1, 2, 5 | orange |
| 20–39% | 3, 4 | orange |
| 0–19% | 1 | red |

On demand with `&batt_status` only — a report never lights the strip: the level comes from voltage, which sags with the radio and the LEDs, so periodic reports used to wobble across 5% boundaries and flash the strip at random. Below 20% blinks once per 10 min; below 10% double-blinks once per min.

**Garland** — the palette shifted one LED along the group every `GARLAND_STEP_MS`, all five lit. Toggled with `&status_leds_garland`.

**Glow** — all five the same colour, one hue at 72°/s, blinking `0.25 s` on / `0.25 s` off. Runs while the control layer is held and outranks everything; all five matching is what separates it from the garland.

### Control layer (KBCTRL)

Reached by pressing **two middle thumbs, then two inner thumbs**: the middle pair holds `&mo 1` (Upper), where those same keys become `&mo 4`, so the inner pair fires the `go-settings` combo (`&to 5`).

| Key | Action |
|---|---|
| `&batt_status` | show battery now |
| `&bt_status` | show current profile now |
| `&status_leds_garland` | toggle garland, saved across restarts |

## Tests

```sh
sh status_leds/tests/run.sh
```

Host-side, no hardware needed. Covers every mask, blink count, battery band and mode fallback.
