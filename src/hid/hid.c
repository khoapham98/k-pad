/**
 * @file hid.c
 * @brief HID protocol and transport implementation.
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
#include <zephyr/toolchain.h>
#include <zephyr/settings/settings.h>
#include "ble/ble.h"
#include "hid/hid_ble.h"

LOG_MODULE_REGISTER(hid, LOG_LEVEL_DBG);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

/* Transport selected at build time. */
#define PRV_HID_DEFAULT_TRANSPORT               (HID_TRANSPORT_BLE)

#define PRV_MACRO_PAD_KEY_COUNT                 (9)         // Number of physical keys on the Macro Pad.

#define PRV_HID_THREAD_STACK_SIZE_BYTES         (1024U)     // Stack size of the HID thread.
#define PRV_HID_THREAD_PRIORITY                 (10)        // Priority of the HID thread.

#define PRV_KEYMAP_THREAD_STACK_SIZE_BYTES      (1024U)     // Stack size of the keymap thread.
#define PRV_KEYMAP_THREAD_PRIORITY              (10)        // Priority of the keymap thread.

#define PRV_KEYMAP_UPDATE_QUEUE_MAX_PACKETS     (10U)       // Max pending keymap update packets.
#define PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES     (8U)        // Fixed size of a keymap update packet.
#define PRV_HID_INPUT_REPORT_SIZE_BYTES         (8U)        // Size of a HID keyboard input report.

#define PRV_HID_RESERVED_BYTE                   (0x00)      // Reserved byte of the input report.
#define PRV_HID_MOD_NONE                        (0x00)      // No modifier.
#define PRV_HID_MOD_CTRL                        (0x01)      // Left control modifier.
#define PRV_HID_MOD_SHIFT                       (0x02)      // Left shift modifier.
#define PRV_HID_MOD_ALT                         (0x04)      // Left alt modifier.
#define PRV_HID_MOD_GUI                         (0x08)      // Left GUI modifier.

/* ========================================================================== */
/* Private Type Definitions                                                   */
/* ========================================================================== */

/**
 * Keymap update packet written by the central over GATT (fixed 8 bytes).
 * Maps one physical key to one HID key combination.
 */
typedef struct __packed
{
    uint8_t key_id;         // Physical key to update.
    uint8_t modifiers;      // HID modifier bitmask.
    uint8_t keycodes[6];    // Up to six HID keycodes, 0 = unused slot.
} st_keymap_update_packet_t;

BUILD_ASSERT(
    PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES == sizeof(st_keymap_update_packet_t),
    "st_keymap_update_packet_t size does not match PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES"
);

/**
 * HID keyboard input report sent to the central (8 bytes).
 * Layout follows the HID boot keyboard report.
 */
typedef struct __packed
{
    uint8_t modifiers;      // HID modifier bitmask.
    uint8_t reserved;       // Reserved report byte, always 0.
    uint8_t keycodes[6];    // Up to six simultaneous HID keycodes, 0 = no key.
} st_hid_input_report_t;

BUILD_ASSERT(
    PRV_HID_INPUT_REPORT_SIZE_BYTES == sizeof(st_hid_input_report_t),
    "st_hid_input_report_t size does not match PRV_HID_INPUT_REPORT_SIZE_BYTES"
);

/**
 * @brief Initialize the HID implementation.
 *
 * @return 0 on success, otherwise a negative error code.
 */
typedef int (* fp_hid_init_t)(void);

/**
 * @brief Deinitialize the HID implementation.
 *
 * @return 0 on success, otherwise a negative error code.
 */
typedef int (* fp_hid_deinit_t)(void);

/**
 * @brief Set the HID report descriptor.
 *
 * @param p_data Pointer to the HID report descriptor data.
 * @param size Size of the HID report descriptor data in bytes.
 *
 * @return 0 on success, otherwise a negative error code.
 */
typedef int (* fp_hid_set_desc_t)(const uint8_t * p_data,
                                  uint16_t size);

/**
 * @brief Send a HID report.
 *
 * @param p_report Pointer to the HID report data.
 * @param report_size Size of the HID report data in bytes.
 */
typedef void (* fp_hid_send_report_t)(const void * p_report,
                                      uint16_t report_size);

/* HID implementation API. */
typedef struct
{
    fp_hid_init_t        init;
    fp_hid_deinit_t      deinit;
    fp_hid_set_desc_t    set_report_descriptor;
    fp_hid_send_report_t send_report;
} st_hid_api_t;

/* HID transport type. */
typedef enum
{
    HID_TRANSPORT_BLE = 0,  // Bluetooth Low Energy transport.
    HID_TRANSPORT_USB = 1   // USB transport.
} e_hid_transport_t;

/* HID transport state and active API table. */
typedef struct
{
    e_hid_transport_t    transport;  // Currently selected HID transport.
    const st_hid_api_t * p_api;      // Pointer to the API table for the selected transport.
} st_hid_t;

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static void keymap_update_write_callback(const void * p_buf, uint16_t len);
static void hid_init(void);
static void hid_thread(void * p1, void * p2, void * p3);
static void keymap_thread(void * p1, void * p2, void * p3);
static int keymap_find_key_id(const char * p_name);
static int keymap_apply_update_packet(const st_keymap_update_packet_t * p_packet);
static int keymap_settings_set(const char * p_name, size_t len,
                               settings_read_cb read_cb, void * p_cb_arg);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* HID report descriptor data. */
static const uint8_t s_hid_report_descriptor[] =
{
    0x05, 0x01,     // Usage Page (Generic Desktop)
    0x09, 0x06,     // Usage (Keyboard)
    0xA1, 0x01,     // Collection (Application)
    0x05, 0x07,     // Usage Page (Keyboard)

    /* Modifier byte (8 bits) */
    0x19, 0xE0,     // Usage Minimum (LeftControl)
    0x29, 0xE7,     // Usage Maximum (Right GUI)
    0x15, 0x00,     // Logical Minimum (0)
    0x25, 0x01,     // Logical Maximum (1)
    0x95, 0x08,     // Report Count (8) -> 8 modifier keys
    0x75, 0x01,     // Report Size (1) -> 1 bit per key
    0x81, 0x02,     // Input (data, var, abs)

    /* Reserved byte (1 padding byte) */
    0x95, 0x01,     // Report Count (1)
    0x75, 0x08,     // Report Size (8)
    0x81, 0x01,     // Input (constant)

    /* Keys array (6 keys) */
    0x19, 0x00,     // Usage Minimum (reserved)
    0x29, 0x65,     // Usage Maximum (Keyboard Application)
    0x15, 0x00,     // Logical Minimum (0 == no key)
    0x25, 0x65,     // Logical Maximum (max key usage ID)
    0x95, 0x06,     // Report Count (6) -> up to 6 keys pressed
    0x75, 0x08,     // Report Size (8) -> 8 bit (1 byte) per key
    0x81, 0x00,     // Input (data, arr)

    /* End collection */
    0xC0
};

/* HID BLE API table. */
static const st_hid_api_t s_hid_ble_api =
{
    .init                  = ble_init,
    .deinit                = NULL,
    .set_report_descriptor = hid_ble_set_report_descriptor,
    .send_report           = hid_ble_send_report
};

/* Active HID transport and API implementation. */
static st_hid_t s_hid =
{
    .transport = PRV_HID_DEFAULT_TRANSPORT,
#if (PRV_HID_DEFAULT_TRANSPORT == HID_TRANSPORT_BLE)
    .p_api     = &s_hid_ble_api
#elif (PRV_HID_DEFAULT_TRANSPORT == HID_TRANSPORT_USB)
    .p_api     = &s_hid_usb_api
#endif
};

/*
 * Queue carrying keymap update packets from the GATT write callback to the HID
 * thread.
 */
K_MSGQ_DEFINE(
    keymap_update_queue,
    sizeof(st_keymap_update_packet_t),
    PRV_KEYMAP_UPDATE_QUEUE_MAX_PACKETS,
    1
);

/* Protects s_keymap_reports between hid_thread and keymap_thread. */
K_MUTEX_DEFINE(keymap_reports_mutex);

/*
 * Keymap table indexed by key_id; each entry is the HID input report sent when
 * that physical key is pressed.
 */
static st_hid_input_report_t s_keymap_reports[PRV_MACRO_PAD_KEY_COUNT] = {0};

/* Full settings paths, indexed by key_id, used when saving. */
static const char * const sp_settings_keys[PRV_MACRO_PAD_KEY_COUNT] =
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
 * Name part after the "keymap/" prefix, indexed by key_id, used to look up
 * key_id on load.
 */
static const char * const sp_settings_names[PRV_MACRO_PAD_KEY_COUNT] =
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

/* Stack and thread object of keymap_thread. */
static K_THREAD_STACK_DEFINE(s_keymap_thread_stack, PRV_KEYMAP_THREAD_STACK_SIZE_BYTES);
static struct k_thread s_keymap_thread_data;

/* Define the HID thread and its configuration. */
K_THREAD_DEFINE(
    hid_thread_id,
    PRV_HID_THREAD_STACK_SIZE_BYTES,
    hid_thread,
    NULL, NULL, NULL,
    PRV_HID_THREAD_PRIORITY,
    0,
    0
);

/* Receives every stored entry of the "keymap" subtree during settings load. */
SETTINGS_STATIC_HANDLER_DEFINE(
    hid_settings_handler,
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
 * @return int Key ID on success, -1 if no key matches.
 */
static int keymap_find_key_id(const char * p_name)
{
    for (int i = 0; i < PRV_MACRO_PAD_KEY_COUNT; i++)
    {
        if (0 == strcmp(sp_settings_names[i], p_name))
        {
            return i;
        }
    }

    return -1;
}

/**
 * @brief Load one stored keymap report from settings into RAM.
 *
 * @param p_name Settings name after the "keymap/" prefix, e.g. "key_0".
 * @param len Size in bytes of the stored value.
 * @param read_cb Callback used to read the stored value.
 * @param p_cb_arg Opaque argument to pass to read_cb.
 * @return int 0 on success (or entry skipped as invalid), otherwise a negative error code.
 */
static int keymap_settings_set(const char * p_name, size_t len,
                               settings_read_cb read_cb, void * p_cb_arg)
{
    if (PRV_HID_INPUT_REPORT_SIZE_BYTES != len)
    {
        LOG_WRN("Skip %s: invalid length %zu (expected %u)",
                p_name, len, PRV_HID_INPUT_REPORT_SIZE_BYTES);
        return -EINVAL;
    }

    uint8_t report_buffer[PRV_HID_INPUT_REPORT_SIZE_BYTES] = {0};

    int bytes_read = read_cb(p_cb_arg, report_buffer, len);

    if (bytes_read < 0)
    {
        LOG_ERR("Read %s failed (err %d)", p_name, bytes_read);
        return bytes_read;
    }

    if (PRV_HID_INPUT_REPORT_SIZE_BYTES != bytes_read)
    {
        LOG_WRN("Skip %s: short read %d (expected %u)",
                p_name, bytes_read, PRV_HID_INPUT_REPORT_SIZE_BYTES);
        return -EINVAL;
    }

    int key_id = keymap_find_key_id(p_name);

    if (-1 == key_id)
    {
        LOG_WRN("Skip %s: unknown settings key", p_name);
        return -EINVAL;
    }

    k_mutex_lock(&keymap_reports_mutex, K_FOREVER);

    memcpy(&s_keymap_reports[key_id], report_buffer, PRV_HID_INPUT_REPORT_SIZE_BYTES);

    k_mutex_unlock(&keymap_reports_mutex);

    // LOG_HEXDUMP_DBG(&s_keymap_reports[key_id], PRV_HID_INPUT_REPORT_SIZE_BYTES, p_key);

    return 0;
}

/**
 * @brief Queue a keymap update packet written by the central.
 *
 * @param p_buf Pointer to the received data.
 * @param len Length of the received data in bytes.
 */
static void keymap_update_write_callback(const void * p_buf, uint16_t len)
{
    if ((NULL == p_buf) || (len > PRV_KEYMAP_UPDATE_PACKET_SIZE_BYTES))
    {
        LOG_WRN("Drop keymap packet: invalid input (len %u)", len);
        return;
    }

    st_keymap_update_packet_t packet = {0};

    memcpy(&packet, p_buf, len);

    int put_ret = k_msgq_put(&keymap_update_queue, &packet, K_NO_WAIT);

    if (0 != put_ret)
    {
        LOG_WRN("Keymap queue full, packet dropped (err %d)", put_ret);
    }
}

/**
 * @brief Apply a keymap update packet to the keymap table in RAM.
 *
 * @param p_packet Pointer to the keymap update packet.
 * @return int 0 on success, -EINVAL if the packet is NULL or its key ID is out of range.
 */
static int keymap_apply_update_packet(const st_keymap_update_packet_t * p_packet)
{
    if ((NULL == p_packet) || (p_packet->key_id >= PRV_MACRO_PAD_KEY_COUNT))
    {
        return -EINVAL;
    }

    s_keymap_reports[p_packet->key_id].modifiers = p_packet->modifiers;
    s_keymap_reports[p_packet->key_id].reserved  = PRV_HID_RESERVED_BYTE;

    memcpy(
        s_keymap_reports[p_packet->key_id].keycodes,
        p_packet->keycodes,
        sizeof(s_keymap_reports->keycodes));

    return 0;
}

/**
 * @brief Initialize the HID transport and register the keymap update callback.
 */
static void hid_init(void)
{
    int err = s_hid.p_api->init();
    if (err)
    {
        LOG_ERR("HID transport init failed (err %d)", err);
        return;
    }

    err = s_hid.p_api->set_report_descriptor(s_hid_report_descriptor,
                                             sizeof(s_hid_report_descriptor));
    if (err)
    {
        LOG_ERR("Set report descriptor failed (err %d)", err);
        return;
    }

    hid_ble_register_keymap_update_callback(keymap_update_write_callback);
}

/**
 * @brief HID thread entry:
 * initialize HID, load the stored keymap, then start the keymap thread.
 *
 * @param p1 Unused.
 * @param p2 Unused.
 * @param p3 Unused.
 */
static void hid_thread(void * p1, void * p2, void * p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    hid_init();

    int load_ret = settings_load_subtree("keymap");

    if (0 != load_ret)
    {
        LOG_ERR("Load keymap failed (err %d)", load_ret);
    }

    k_thread_create(&s_keymap_thread_data, s_keymap_thread_stack,
                    K_THREAD_STACK_SIZEOF(s_keymap_thread_stack),
                    keymap_thread,
                    NULL, NULL, NULL,
                    PRV_KEYMAP_THREAD_PRIORITY, 0, K_NO_WAIT);

    while (1)
    {
        k_msleep(10000);
    }
}

/**
 * @brief Keymap thread entry:
 * apply queued keymap updates and save them to settings.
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

    for (int i = 0; i < PRV_MACRO_PAD_KEY_COUNT; i++)
    {
        LOG_HEXDUMP_DBG(&s_keymap_reports[i], PRV_HID_INPUT_REPORT_SIZE_BYTES, sp_settings_names[i]);
    }

    while (1)
    {
        st_keymap_update_packet_t packet = {0};

        int ret = k_msgq_get(
                    &keymap_update_queue,
                    &packet,
                    K_FOREVER);

        if (0 == ret)
        {
            k_mutex_lock(&keymap_reports_mutex, K_FOREVER);

            int ret = keymap_apply_update_packet(&packet);

            st_hid_input_report_t report_snapshot = {0};

            report_snapshot = s_keymap_reports[packet.key_id];

            k_mutex_unlock(&keymap_reports_mutex);

            if (0 == ret)
            {
                LOG_HEXDUMP_DBG(&report_snapshot,
                                sizeof(report_snapshot),
                                sp_settings_keys[packet.key_id]);

                ret = settings_save_one(
                        sp_settings_keys[packet.key_id],
                        &report_snapshot,
                        PRV_HID_INPUT_REPORT_SIZE_BYTES);

                if (0 == ret)
                {
                    LOG_INF("Saved %s", sp_settings_keys[packet.key_id]);
                }
                else
                {
                    LOG_ERR("Save %s failed (err %d)",
                            sp_settings_keys[packet.key_id], ret);
                }
            }
            else
            {
                LOG_WRN("Keymap update rejected (key_id %u, err %d)",
                        packet.key_id, ret);
            }
        }
        else
        {
            LOG_ERR("Keymap queue get failed (err %d)", ret);
        }
    }
}
