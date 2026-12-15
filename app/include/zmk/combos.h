/*
 * Copyright (c) 2020 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>

#include <zmk/behavior.h>

#define ZMK_COMBOS_UTIL_ONE(n) +1

#define ZMK_COMBOS_LEN                                                                             \
    COND_CODE_1(DT_HAS_COMPAT_STATUS_OKAY(zmk_combos),                                             \
                (0 DT_FOREACH_CHILD_STATUS_OKAY(DT_INST(0, zmk_combos), ZMK_COMBOS_UTIL_ONE)),     \
                (0))

/* Rebuilds the runtime-combo portion of the combo lookup table after a
 * Runtime Config generation becomes active. */
void zmk_combo_runtime_config_refresh(void);

/* A read-only view of one devicetree-compiled combo, for clients (such as the
 * Runtime Config RPC) that list the firmware's compiled combos. Key positions
 * are canonical stock positions. */
struct zmk_combo_compiled_info {
    const int32_t *key_positions;
    int16_t key_position_len;
    int32_t timeout_ms;
    int32_t require_prior_idle_ms;
    /* Bit N enables the combo on layer N. Zero means every layer. */
    uint32_t layer_mask;
    bool slow_release;
    struct zmk_behavior_binding behavior;
};

/* Number of combos compiled into the devicetree keymap. */
size_t zmk_combo_compiled_count(void);

/* Fills @p info for compiled combo @p index (in firmware order). Returns 0, or
 * -EINVAL for a NULL @p info and -ENOENT for an index past the end. */
int zmk_combo_compiled_get(size_t index, struct zmk_combo_compiled_info *info);
