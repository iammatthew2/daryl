# Daryl

Daryl is an ESP-32 C6 ESP-NOW-linked remote control for a client, Charles with a rotary encoder and 5 buttons.


## hardwware
- [Studio XIAO ESP32C6](https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/)
- [Rotary encoder](https://www.adafruit.com/product/377)
- [Proto board](https://www.adafruit.com/product/5588)
- [Tiny buttons](https://www.adafruit.com/product/3983)


## Encoder wiring (3-pin)
- Encoder LEFT pin -> GPIO19
- Encoder RIGHT pin -> GPIO20
- Encoder MIDDLE (common) -> GND
- Encoder push switch: disabled in current wiring/firmware

## Button actions
- The hardware transport exposes 5 button bits (bits 0-4) and an encoder press.
- Daryl publishes input state (bits and encoder values).
- The client defines what each bit means at runtime.

## Data contract

Daryl transmits a fixed-size packed binary payload over ESP-NOW.

Wire format:
- Endianness: little-endian (ESP32 native)
- Alignment: packed (no padding bytes)
- Total payload size: 16 bytes
- Transport: ESP-NOW unencrypted broadcast (FF:FF:FF:FF:FF:FF)
- Send policy: on state change, plus heartbeat every 1000 ms
- Sleep warning: a packet with `buttonsMask` bit 5 set (`0x20`) is sent 5 seconds before deep sleep

## Power management

Daryl enters deep sleep after 60 seconds of no button press or encoder movement.
A sleep-warning packet (`buttonsMask` bit 5 = `0x20`) is sent at 55 seconds idle.
Only the GPIO 2 button (bit 0) wakes from deep sleep; the chip reboots on wake.

Payload layout (`EspNowMessage`):

| Offset | Size | Type     | Field             | Description |
|--------|------|----------|-------------------|-------------|
| 0      | 4    | uint32_t | seq               | Monotonic sequence number, increments per send. |
| 4      | 4    | uint32_t | uptimeMs          | Sender millis at packet build time. |
| 8      | 4    | int32_t  | encoderPosition   | Absolute encoder count (signed). |
| 12     | 2    | int16_t  | encoderDelta      | Delta in detent steps since previous send. |
| 14     | 1    | uint8_t  | buttonsMask       | Bitmask of pressed buttons (active high in mask). |
| 15     | 1    | uint8_t  | encoderPressed    | Always 0 in current wiring/firmware. |

`buttonsMask` bit mapping:
- Bit 0: button on GPIO 2
- Bit 1: button on GPIO 21
- Bit 2: button on GPIO 22
- Bit 3: button on GPIO 23
- Bit 4: button on GPIO 16
- Bit 5: sleep warning (virtual — not a physical button)
- Bits 6-7: always 0

Receiver contract for Charles:
- Reject packets where `len != 16`.
- Track `seq` to detect drops, duplicates, or reordering.
- Use `encoderDelta` for event-style movement; each unit is one detent step.
- Use `encoderPosition` for reconciliation/debug.
- Treat `buttonsMask` and `encoderPressed` as authoritative current state.
- Consider sender stale if no packet arrives for a chosen timeout (example: 3000-5000 ms).
