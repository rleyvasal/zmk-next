/*
 * Copyright (c) 2020 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_combos

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/dlist.h>
#include <zephyr/sys/util.h>
#include <zephyr/kernel.h>

#include <drivers/behavior.h>

#include <zmk/behavior.h>
#include <zmk/combos.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/hid.h>
#include <zmk/matrix.h>
#include <zmk/keymap.h>
#include <zmk/virtual_key_position.h>
#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
#include <zmk/physical_layouts.h>
#include <zmk/runtime_config.h>
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) || IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#if CONFIG_ZMK_COMBO_MAX_KEYS_PER_COMBO > 0

#warning                                                                                           \
    "CONFIG_ZMK_COMBO_MAX_KEYS_PER_COMBO is deprecated, and is auto-calculated from the devicetree now."

#endif

#if CONFIG_ZMK_COMBO_MAX_COMBOS_PER_KEY > 0

#warning "CONFIG_ZMK_COMBO_MAX_COMBOS_PER_KEY is deprecated, and is auto-calculated."

#endif

#define COMBOS_KEYS_BYTE_ARRAY(node_id)                                                            \
    uint8_t _CONCAT(combo_prop_, node_id)[DT_PROP_LEN(node_id, key_positions)];

#define STATIC_MAX_COMBO_KEYS sizeof(union {DT_INST_FOREACH_CHILD(0, COMBOS_KEYS_BYTE_ARRAY)})

#define COMBO_ONE(n) +1

#define COMPILED_COMBO_COUNT (0 DT_INST_FOREACH_CHILD(0, COMBO_ONE))

#else

#define STATIC_MAX_COMBO_KEYS 1U
#define COMPILED_COMBO_COUNT 0U

#endif

#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
#define RUNTIME_MAX_COMBO_KEYS CONFIG_ZMK_RUNTIME_MAX_COMBO_KEYS
#define RUNTIME_COMBO_CAPACITY CONFIG_ZMK_RUNTIME_MAX_COMBOS
#else
#define RUNTIME_MAX_COMBO_KEYS 0U
#define RUNTIME_COMBO_CAPACITY 0U
#endif

#define MAX_COMBO_KEYS MAX(STATIC_MAX_COMBO_KEYS, RUNTIME_MAX_COMBO_KEYS)
#define COMBO_CAPACITY (COMPILED_COMBO_COUNT + RUNTIME_COMBO_CAPACITY)

struct combo_cfg {
    int32_t key_positions[MAX_COMBO_KEYS];
    int16_t key_position_len;
    int32_t require_prior_idle_ms;
    int32_t timeout_ms;
    uint32_t layer_mask;
    struct zmk_behavior_binding behavior;
    // if slow release is set, the combo releases when the last key is released.
    // otherwise, the combo releases when the first key is released.
    bool slow_release;
    bool runtime;
};

struct active_combo {
    uint16_t combo_idx;
    // key_positions_pressed is filled with key_positions when the combo is pressed.
    // The keys are removed from this array when they are released.
    // Once this array is empty, the behavior is released.
    uint16_t key_positions_pressed_count;
    struct zmk_position_state_changed_event key_positions_pressed[MAX_COMBO_KEYS];
    int16_t key_position_len;
    bool slow_release;
    bool runtime;
    struct zmk_behavior_binding behavior;
};

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define PROP_BIT_AT_IDX(n, prop, idx) BIT(DT_PROP_BY_IDX(n, prop, idx))

#define NODE_PROP_BITMASK(n, prop)                                                                 \
    COND_CODE_1(DT_NODE_HAS_PROP(n, prop),                                                         \
                (DT_FOREACH_PROP_ELEM_SEP(n, prop, PROP_BIT_AT_IDX, (|))), (0))

#define GET_KEY_POSITION_MASK_PORTION(idx, n) ((NODE_PROP_BITMASK(n, key_positions) >> idx) & 0xFF)

#define COMBO_INST(n, positions)                                                                   \
    COND_CODE_1(IS_EQ(DT_PROP_LEN(n, key_positions), positions),                                   \
                (                                                                                  \
                    {                                                                              \
                        .timeout_ms = DT_PROP(n, timeout_ms),                                      \
                        .require_prior_idle_ms = DT_PROP(n, require_prior_idle_ms),                \
                        .key_positions = DT_PROP(n, key_positions),                                \
                        .key_position_len = DT_PROP_LEN(n, key_positions),                         \
                        .behavior = ZMK_KEYMAP_EXTRACT_BINDING(0, n),                              \
                        .slow_release = DT_PROP(n, slow_release),                                  \
                        .layer_mask = NODE_PROP_BITMASK(n, layers),                                \
                    }, ),                                                                          \
                ())

#define COMBO_CONFIGS_WITH_MATCHING_POSITIONS_LEN(positions, _ignore)                              \
    DT_INST_FOREACH_CHILD_VARGS(0, COMBO_INST, positions)

// We do some magic here to generate the `combos` array by "key position length", looping
// by key position length and on each iteration, only include entries where the `key-positions`
// length matches.
// Doing so allows our bitmasks to be "shorted key positions list first" when searching for matches.
// `20` is chosen as a reasonable limit, since the theoretical maximum number of keys you might
// reasonably press simultaneously with 10 fingers is 20 keys, two keys per finger.
static const struct combo_cfg compiled_combos[] = {
    LISTIFY(20, COMBO_CONFIGS_WITH_MATCHING_POSITIONS_LEN, (), 0)};
#else
static const struct combo_cfg compiled_combos[1] = {};
#endif

static struct combo_cfg combos[COMBO_CAPACITY];

size_t zmk_combo_compiled_count(void) { return COMPILED_COMBO_COUNT; }

int zmk_combo_compiled_get(size_t index, struct zmk_combo_compiled_info *info) {
    if (!info) {
        return -EINVAL;
    }
    if (index >= COMPILED_COMBO_COUNT) {
        return -ENOENT;
    }

    const struct combo_cfg *compiled = &compiled_combos[index];

    *info = (struct zmk_combo_compiled_info){
        .key_positions = compiled->key_positions,
        .key_position_len = compiled->key_position_len,
        .timeout_ms = compiled->timeout_ms,
        .require_prior_idle_ms = compiled->require_prior_idle_ms,
        .layer_mask = compiled->layer_mask,
        .slow_release = compiled->slow_release,
        .behavior = compiled->behavior,
    };
    return 0;
}
static size_t combo_count;

// We need at least 4 bytes to avoid alignment issues
#define BYTES_FOR_COMBOS_MASK DIV_ROUND_UP(COMBO_CAPACITY, 32)

uint8_t pressed_keys_count = 0;
// set of keys pressed
struct zmk_position_state_changed_event pressed_keys[MAX_COMBO_KEYS] = {};
// the set of candidate combos based on the currently pressed_keys
uint32_t candidates[BYTES_FOR_COMBOS_MASK];
// the last candidate that was completely pressed
int16_t fully_pressed_combo = INT16_MAX;
// a lookup dict that maps a key position to all combos on that position
uint32_t combo_lookup[ZMK_KEYMAP_LEN][BYTES_FOR_COMBOS_MASK] = {};
// combos that have been activated and still have (some) keys pressed
// this array is always contiguous from 0.
struct active_combo active_combos[CONFIG_ZMK_COMBO_MAX_PRESSED_COMBOS] = {};
uint8_t active_combo_count = 0;

struct k_work_delayable timeout_task;
int64_t timeout_task_timeout_at;

// this keeps track of the last non-combo, non-mod key tap
int64_t last_tapped_timestamp = INT32_MIN;
// this keeps track of the last time a combo was pressed
int64_t last_combo_timestamp = INT32_MIN;

static void store_last_tapped(int64_t timestamp) {
    if (timestamp > last_combo_timestamp) {
        last_tapped_timestamp = timestamp;
    }
}

// Store the combo key pointer in the combos array, one pointer for each key position
// The combos are sorted shortest-first, then by virtual-key-position.
static int initialize_combo(size_t index) {
    const struct combo_cfg *new_combo = &combos[index];

    for (size_t kp = 0; kp < new_combo->key_position_len; kp++) {
        sys_bitfield_set_bit((mem_addr_t)&combo_lookup[new_combo->key_positions[kp]], index);
    }

    return 0;
}

#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
static void clear_combo_lookup(size_t index) {
    for (size_t position = 0; position < ZMK_KEYMAP_LEN; position++) {
        sys_bitfield_clear_bit((mem_addr_t)&combo_lookup[position], index);
    }
}
#endif

#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
// Order-independent position-set equality: same length, and every compiled
// position has a match among the runtime combo's positions. Both sides are
// already in stock/devicetree position space, so no translation is needed
// here (unlike the runtime-combo insertion loop below, which converts into
// selected-layout space for the live combo table).
static bool combo_positions_suppressed_by(const int32_t *compiled_positions, int16_t compiled_len,
                                          const struct zmk_runtime_combo_slot *runtime_combo) {
    if (!runtime_combo || runtime_combo->key_count != (uint8_t)compiled_len) {
        return false;
    }

    for (int16_t i = 0; i < compiled_len; i++) {
        bool found = false;

        for (uint8_t j = 0; j < runtime_combo->key_count; j++) {
            if (compiled_positions[i] == (int32_t)runtime_combo->positions[j]) {
                found = true;
                break;
            }
        }

        if (!found) {
            return false;
        }
    }

    return true;
}

static bool compiled_combo_is_suppressed(const struct combo_cfg *compiled,
                                         size_t runtime_combo_count) {
    for (size_t runtime_index = 0; runtime_index < runtime_combo_count; runtime_index++) {
        const struct zmk_runtime_combo_slot *source =
            zmk_runtime_config_get_active_combo(runtime_index);

        if (source && source->output.kind == ZMK_RUNTIME_ACTION_SUPPRESS_COMPILED &&
            // A nonzero mask targets the same compiled-layer scope. Zero is
            // retained as a wildcard for all-layer and pre-layer-aware
            // suppression markers already persisted by older builds.
            (source->layer_mask == 0U || source->layer_mask == compiled->layer_mask) &&
            combo_positions_suppressed_by(compiled->key_positions, compiled->key_position_len,
                                          source)) {
            return true;
        }
    }

    return false;
}

void zmk_combo_runtime_config_refresh(void) {
    const uint32_t *selected_to_stock;
    size_t runtime_combo_count;
    int ret;

    for (size_t index = 0U; index < COMBO_CAPACITY; index++) {
        clear_combo_lookup(index);
    }

    memset(candidates, 0, sizeof(candidates));
    fully_pressed_combo = INT16_MAX;

    runtime_combo_count = zmk_runtime_config_get_active_combo_count();

    combo_count = 0;
    for (size_t compiled_index = 0; compiled_index < COMPILED_COMBO_COUNT; compiled_index++) {
        if (!compiled_combo_is_suppressed(&compiled_combos[compiled_index], runtime_combo_count)) {
            combos[combo_count++] = compiled_combos[compiled_index];
        }
    }

    ret = zmk_physical_layouts_get_selected_to_stock_position_map(&selected_to_stock);
    if (ret != ZMK_KEYMAP_LEN) {
        LOG_ERR("Unable to rebuild runtime combo positions (%d)", ret);
        return;
    }

    for (size_t runtime_index = 0; runtime_index < runtime_combo_count; runtime_index++) {
        const struct zmk_runtime_combo_slot *source =
            zmk_runtime_config_get_active_combo(runtime_index);
        struct combo_cfg destination = {.runtime = true};
        bool valid = source != NULL;

        // A suppression marker is a directive consumed above, not a live
        // combo - it has no real behavior and must not be inserted here.
        if (source && source->output.kind == ZMK_RUNTIME_ACTION_SUPPRESS_COMPILED) {
            continue;
        }

        if (!source || combo_count >= COMBO_CAPACITY ||
            zmk_runtime_config_action_ref_to_binding(&source->output, &destination.behavior) != 0) {
            LOG_ERR("Unable to activate runtime combo %u", source ? source->id : 0U);
            continue;
        }

        destination.key_position_len = source->key_count;
        destination.timeout_ms = (int32_t)source->timeout_ms;
        destination.require_prior_idle_ms = (int32_t)source->require_prior_idle_ms;
        destination.slow_release = source->slow_release;
        destination.layer_mask = source->layer_mask;
        for (size_t key_index = 0; key_index < source->key_count; key_index++) {
            bool found = false;

            for (size_t selected_position = 0; selected_position < ZMK_KEYMAP_LEN;
                 selected_position++) {
                if (selected_to_stock[selected_position] == source->positions[key_index]) {
                    destination.key_positions[key_index] = selected_position;
                    found = true;
                    break;
                }
            }

            if (!found) {
                valid = false;
                break;
            }
        }

        if (!valid) {
            LOG_ERR("Unable to map runtime combo %u to the selected layout", source->id);
            continue;
        }

        size_t insert_index = combo_count;

        /* The normal combo resolver expects shorter combos first. Preserve the
         * compiled order for equal lengths, then append runtime combos in
         * snapshot order. */
        while (insert_index > 0U &&
               combos[insert_index - 1U].key_position_len > destination.key_position_len) {
            combos[insert_index] = combos[insert_index - 1U];
            insert_index--;
        }
        combos[insert_index] = destination;
        combo_count++;
    }

    for (size_t index = 0U; index < combo_count; index++) {
        initialize_combo(index);
    }
}
#else
void zmk_combo_runtime_config_refresh(void) {}
#endif

static bool combo_active_on_layer(const struct combo_cfg *combo, uint8_t layer) {
    if (!combo->layer_mask) {
        return true;
    }

    return combo->layer_mask & BIT(layer);
}

static bool is_quick_tap(const struct combo_cfg *combo, int64_t timestamp) {
    return (last_tapped_timestamp + combo->require_prior_idle_ms) > timestamp;
}

static int setup_candidates_for_first_keypress(int32_t position, int64_t timestamp) {
    int number_of_combo_candidates = 0;
    uint8_t highest_active_layer = zmk_keymap_highest_layer_active();

    for (size_t i = 0; i < combo_count; i++) {
        if (sys_bitfield_test_bit((mem_addr_t)&combo_lookup[position], i)) {
            const struct combo_cfg *combo = &combos[i];
            if (combo_active_on_layer(combo, highest_active_layer) &&
                !is_quick_tap(combo, timestamp)) {
                sys_bitfield_set_bit((mem_addr_t)&candidates, i);
                number_of_combo_candidates++;
            }
            // LOG_DBG("combo timeout %d %d %d", position, i, candidates[i].timeout_at);
        }
    }

    return number_of_combo_candidates;
}

static inline uint8_t zero_one_or_more_bits(uint32_t field) {
    if (field == 0) {
        return 0;
    }
    if ((field & (field - 1)) == 0) {
        return 1;
    }
    return 2;
}

static int filter_candidates(int32_t position) {
    int matches = 0;
    for (int i = 0; i < BYTES_FOR_COMBOS_MASK; i++) {
        candidates[i] &= combo_lookup[position][i];
        if (matches < 2) {
            matches += zero_one_or_more_bits(candidates[i]);
        }
    }

    LOG_DBG("combo matches after filter %d", matches);
    return matches;
}

static int64_t first_candidate_timeout() {
    if (pressed_keys_count == 0) {
        return LONG_MAX;
    }

    int64_t first_timeout = LONG_MAX;
    for (size_t i = 0; i < combo_count; i++) {
        if (sys_bitfield_test_bit((mem_addr_t)&candidates, i)) {
            first_timeout = MIN(first_timeout, combos[i].timeout_ms);
        }
    }

    return pressed_keys[0].data.timestamp + first_timeout;
}

static inline bool candidate_is_completely_pressed(const struct combo_cfg *candidate) {
    // this code assumes set(pressed_keys) <= set(candidate->key_positions)
    // this invariant is enforced by filter_candidates
    // since events may have been reraised after clearing one or more slots at
    // the start of pressed_keys (see: release_pressed_keys), we have to check
    // that each key needed to trigger the combo was pressed, not just the last.
    return candidate->key_position_len == pressed_keys_count;
}

static int cleanup();

static int filter_timed_out_candidates(int64_t timestamp) {
    __ASSERT(pressed_keys_count > 0, "Searching for a candidate timeout with no keys pressed");

    int remaining_candidates = 0;
    for (size_t i = 0; i < combo_count; i++) {
        if (sys_bitfield_test_bit((mem_addr_t)&candidates, i)) {

            if (pressed_keys[0].data.timestamp + combos[i].timeout_ms > timestamp) {
                remaining_candidates++;
            } else {
                sys_bitfield_clear_bit((mem_addr_t)&candidates, i);
            }
        }
    }

    LOG_DBG(
        "after filtering out timed out combo candidates: remaining_candidates=%d timestamp=%lld",
        remaining_candidates, timestamp);

    return remaining_candidates;
}

static int capture_pressed_key(const struct zmk_position_state_changed *ev) {
    if (pressed_keys_count == MAX_COMBO_KEYS) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    pressed_keys[pressed_keys_count++] = copy_raised_zmk_position_state_changed(ev);
    return ZMK_EV_EVENT_CAPTURED;
}

const struct zmk_listener zmk_listener_combo;

static int release_pressed_keys() {
    uint8_t count = pressed_keys_count;
    pressed_keys_count = 0;
    for (int i = 0; i < count; i++) {
        struct zmk_position_state_changed_event *ev = &pressed_keys[i];
        if (i == 0) {
            LOG_DBG("combo: releasing position event %d", ev->data.position);
            ZMK_EVENT_RELEASE(*ev);
        } else {
            // reprocess events (see tests/combo/fully-overlapping-combos-3 for why this is needed)
            LOG_DBG("combo: reraising position event %d", ev->data.position);
            ZMK_EVENT_RAISE(*ev);
        }
    }

    return count;
}

static inline int press_combo_behavior(int combo_idx, const struct zmk_behavior_binding *binding,
                                       int32_t timestamp) {
    struct zmk_behavior_binding_event event = {
        .position = ZMK_VIRTUAL_KEY_POSITION_COMBO(combo_idx),
        .timestamp = timestamp,
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };

    last_combo_timestamp = timestamp;

    return zmk_behavior_invoke_binding(binding, event, true);
}

static inline int release_combo_behavior(int combo_idx, const struct zmk_behavior_binding *binding,
                                         int32_t timestamp) {
    struct zmk_behavior_binding_event event = {
        .position = ZMK_VIRTUAL_KEY_POSITION_COMBO(combo_idx),
        .timestamp = timestamp,
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };

    return zmk_behavior_invoke_binding(binding, event, false);
}

static void move_pressed_keys_to_active_combo(struct active_combo *active_combo) {

    int combo_length = MIN(pressed_keys_count, active_combo->key_position_len);
    for (int i = 0; i < combo_length; i++) {
        active_combo->key_positions_pressed[i] = pressed_keys[i];
    }
    active_combo->key_positions_pressed_count = combo_length;

    // move any other pressed keys up
    for (int i = 0; i + combo_length < pressed_keys_count; i++) {
        pressed_keys[i] = pressed_keys[i + combo_length];
    }

    pressed_keys_count -= combo_length;
}

static struct active_combo *store_active_combo(int32_t combo_idx) {
    for (int i = 0; i < CONFIG_ZMK_COMBO_MAX_PRESSED_COMBOS; i++) {
        if (active_combos[i].combo_idx == UINT16_MAX) {
            active_combos[i].combo_idx = combo_idx;
            active_combo_count++;
            return &active_combos[i];
        }
    }
    LOG_ERR("Unable to store combo; already %d active. Increase "
            "CONFIG_ZMK_COMBO_MAX_PRESSED_COMBOS",
            CONFIG_ZMK_COMBO_MAX_PRESSED_COMBOS);
    return NULL;
}

static void deactivate_combo(int active_combo_index);

static int acquire_runtime_combo_blocker(const struct combo_cfg *combo) {
#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
    return combo->runtime ? zmk_runtime_config_activation_blocker_acquire() : 0;
#else
    ARG_UNUSED(combo);
    return 0;
#endif
}

static void release_runtime_combo_blocker(const struct active_combo *combo) {
#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
    if (combo->runtime) {
        (void)zmk_runtime_config_activation_blocker_release();
    }
#else
    ARG_UNUSED(combo);
#endif
}

static void activate_combo(int combo_idx) {
    const struct combo_cfg *combo = &combos[combo_idx];
    struct active_combo *active_combo = store_active_combo(combo_idx);

    if (active_combo == NULL) {
        // unable to store combo
        release_pressed_keys();
        return;
    }

    if (acquire_runtime_combo_blocker(combo) != 0) {
        deactivate_combo(active_combo - active_combos);
        release_pressed_keys();
        return;
    }

    active_combo->key_position_len = combo->key_position_len;
    active_combo->slow_release = combo->slow_release;
    active_combo->runtime = combo->runtime;
    active_combo->behavior = combo->behavior;
    move_pressed_keys_to_active_combo(active_combo);
    press_combo_behavior(combo_idx, &active_combo->behavior,
                         active_combo->key_positions_pressed[0].data.timestamp);
}

static void deactivate_combo(int active_combo_index) {
    active_combo_count--;
    if (active_combo_index != active_combo_count) {
        memcpy(&active_combos[active_combo_index], &active_combos[active_combo_count],
               sizeof(struct active_combo));
    }
    active_combos[active_combo_count] = (struct active_combo){0};
    active_combos[active_combo_count].combo_idx = UINT16_MAX;
}

/* returns true if a key was released. */
static bool release_combo_key(int32_t position, int64_t timestamp) {
    for (int combo_idx = 0; combo_idx < active_combo_count; combo_idx++) {
        struct active_combo *active_combo = &active_combos[combo_idx];

        bool key_released = false;
        bool all_keys_pressed =
            active_combo->key_positions_pressed_count == active_combo->key_position_len;
        bool all_keys_released = true;
        for (int i = 0; i < active_combo->key_positions_pressed_count; i++) {
            if (key_released) {
                active_combo->key_positions_pressed[i - 1] = active_combo->key_positions_pressed[i];
                all_keys_released = false;
            } else if (active_combo->key_positions_pressed[i].data.position != position) {
                all_keys_released = false;
            } else { // position matches
                key_released = true;
            }
        }

        if (key_released) {
            active_combo->key_positions_pressed_count--;
            if ((active_combo->slow_release && all_keys_released) ||
                (!active_combo->slow_release && all_keys_pressed)) {
                release_combo_behavior(active_combo->combo_idx, &active_combo->behavior, timestamp);
            }
            if (all_keys_released) {
                release_runtime_combo_blocker(active_combo);
                deactivate_combo(combo_idx);
            }
            return true;
        }
    }
    return false;
}

static int cleanup() {
    k_work_cancel_delayable(&timeout_task);
    memset(candidates, 0, BYTES_FOR_COMBOS_MASK * sizeof(uint32_t));
    if (fully_pressed_combo != INT16_MAX) {
        activate_combo(fully_pressed_combo);
        fully_pressed_combo = INT16_MAX;
    }
    return release_pressed_keys();
}

static void update_timeout_task() {
    int64_t first_timeout = first_candidate_timeout();
    if (timeout_task_timeout_at == first_timeout) {
        return;
    }
    if (first_timeout == LLONG_MAX) {
        timeout_task_timeout_at = 0;
        k_work_cancel_delayable(&timeout_task);
        return;
    }
    if (k_work_reschedule(&timeout_task, K_MSEC(first_timeout - k_uptime_get())) >= 0) {
        timeout_task_timeout_at = first_timeout;
    }
}

static int position_state_down(const zmk_event_t *ev, struct zmk_position_state_changed *data) {
    int num_candidates;
    if (!pressed_keys_count) {
        num_candidates = setup_candidates_for_first_keypress(data->position, data->timestamp);
        if (num_candidates == 0) {
            return ZMK_EV_EVENT_BUBBLE;
        }
    } else {
        filter_timed_out_candidates(data->timestamp);
        num_candidates = filter_candidates(data->position);
    }

    LOG_DBG("combo: capturing position event %d", data->position);
    int ret = capture_pressed_key(data);
    update_timeout_task();

    if (num_candidates) {
        for (size_t i = 0; i < combo_count; i++) {
            if (sys_bitfield_test_bit((mem_addr_t)&candidates, i)) {
                const struct combo_cfg *candidate_combo = &combos[i];
                if (candidate_is_completely_pressed(candidate_combo)) {
                    fully_pressed_combo = i;
                    if (num_candidates == 1) {
                        cleanup();
                    }
                }

                return ret;
            }
        }
    } else {
        cleanup();
        return ret;
    }

    return -EINVAL;
}

static int position_state_up(const zmk_event_t *ev, struct zmk_position_state_changed *data) {
    int released_keys = cleanup();
    if (release_combo_key(data->position, data->timestamp)) {
        return ZMK_EV_EVENT_HANDLED;
    }
    if (released_keys > 1) {
        // The second and further key down events are re-raised. To preserve
        // correct order for e.g. hold-taps, reraise the key up event too.
        struct zmk_position_state_changed_event dupe_ev =
            copy_raised_zmk_position_state_changed(data);
        ZMK_EVENT_RAISE(dupe_ev);
        return ZMK_EV_EVENT_CAPTURED;
    }
    return ZMK_EV_EVENT_BUBBLE;
}

static void combo_timeout_handler(struct k_work *item) {
    if (timeout_task_timeout_at == 0 || k_uptime_get() < timeout_task_timeout_at) {
        // timer was cancelled or rescheduled.
        return;
    }
    if (filter_timed_out_candidates(timeout_task_timeout_at) == 0) {
        LOG_DBG("CLEANUP!");
        cleanup();
    }

    LOG_DBG("ABOUT TO UPDATE IN TIMEOUT");
    update_timeout_task();
}

static int position_state_changed_listener(const zmk_event_t *ev) {
    struct zmk_position_state_changed *data = as_zmk_position_state_changed(ev);
    if (data == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    if (data->state) { // keydown
        return position_state_down(ev, data);
    } else { // keyup
        return position_state_up(ev, data);
    }
}

static int keycode_state_changed_listener(const zmk_event_t *eh) {
    struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);
    if (ev->state && !is_mod(ev->usage_page, ev->keycode)) {
        store_last_tapped(ev->timestamp);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

int behavior_combo_listener(const zmk_event_t *eh) {
    if (as_zmk_position_state_changed(eh) != NULL) {
        return position_state_changed_listener(eh);
    } else if (as_zmk_keycode_state_changed(eh) != NULL) {
        return keycode_state_changed_listener(eh);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(combo, behavior_combo_listener);
ZMK_SUBSCRIPTION(combo, zmk_position_state_changed);
ZMK_SUBSCRIPTION(combo, zmk_keycode_state_changed);

static int combo_init(void) {
    for (size_t i = 0; i < CONFIG_ZMK_COMBO_MAX_PRESSED_COMBOS; i++) {
        active_combos[i].combo_idx = UINT16_MAX;
    }

    k_work_init_delayable(&timeout_task, combo_timeout_handler);
    LOG_WRN("Have %u compiled combos", (unsigned int)COMPILED_COMBO_COUNT);
#if IS_ENABLED(CONFIG_ZMK_RUNTIME_CONFIG)
    zmk_combo_runtime_config_refresh();
#else
    combo_count = COMPILED_COMBO_COUNT;
    memcpy(combos, compiled_combos, COMPILED_COMBO_COUNT * sizeof(combos[0]));
    for (size_t i = 0; i < combo_count; i++) {
        initialize_combo(i);
    }
#endif
    return 0;
}

SYS_INIT(combo_init, APPLICATION, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);

#endif
