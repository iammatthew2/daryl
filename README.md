# Daryl

Daryl is an ESP-32 C6 ESP-NOW-linked remote control for Charles.

It has a rotary encoder, encoder push button, and 5 buttons.

The encoder triggers left-right movement of Charles.

## Encoder wiring (3-pin)
- Encoder LEFT pin -> GPIO19
- Encoder RIGHT pin -> GPIO20
- Encoder MIDDLE (common) -> GND
- Encoder push switch (optional) -> GPIO16 and GND (active-low with internal pull-up)

## Button actions
- Current hardware transport exposes 5 button bits plus encoder press.
- Current action mapping used by Charles:
- Button 1 (bit 0): set servo to 0 deg.
- Button 2 (bit 1): set servo to 45 deg.
- Button 3 (bit 2): set servo to 90 deg.
- Button 4 (bit 3): set servo to 135 deg.
- Button 5 (bit 4): toggle encoder step gain mode on Charles (FAST 13 / SLOW 5).

## Data contract

Daryl transmits a fixed-size packed binary payload over ESP-NOW.

Wire format:
- Endianness: little-endian (ESP32 native)
- Alignment: packed (no padding bytes)
- Total payload size: 16 bytes
- Transport: ESP-NOW unencrypted unicast
- Send policy: on state change, plus heartbeat every 1000 ms

Payload layout (`EspNowMessage`):

| Offset | Size | Type     | Field             | Description |
|--------|------|----------|-------------------|-------------|
| 0      | 4    | uint32_t | seq               | Monotonic sequence number, increments per send. |
| 4      | 4    | uint32_t | uptimeMs          | Sender millis at packet build time. |
| 8      | 4    | int32_t  | encoderPosition   | Absolute encoder count (signed). |
| 12     | 2    | int16_t  | encoderDelta      | Delta in detent steps since previous send. |
| 14     | 1    | uint8_t  | buttonsMask       | Bitmask of pressed buttons (active high in mask). |
| 15     | 1    | uint8_t  | encoderPressed    | 1 when encoder switch is pressed, else 0. |

`buttonsMask` bit mapping (current sender implementation):
- Bit 0: button on GPIO 2
- Bit 1: button on GPIO 21
- Bit 2: button on GPIO 22
- Bit 3: button on GPIO 23
- Bit 4: button on GPIO 5
- Bits 5-7: reserved (always 0)

Receiver contract for Charles:
- Reject packets where `len != 16`.
- Track `seq` to detect drops, duplicates, or reordering.
- Use `encoderDelta` for event-style movement; each unit is one detent step.
- Use `encoderPosition` for reconciliation/debug.
- Treat `buttonsMask` and `encoderPressed` as authoritative current state.
- Consider sender stale if no packet arrives for a chosen timeout (example: 3000-5000 ms).

Forward-compat guidance:
- Add a `version` field if payload schema changes are expected.
- Keep reserved bits cleared by sender and ignored by receiver.

Action mapping note:
- Semantic action mapping (blink, shutdown, automation 1/2, etc.) should be defined in Charles separately from transport fields, then mirrored in this README once finalized.
