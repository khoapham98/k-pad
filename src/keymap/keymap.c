/**
 * @file keymap.c
 * @brief Manage keymap reports, updates, and settings persistence.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include "hid/hid.h"
#include "app_config.h"
#include "dfu/dfu.h"

LOG_MODULE_REGISTER(keymap, LOG_LEVEL_INF);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

#define PRV_KEYMAP_THREAD_STACK_SIZE_BYTES      (1024U) // Keymap thread stack size
#define PRV_KEYMAP_THREAD_PRIORITY              (10)    // Keymap thread priority

#define PRV_KEYMAP_UPDATE_MSGQ_MAX_PACKETS      (10U)   // Maximum number of pending update packets
#define PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES     (8U)    // Keymap update packet size

/* ========================================================================== */
/* Private Type Definitions                                                   */
/* ========================================================================== */

/**
 * @brief Keymap update packet containing one physical key's HID mapping (8 bytes).
 */
typedef struct __packed
{
    uint8_t key_id;         // Physical key to update
    uint8_t modifiers;      // HID modifier bitmask
    uint8_t keycodes[6];    // Up to six HID keycodes, 0 = unused slot
} st_keymap_update_packet_t;

BUILD_ASSERT(
    PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES == sizeof(st_keymap_update_packet_t),
    "st_keymap_update_packet_t size does not match PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES"
);

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static int keymap_init(void);
static void keymap_thread(void * p1, void * p2, void * p3);
static void keymap_update_write_callback(const void * p_buf, uint16_t len);
static int keymap_find_key_id(const char * p_name);
static int keymap_apply_update_packet(const st_keymap_update_packet_t * p_packet);
static int keymap_settings_set(const char * p_name, size_t len,
                               settings_read_cb read_cb, void * p_cb_arg);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* Message queue for keymap update packets received from transport callbacks */
K_MSGQ_DEFINE(
    s_keymap_update_msgq,
    sizeof(st_keymap_update_packet_t),
    PRV_KEYMAP_UPDATE_MSGQ_MAX_PACKETS,
    1
);

/* Protects shared access to s_keymap_reports */
K_MUTEX_DEFINE(s_keymap_reports_mutex);

/*
 * Keymap table indexed by key_id; each entry is the HID input report sent when
 * that physical key is pressed. Access must be protected by s_keymap_reports_mutex.
 */
static st_hid_input_report_t s_keymap_reports[APP_MACRO_PAD_KEY_COUNT] = {0};

/* Full settings paths, indexed by key_id, used when saving */
static const char * const sp_settings_keys[APP_MACRO_PAD_KEY_COUNT] =
{
    [0] = "keymap/key_0",
    [1] = "keymap/key_1",
    [2] = "keymap/key_2",
    [3] = "keymap/key_3",
    [4] = "keymap/key_4",
    [5] = "keymap/key_5",
    [6] = "keymap/key_6",
    [7] = "keymap/key_7",
    [8] = "keymap/key_8"
};

/*
 * Settings key names without the "keymap/" prefix, indexed by key_id and used
 * to identify the corresponding key_id when loading settings.
 */
static const char * const sp_settings_names[APP_MACRO_PAD_KEY_COUNT] =
{
    [0] = "key_0",
    [1] = "key_1",
    [2] = "key_2",
    [3] = "key_3",
    [4] = "key_4",
    [5] = "key_5",
    [6] = "key_6",
    [7] = "key_7",
    [8] = "key_8"
};

/* Dedicated thread for processing keymap updates */
K_THREAD_DEFINE(
    s_keymap_thread_id,
    PRV_KEYMAP_THREAD_STACK_SIZE_BYTES,
    keymap_thread,
    NULL, NULL, NULL,
    PRV_KEYMAP_THREAD_PRIORITY,
    0,
    0
);

/* Registers a handler for loading entries from the "keymap" subtree */
SETTINGS_STATIC_HANDLER_DEFINE(
    keymap_settings_handler,
    "keymap",
    NULL,
    keymap_settings_set,
    NULL,
    NULL
);

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Find the key ID that matches a settings name.
 *
 * @param p_name Settings name after the "keymap/" prefix, e.g. "key_0".
 * @return The matching key ID on success, -EINVAL if p_name is NULL, or
 *         APP_KEY_ID_INVALID if no key matches.
 */
static int keymap_find_key_id(const char * p_name)
{
    if (NULL == p_name)
    {
        return -EINVAL;
    }

    for (uint8_t key_id = 0; key_id < APP_MACRO_PAD_KEY_COUNT; key_id++)
    {
        if (0 == strcmp(sp_settings_names[key_id], p_name))
        {
            return key_id;
        }
    }

    return APP_KEY_ID_INVALID;
}

/**
 * @brief Load one stored keymap report from settings into RAM.
 *
 * This callback is called when the Settings subsystem loads a keymap
 * setting from storage.
 *
 * @param p_name Settings name after the "keymap/" prefix (e.g. "key_0").
 * @param len Size in bytes of the stored value.
 * @param read_cb Callback used to read the stored value.
 * @param p_cb_arg Opaque argument to pass to read_cb.
 * @return 0 on success (or entry skipped as invalid), otherwise a negative error code.
 */
static int keymap_settings_set(const char * p_name, size_t len,
                               settings_read_cb read_cb, void * p_cb_arg)
{
    if (HID_INPUT_REPORT_SIZE_BYTES != len)
    {
        LOG_WRN("Skip %s: invalid length %zu (expected %u)",
                p_name, len, HID_INPUT_REPORT_SIZE_BYTES);
        return -EINVAL;
    }

    st_hid_input_report_t report_buffer = {0};

    const ssize_t bytes_read = read_cb(p_cb_arg, &report_buffer, len);

    if (bytes_read < 0)
    {
        LOG_ERR("Read %s failed (err %d)", p_name, bytes_read);
        return bytes_read;
    }

    if ((ssize_t)HID_INPUT_REPORT_SIZE_BYTES != bytes_read)
    {
        LOG_WRN("Skip %s: short read %d (expected %u)",
                p_name, bytes_read, HID_INPUT_REPORT_SIZE_BYTES);
        return -EINVAL;
    }

    /* Settings provides a key name; resolve it to the report-table index */
    const int key_id = keymap_find_key_id(p_name);

    if ((-EINVAL == key_id) || ((int)APP_KEY_ID_INVALID == key_id))
    {
        LOG_WRN("Skip unknown settings key");
        return -EINVAL;
    }

    int ret = k_mutex_lock(&s_keymap_reports_mutex, K_FOREVER);

    if (0 != ret)
    {
        LOG_ERR("Failed to lock keymap reports mutex (err %d)", ret);
        return ret;
    }

    s_keymap_reports[key_id] = report_buffer;

    LOG_HEXDUMP_DBG(&s_keymap_reports[key_id],
                    HID_INPUT_REPORT_SIZE_BYTES,
                    sp_settings_names[key_id]);

    (void)k_mutex_unlock(&s_keymap_reports_mutex);

    return 0;
}

/**
 * @brief Handle keymap update packets received from the host.
 *
 * This callback is invoked by the HID transport when a keymap update
 * packet is received. Defers packet processing to a separate thread so the
 * transport callback remains short and does not perform keymap or storage
 * operations directly.
 *
 * @param p_buf Buffer containing the received packet.
 * @param len Length of the received packet in bytes.
 */
static void keymap_update_write_callback(const void * p_buf, uint16_t len)
{
    if ((NULL == p_buf) || (PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES != len))
    {
        LOG_WRN("Drop keymap packet: invalid input (len %u)", len);
        return;
    }

    const uint8_t *           p_data = p_buf;
    st_keymap_update_packet_t packet = {0};

    packet.key_id    = p_data[0U];
    packet.modifiers = p_data[1U];

    for (size_t i = 0U; i < ARRAY_SIZE(packet.keycodes); i++)
    {
        packet.keycodes[i] = p_data[i + 2U];
    }

    int ret = k_msgq_put(&s_keymap_update_msgq, &packet, K_NO_WAIT);

    if (0 != ret)
    {
        LOG_WRN("Keymap message queue full, packet dropped (err %d)", ret);
    }
}

/**
 * @brief Apply a keymap update packet to the keymap table in RAM.
 *
 * @param p_packet Pointer to the keymap update packet.
 * @return 0 on success, -EINVAL if the packet is NULL or its key ID is out of range.
 * 
 * @note The caller must lock s_keymap_reports_mutex before calling this function.
 */
static int keymap_apply_update_packet(const st_keymap_update_packet_t * p_packet)
{
    if ((NULL == p_packet) || (p_packet->key_id >= APP_MACRO_PAD_KEY_COUNT))
    {
        return -EINVAL;
    }

    s_keymap_reports[p_packet->key_id].modifiers = p_packet->modifiers;
    s_keymap_reports[p_packet->key_id].reserved  = HID_RESERVED_BYTE;

    (void)memcpy(s_keymap_reports[p_packet->key_id].keycodes,
                 p_packet->keycodes,
                 sizeof(s_keymap_reports->keycodes));

    return 0;
}

/**
 * @brief Keymap thread entry.
 *
 * Process keymap updates from the message queue and save them to settings.
 *
 * @param p1 Unused.
 * @param p2 Unused.
 * @param p3 Unused.
 */
static void keymap_thread(void * p1, void * p2, void * p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    int ret = keymap_init();

    if (0 != ret)
    {
        LOG_ERR("Keymap setup failed (err %d)", ret);
    }
    else
    {
        LOG_INF("Keymap thread initialized successfully");

        dfu_boot_event_post(DFU_BOOT_EVENT_KEYMAP_THREAD_INITIALIZED);
    }

    while (1)
    {
        st_keymap_update_packet_t packet = {0};

        int ret = k_msgq_get(&s_keymap_update_msgq,
                             &packet,
                             K_FOREVER);

        if (0 != ret)
        {
            LOG_ERR("Keymap message queue get failed (err %d)", ret);
        }
        else
        {
            ret = k_mutex_lock(&s_keymap_reports_mutex, K_FOREVER);

            if (0 != ret)
            {
                LOG_ERR("Failed to lock keymap reports mutex (err %d)", ret);
                continue;
            }

            ret = keymap_apply_update_packet(&packet);

            if (0 != ret)
            {
                (void)k_mutex_unlock(&s_keymap_reports_mutex);

                LOG_WRN("Keymap update rejected (key_id %u, err %d)",
                        packet.key_id, ret);
            }
            else
            {
                const st_hid_input_report_t report_snapshot = s_keymap_reports[packet.key_id];

                (void)k_mutex_unlock(&s_keymap_reports_mutex);

                LOG_HEXDUMP_DBG(&report_snapshot,
                                sizeof(report_snapshot),
                                sp_settings_keys[packet.key_id]);

                ret = settings_save_one(sp_settings_keys[packet.key_id],
                                        &report_snapshot,
                                        HID_INPUT_REPORT_SIZE_BYTES);

                if (0 != ret)
                {
                    LOG_ERR("Save %s failed (err %d)",
                            sp_settings_keys[packet.key_id], ret);
                }
                else
                {
                    LOG_DBG("Saved %s", sp_settings_keys[packet.key_id]);
                }
            }
        }
    }
}

/**
 * @brief Load keymap settings and register the keymap update callback.
 *
 * @return 0 on success, otherwise a negative error code.
 */
static int keymap_init(void)
{
    int ret = settings_load_subtree("keymap");

    if (0 != ret)
    {
        LOG_ERR("Load keymap failed (err %d)", ret);
        return ret;
    }

    ret = hid_register_keymap_callback(keymap_update_write_callback);

    if (0 != ret)
    {
        LOG_ERR("Register keymap update callback failed (err %d)", ret);
        return ret;
    }

    return 0;
}

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

int get_hid_report(const uint8_t key_id, const uint8_t timeout_ms,
                   st_hid_input_report_t * p_report)
{
    if ((NULL == p_report) || (key_id >= APP_MACRO_PAD_KEY_COUNT))
    {
        LOG_ERR("Get HID report failed: invalid input (key_id %u, p_report %s)",
                key_id, (NULL == p_report) ? "NULL" : "non-NULL");
        return -EINVAL;
    }

    int ret = k_mutex_lock(&s_keymap_reports_mutex, K_MSEC(timeout_ms));

    if (0 != ret)
    {
        LOG_ERR("Get HID report failed to lock keymap mutex (key_id %u, err %d)",
                key_id, ret);
        return ret;
    }

    p_report->modifiers = s_keymap_reports[key_id].modifiers;
    p_report->reserved  = s_keymap_reports[key_id].reserved;

    (void)memcpy(p_report->keycodes,
                 s_keymap_reports[key_id].keycodes,
                 sizeof(p_report->keycodes));

    (void)k_mutex_unlock(&s_keymap_reports_mutex);

    return 0;
}
