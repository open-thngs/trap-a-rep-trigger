# BLE

NimBLE peripheral with the device name `RepTrap`. There is no app yet; a generic BLE tool such as
nRF Connect works. All values are bytes, not strings.

When BLE is available is described in [Field mode and service mode](operation.md#field-mode-and-service-mode).

## Service `0x7017`

| Characteristic | Access | Format |
|---|---|---|
| `0x7018` command | write | 1 byte: `0` trigger, `1` calibrate (with countdown), `2` BLE off, `5` restart and setup, `6` walk test |
| `0x701C` status | read, notify | 20 bytes, see below |
| `0x701D` config | read, write | sequence of `[id, value_hi, value_lo]`; the value is a u16, big endian |
| `0x701E` time | read, write | Unix time (UTC), u32 little endian. Writing sets the device clock. |

Status layout:

```
state, kind1, kind2, kind3, kind4, accepted (u16 LE), rejected (u16 LE), temperature °C (int8),
sensor events (u32 LE), animals (u32 LE), mode, active sensor mask
```

- `state`: `0` ready, `1` calibrating, `2` series, `3` walk test.
- `kind`: `0` none, `1` ground, `2` open, `3` edge, `4` unstable, `5` blocked.

The config IDs (`A0`–`BC`) are listed in the BLE column of [Configuration](configuration.md).
For example, `[0xA7, 0x00, 0x02]` sets `confirm_count` to 2.
