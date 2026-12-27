/**
 * @file kbd.c
 * @brief Process macro-pad input and classify key presses.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/device.h>
#include <zephyr/input/input.h>
#include <zephyr/sys/clock.h>
#include "app_config.h"
#include "hid/hid.h"
#include "keymap/keymap.h"
#include "kbd/kbd.h"
#include "ble/ble.h"
#include "dfu/dfu.h"

LOG_MODULE_REGISTER(kbd, LOG_LEVEL_DBG);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

#define PRV_KBD_THREAD_STACK_SIZE_BYTES     (2048U) // KBD thread stack size
#define PRV_KBD_THREAD_PRIORITY             (9U)    // KBD thread priority

/* Wake-up period of the KBD thread while a key waits for a second press */
#define PRV_KBD_POLL_MS                     (10U)

/* Maximum time from release to accept a second press */
#define PRV_KBD_DOUBLE_PRESS_TIMEOUT_MS     (180U)

/* Minimum held time for a long press */
#define PRV_KBD_LONG_PRESS_TIMEOUT_MS       (2500U)

/* Maximum time to acquire the keymap mutex while retrieving a HID report */
#define PRV_KBD_GET_HID_REPORT_TIMEOUT_MS   (10U)

/* Maximum number of raw key events queued for the KBD thread */
#define PRV_KBD_RAW_EVENT_MSGQ_MAX_EVENTS   (20U)

/* ========================================================================== */
/* Private Type Definitions                                                   */
/* ========================================================================== */

/**
 * @brief Press types reported by the KBD module.
 */
typedef enum e_press_type
{
    KBD_NORMAL_PRESS,   // Short press with no second press within the double-press timeout
    KBD_DOUBLE_PRESS,   // Second press arrived within the timeout after release
    KBD_LONG_PRESS,     // Held for at least PRV_KBD_LONG_PRESS_TIMEOUT_MS
} e_press_type_t;

/**
 * @brief State of one key in press type detection.
 */
typedef enum e_press_state
{
    KBD_STATE_IDLE,                 // No press in progress
    KBD_STATE_HELD,                 // Key is pressed, waiting for release
    KBD_STATE_WAITING_SECOND_PRESS, // Key was released and awaits a second press until timeout
} e_press_state_t;

/**
 * @brief Raw key event passed from the input callback to the KBD thread.
 */
typedef struct st_kbd_raw_event
{
    uint8_t key_id;         // Key ID
    bool    pressed;        // true on press, false on release
    int64_t timestamp_ms;   // Uptime at the moment the callback received the event
} st_kbd_raw_event_t;

/**
 * @brief Press-detection state for one key, accessed only by the KBD thread.
 */
typedef struct st_key_ctx
{
    int64_t         press_time_ms;      // Uptime of the last press
    int64_t         release_time_ms;    // Uptime of the last release
    e_press_state_t press_state;        // Current press state
} st_key_ctx_t;

/**
 * @brief Key ID and detected press type.
 */
typedef struct st_kbd_press_event
{
    uint8_t        key_id;      // Key ID
    e_press_type_t press_type;  // Detected press type
} st_kbd_press_event_t;

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static uint8_t key_code_to_key_id(const uint16_t key_code);
static void kbd_input_callback(struct input_event * p_event, void * p_user_data);
static void kbd_long_press_handler(const uint8_t key_id);
static void kbd_normal_press_handler(const uint8_t key_id);
static void kbd_emit_press_event(const uint8_t key_id, const e_press_type_t press_type);
static bool kbd_has_pending_double_press(void);
static void kbd_handle_expired_double_press(const int64_t now_ms);
static void kbd_handle_raw_event(const st_kbd_raw_event_t * p_raw_event);
static void kbd_thread(void * p1, void * p2, void * p3);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* Register the input callback for the keymap device */
INPUT_CALLBACK_DEFINE(
    DEVICE_DT_GET(DT_NODELABEL(kbd_keymap)),
    kbd_input_callback,
    NULL
);

/* Message queue for raw key events processed by kbd_thread */
K_MSGQ_DEFINE(
    s_kbd_raw_event_msgq,
    sizeof(st_kbd_raw_event_t),
    PRV_KBD_RAW_EVENT_MSGQ_MAX_EVENTS,
    1
);

/* Configure and start the KBD processing thread */
K_THREAD_DEFINE(
    s_kbd_thread_id,
    PRV_KBD_THREAD_STACK_SIZE_BYTES,
    kbd_thread,
    NULL, NULL, NULL,
    PRV_KBD_THREAD_PRIORITY,
    0,
    0
);

/* Store the press-detection state for each key */
static st_key_ctx_t s_key_ctx[APP_MACRO_PAD_KEY_COUNT] = {0};

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Convert a Zephyr input key code to an application key ID.
 *
 * @param key_code Input event code reported by the keyboard matrix
 *                 (INPUT_BTN_0 to INPUT_BTN_8).
 * @return Key ID from APP_KEY_ID_0 to APP_KEY_ID_8;
 *         APP_KEY_ID_INVALID if the code is outside the supported range.
 */
static uint8_t key_code_to_key_id(const uint16_t key_code)
{
    uint8_t key_id = APP_KEY_ID_INVALID;

    switch (key_code)
    {
        case INPUT_BTN_0:
            key_id = APP_KEY_ID_0;
            break;

        case INPUT_BTN_1:
            key_id = APP_KEY_ID_1;
            break;

        case INPUT_BTN_2:
            key_id = APP_KEY_ID_2;
            break;

        case INPUT_BTN_3:
            key_id = APP_KEY_ID_3;
            break;

        case INPUT_BTN_4:
            key_id = APP_KEY_ID_4;
            break;

        case INPUT_BTN_5:
            key_id = APP_KEY_ID_5;
            break;

        case INPUT_BTN_6:
            key_id = APP_KEY_ID_6;
            break;

        case INPUT_BTN_7:
            key_id = APP_KEY_ID_7;
            break;

        case INPUT_BTN_8:
            key_id = APP_KEY_ID_8;
            break;

        default:
            break;
    }

    return key_id;
}

/**
 * @brief Dispatch input events reported by the keymap device.
 *
 * Runs in the Zephyr input thread (CONFIG_INPUT_MODE_THREAD=y), not in ISR
 * context, so ISR-safe-only restrictions do not apply. The thread is shared
 * by all input callbacks, so do not block for long.
 *
 * @param p_event Pointer to the input event from the keymap device.
 * @param p_user_data Pointer to the user data given at callback registration.
 */
static void kbd_input_callback(struct input_event * p_event, void * p_user_data)
{
    ARG_UNUSED(p_user_data);

    if ((NULL == p_event) || (INPUT_EV_KEY != p_event->type))
    {
        return;
    }

    const uint8_t key_id = key_code_to_key_id(p_event->code);

    if (APP_KEY_ID_INVALID == key_id)
    {
        LOG_WRN("unsupported key code 0x%x", p_event->code);
        return;
    }

    /*
     * Timestamp the event here so message queue delay cannot distort press
     * timing.
     */
    const st_kbd_raw_event_t raw_event =
    {
        .key_id       = key_id,
        .pressed      = (0 != p_event->value),
        .timestamp_ms = k_uptime_get()
    };

    /*
     * Do not block the shared input thread when the raw-event message queue is
     * full.
     */
    int ret = k_msgq_put(&s_kbd_raw_event_msgq, &raw_event, K_NO_WAIT);

    if (0 != ret)
    {
        LOG_WRN("#%u %s event dropped, message queue put failed (%d)",
                key_id,
                (true == raw_event.pressed) ? "press" : "release",
                ret);
    }
}

/**
 * @brief Handle a long press event.
 *
 * Only the function key (APP_KEY_ID_FUNCTION) is handled; long presses on
 * any other key are ignored.
 *
 * When BLE is the active HID transport, this requests removal of the
 * current bond. Long press is not yet supported when USB is the active
 * transport, so the event is ignored in that case.
 *
 * @param key_id ID of the key that was long-pressed.
 */
static void kbd_long_press_handler(const uint8_t key_id)
{
    if (key_id >= APP_MACRO_PAD_KEY_COUNT)
    {
        LOG_ERR("Invalid key ID (key id %u)", key_id);
        return;
    }

    if (APP_KEY_ID_FUNCTION != key_id)
    {
        LOG_DBG("Long press ignored: key %u is not the function key", key_id);
        return;
    }

    const uint8_t current_hid_transport = hid_get_current_transport();

    switch (current_hid_transport)
    {
        case HID_TRANSPORT_BLE:
        {
            int ret = ble_unpair();

            if (0 != ret)
            {
                LOG_ERR("Failed to request BLE unpair (err %d)", ret);
            }
            break;
        }

        default:
            break;
    }
}

/**
 * @brief Handle a normal press event.
 *
 * Fetch the HID input report mapped to the pressed key and send it to the
 * host. If either step fails, the error is logged and the press is dropped;
 * no retry is attempted.
 *
 * @param key_id ID of the key that was pressed.
 */
static void kbd_normal_press_handler(const uint8_t key_id)
{
    st_hid_input_report_t report = {0};

    int ret = get_hid_report(key_id, PRV_KBD_GET_HID_REPORT_TIMEOUT_MS, &report);

    if (0 != ret)
    {
        LOG_ERR("Get HID report failed for key #%u (err %d)", key_id, ret);
        return;
    }

    ret = hid_send_report(report);

    if (0 != ret)
    {
        LOG_ERR("Send HID report failed for key #%u (err %d)", key_id, ret);
    }
}

/**
 * @brief Dispatch a detected key press event.
 *
 * @param key_id ID of the key whose press type was detected.
 * @param press_type Detected type of press.
 */
static void kbd_emit_press_event(const uint8_t key_id, const e_press_type_t press_type)
{
    LOG_DBG("#%u %s press",
            key_id,
            (KBD_NORMAL_PRESS == press_type) ? "normal" :
            (KBD_DOUBLE_PRESS == press_type) ? "double" : "long");

    switch (press_type)
    {
        case KBD_NORMAL_PRESS:
            kbd_normal_press_handler(key_id);
            break;

        case KBD_DOUBLE_PRESS:
            break;

        case KBD_LONG_PRESS:
            kbd_long_press_handler(key_id);
            break;

        default:
            break;
    }
}

/**
 * @brief Check whether any key is waiting for a second press.
 *
 * @return true if at least one key is waiting for a second press.
 * @return false if no key is waiting for a second press.
 */
static bool kbd_has_pending_double_press(void)
{
    for (uint8_t key_id = 0; key_id < APP_MACRO_PAD_KEY_COUNT; key_id++)
    {
        if (KBD_STATE_WAITING_SECOND_PRESS == s_key_ctx[key_id].press_state)
        {
            return true;
        }
    }

    return false;
}

/**
 * @brief Handle keys whose double-press timeout has elapsed.
 *
 * For each key waiting for a second press, compare the time since release with
 * the timeout. If it is greater, return the key to IDLE and emit a normal press
 * event.
 *
 * @param now_ms Current uptime in milliseconds.
 */
static void kbd_handle_expired_double_press(const int64_t now_ms)
{
    for (uint8_t key_id = 0U; key_id < APP_MACRO_PAD_KEY_COUNT; key_id++)
    {
        if (KBD_STATE_WAITING_SECOND_PRESS == s_key_ctx[key_id].press_state)
        {
            const int64_t elapsed_ms = now_ms - s_key_ctx[key_id].release_time_ms;

            /* A second press at the timeout limit still counts as a double press */
            if (elapsed_ms > (int64_t)PRV_KBD_DOUBLE_PRESS_TIMEOUT_MS)
            {
                s_key_ctx[key_id].press_state = KBD_STATE_IDLE;

                kbd_emit_press_event(key_id, KBD_NORMAL_PRESS);
            }
        }
    }
}

/**
 * @brief Update one key's press-detection state from a raw event.
 *
 * @param p_raw_event Pointer to the raw key event to process.
 */
static void kbd_handle_raw_event(const st_kbd_raw_event_t * p_raw_event)
{
    if (p_raw_event->key_id >= APP_MACRO_PAD_KEY_COUNT)
    {
        return;
    }

    st_key_ctx_t * p_key_ctx = &s_key_ctx[p_raw_event->key_id];

    switch (p_key_ctx->press_state)
    {
        case KBD_STATE_IDLE:
        {
            /* IDLE has no active press or pending second-press decision */
            if (true == p_raw_event->pressed)
            {
                p_key_ctx->press_time_ms = p_raw_event->timestamp_ms;
                p_key_ctx->press_state   = KBD_STATE_HELD;
            }
            break;
        }

        case KBD_STATE_HELD:
        {
            /* HELD means a press is active and its duration is being measured */
            if (true == p_raw_event->pressed)
            {
                /* Assume its release was lost and restart the press timer */
                p_key_ctx->press_time_ms = p_raw_event->timestamp_ms;
            }
            else
            {
                /* Measure long-press duration from press to release */
                const int64_t held_ms = p_raw_event->timestamp_ms - p_key_ctx->press_time_ms;

                if (held_ms >= (int64_t)PRV_KBD_LONG_PRESS_TIMEOUT_MS)
                {
                    p_key_ctx->press_state = KBD_STATE_IDLE;
                    kbd_emit_press_event(p_raw_event->key_id, KBD_LONG_PRESS);
                }
                else
                {
                    p_key_ctx->release_time_ms = p_raw_event->timestamp_ms;
                    p_key_ctx->press_state     = KBD_STATE_WAITING_SECOND_PRESS;
                }
            }
            break;
        }

        case KBD_STATE_WAITING_SECOND_PRESS:
        {
            /* After a short press is released, wait here for a second press or timeout */
            if (true == p_raw_event->pressed)
            {
                const int64_t second_press_delay_ms =
                    p_raw_event->timestamp_ms - p_key_ctx->release_time_ms;

                if (second_press_delay_ms <= (int64_t)PRV_KBD_DOUBLE_PRESS_TIMEOUT_MS)
                {
                    p_key_ctx->press_state = KBD_STATE_IDLE;
                    kbd_emit_press_event(p_raw_event->key_id, KBD_DOUBLE_PRESS);
                }
                else
                {
                    /*
                     * The second-press timeout passed before the thread handled it.
                     * Report the previous press, then start a new press.
                     */
                    kbd_emit_press_event(p_raw_event->key_id, KBD_NORMAL_PRESS);

                    p_key_ctx->press_time_ms = p_raw_event->timestamp_ms;
                    p_key_ctx->press_state   = KBD_STATE_HELD;
                }
            }
            break;
        }

        default:
        {
            p_key_ctx->press_state = KBD_STATE_IDLE;
            break;
        }
    }
}

/**
 * @brief Process raw key events and handle expired double presses.
 *
 * @param p1 Unused.
 * @param p2 Unused.
 * @param p3 Unused.
 */
static void kbd_thread(void * p1, void * p2, void * p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    int ret = hid_setup();

    if (0 != ret)
    {
        LOG_ERR("HID setup failed (err %d)", ret);
    }
    else
    {
        LOG_INF("KBD thread initialized successfully");

        dfu_boot_event_post(DFU_BOOT_EVENT_KBD_THREAD_INITIALIZED);
    }

    while (1)
    {
        k_timeout_t timeout_ms = K_FOREVER;

        if (kbd_has_pending_double_press())
        {
            /* Periodically check for timeout while waiting for a second press */
            timeout_ms = K_MSEC(PRV_KBD_POLL_MS);
        }

        st_kbd_raw_event_t raw_event = {0};

        ret = k_msgq_get(&s_kbd_raw_event_msgq, &raw_event, timeout_ms);

        if (0 != ret)
        {
            /* Check for expired double presses when no raw event is received */
            kbd_handle_expired_double_press(k_uptime_get());
        }
        else
        {
            kbd_handle_raw_event(&raw_event);
        }
    }
}
