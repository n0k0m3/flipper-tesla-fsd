# TSL6 feature code import

Source: tsl6-firmware `911bf5c`, `fw/src` and `fw/include`.
Made by `tools/tsl6-import.py`. Do not edit `vendor/` or `gen/` by hand.

Globals: 286 names in 3 regions, 3228 bytes. Names without a stock RAM address (functions or not used): 31.

Patches:
- `include/tsl6.h`: #include "ch32v20x.h"
- `m1/m1.h`: #include "ch32v20x.h"
- `m1/m1.h`: gpio_init_pin(GPIO_TypeDef *port,
- `m5/m5.h`: void memset(void *dst, uint32_t val, uint32_t len);
- `include/resident.h`: #define RESIDENT_SLOT(off) (*(void *const *)(0x40000u + (off)))
- `m3/m3.h`: register uint32_t a0_ __asm__("a0") = (uint32_t)(v);    \
- `m5/m5.h`: register uint32_t a0_ __asm__("a0") = (uint32_t)(v);     \
- `m1/epas.c`: c[10] = frame_checksum_last(c);
- `m8/tick.c`: r = uid_crc_ok();
- `m8/tick.c`: g_tick_on = (uint8_t)on;
- `m2/turn_signal.c`: r = tick_is_on();
- `m6/replies.c`: s->flags_c = tick_is_on();
- `m4/keys.c`: return tick_start((uint8_t)(tick_is_on() ^ 1), 1);
- `m7/button.c`: return tick_start((uint8_t)(tick_is_on() ^ 1), 1);
- `m4/keys.c`: if (key == 2) {
- `m7/ble_cmd.c`: block removed: `    /\* OTA commands need no password\. \*/\n.*?        link`
- `m7/ble_cmd.c`: block removed: `/\* AF: activation code.*?\n}\n`
- `m7/ble_cmd.c`: block removed: `    case 0xAF:\n        cmd_af_activate\(conn, data, len\);\`
- `m8/light.c`: `event_fire` in plain C (no pinned registers)
- `m1/main_helpers.c`: fixed_mode_get, turn_state_get, epas_torque_mode_get, bus_age_clear, bus_alive, range_edge, car_frames_seen, platform_get, frame_slot_copy, tick_is_on from `m1/main.c`
