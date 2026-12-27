/**
 * @file dfu.c
 * @brief MCUmgr DFU image management and reboot handling.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <zephyr/logging/log.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include "dfu/dfu.h"

LOG_MODULE_REGISTER(dfu, LOG_LEVEL_INF);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

/* Atomic DFU transfer state values */
#define PRV_DFU_NOT_IN_PROGRESS             ((atomic_val_t)0)
#define PRV_DFU_IN_PROGRESS                 ((atomic_val_t)1)

/* Allow sufficient time for logs to be printed before reboot */
#define PRV_DFU_REBOOT_DELAY_SEC            (3U)

/* Maximum allowed time for boot initialization to complete */
#define PRV_DFU_BOOT_CONFIRM_DELAY_SEC      (30U)

/* Boot event flags required before the running image can be confirmed */
#define PRV_DFU_BOOT_EVENT_REQUIRED_MASK    ((uint32_t) \
                                             (DFU_BOOT_EVENT_KBD_THREAD_INITIALIZED | \
                                              DFU_BOOT_EVENT_KEYMAP_THREAD_INITIALIZED))

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static void dfu_boot_confirm_work_handler(struct k_work * p_work);
static void dfu_reboot_work_handler(struct k_work * p_work);
static enum mgmt_cb_return dfu_event_callback(uint32_t event, enum mgmt_cb_return prev_status,
                                              int32_t * p_rc, uint16_t * p_group,
                                              bool * p_abort_more, void * p_data,
                                              size_t data_size);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* Callback registered for DFU image-management events */
static struct mgmt_callback s_image_mgmt_callback =
{
    .event_id = MGMT_EVT_OP_IMG_MGMT_DFU_STARTED |
                MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED |
                MGMT_EVT_OP_IMG_MGMT_DFU_PENDING,
    .callback = dfu_event_callback,
};

/*
 * Tracks whether an MCUmgr DFU image transfer is active.
 * 1: DFU is in progress.
 * 0: DFU is not in progress.
 */
static atomic_t s_dfu_in_progress = ATOMIC_INIT(PRV_DFU_NOT_IN_PROGRESS);

/* Delayed work that reboots after a new image is marked pending */
static struct k_work_delayable s_dfu_reboot_dwork;

/* Delayed work that checks boot events and confirms the running image */
static struct k_work_delayable s_dfu_boot_confirm_dwork;

/* Event object that tracks initialization of required boot threads */
static K_EVENT_DEFINE(s_dfu_boot_event);

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Confirm the running image after required boot events are posted.
 *
 * @param p_work Work item that triggered this handler.
 */
static void dfu_boot_confirm_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    uint32_t posted_events = k_event_wait_all(&s_dfu_boot_event,
                                PRV_DFU_BOOT_EVENT_REQUIRED_MASK,
                                false,
                                K_NO_WAIT);

    /* Filter out non-required bits before comparing with the required mask */
    uint32_t posted_required_events = posted_events & PRV_DFU_BOOT_EVENT_REQUIRED_MASK;

    if (PRV_DFU_BOOT_EVENT_REQUIRED_MASK == posted_required_events)
    {
        int ret = boot_write_img_confirmed();

        if (0 == ret)
        {
            LOG_INF("Current image confirmed successfully");
        }
        else
        {
            LOG_ERR("Failed to confirm the current image, retrying in 10 seconds (err %d)", ret);

            ret = k_work_schedule(&s_dfu_boot_confirm_dwork, K_SECONDS(10));

            if (ret < 0)
            {
                LOG_WRN("Failed to schedule DFU boot confirmation work (err %d)", ret);
            }
        }
    }
    else
    {
        LOG_WRN("Required boot events missing, rebooting to revert to previous image");

        int ret = k_work_schedule(&s_dfu_reboot_dwork,
                                  K_SECONDS(PRV_DFU_REBOOT_DELAY_SEC));

        if (ret < 0)
        {
            LOG_WRN("Failed to schedule DFU reboot work (err %d)", ret);
        }
    }
}

/**
 * @brief Reboot the device after a new image is marked pending.
 *
 * @param p_work Work item that triggered this handler.
 */
static void dfu_reboot_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    sys_reboot(SYS_REBOOT_COLD);
}

/**
 * @brief Update DFU state and handle image-management events.
 *
 * @param event MCUmgr event identifier.
 * @param prev_status Result from the previous callback.
 * @param p_rc Pointer to the MCUmgr result code.
 * @param p_group Pointer to the MCUmgr group identifier.
 * @param p_abort_more Pointer to the callback-chain stop flag.
 * @param p_data Pointer to event-specific data.
 * @param data_size Size of event-specific data in bytes.
 * @return Callback status for the event.
 */
static enum mgmt_cb_return dfu_event_callback(uint32_t event, enum mgmt_cb_return prev_status,
                                              int32_t * p_rc, uint16_t * p_group,
                                              bool * p_abort_more, void * p_data,
                                              size_t data_size)
{
    ARG_UNUSED(prev_status);
    ARG_UNUSED(p_rc);
    ARG_UNUSED(p_group);
    ARG_UNUSED(p_abort_more);
    ARG_UNUSED(p_data);
    ARG_UNUSED(data_size);

    /* Handle the start of a DFU transfer */
    if (MGMT_EVT_OP_IMG_MGMT_DFU_STARTED == event)
    {
        (void)atomic_set(&s_dfu_in_progress, PRV_DFU_IN_PROGRESS);
    }
    /* Handle the end of a DFU transfer */
    else if (MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED == event)
    {
        (void)atomic_set(&s_dfu_in_progress, PRV_DFU_NOT_IN_PROGRESS);
    }
    /* Handle a completed DFU transfer */
    else if (MGMT_EVT_OP_IMG_MGMT_DFU_PENDING == event)
    {
        LOG_INF("New image has been flashed to slot 1");

        int ret = boot_request_upgrade(BOOT_UPGRADE_TEST);

        /* Stop processing the event if the image cannot be marked for upgrade */
        if (0 != ret)
        {
            LOG_ERR("Failed to mark the image in slot 1 as pending (err %d)", ret);
            return MGMT_CB_ERROR_ERR;
        }

        LOG_INF("New image marked as pending for test upgrade, rebooting in %u second(s)",
                PRV_DFU_REBOOT_DELAY_SEC);

        ret = k_work_schedule(&s_dfu_reboot_dwork,
                              K_SECONDS(PRV_DFU_REBOOT_DELAY_SEC));

        if (ret < 0)
        {
            LOG_WRN("Failed to schedule DFU reboot work (err %d)", ret);
        }
    }
    else
    {
        /* Ignore unrelated MCUmgr image management events */
    }

    return MGMT_CB_OK;
}

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

void dfu_boot_event_post(const e_dfu_boot_event_t event)
{
    /* Return value represents the previous event state and is not required */
    (void)k_event_post(&s_dfu_boot_event, (uint32_t)event);
}

bool is_dfu_in_progress(void)
{
    return (PRV_DFU_IN_PROGRESS == atomic_get(&s_dfu_in_progress));
}

int dfu_init(void)
{
    mgmt_callback_register(&s_image_mgmt_callback);

    k_work_init_delayable(&s_dfu_reboot_dwork, dfu_reboot_work_handler);
    k_work_init_delayable(&s_dfu_boot_confirm_dwork, dfu_boot_confirm_work_handler);

    int ret = k_work_schedule(&s_dfu_boot_confirm_dwork,
                              K_SECONDS(PRV_DFU_BOOT_CONFIRM_DELAY_SEC));

    /* Retry up to 3 times if scheduling fails */
    uint8_t retry_cnt = 3;
    while ((ret < 0) && (retry_cnt > 0U))
    {
        ret = k_work_schedule(&s_dfu_boot_confirm_dwork,
                              K_SECONDS(PRV_DFU_BOOT_CONFIRM_DELAY_SEC));

        retry_cnt--;
    }

    return ret;
}
