/**
 * @file app_config.h
 * @brief Define application configuration and macro-pad key identifiers.
 */

#ifndef _APP_CONFIG_H_
#define _APP_CONFIG_H_

/* ========================================================================== */
/* Macros                                                                     */
/* ========================================================================== */

#define APP_MACRO_PAD_KEY_COUNT (9U)        // Number of physical keys on the macro-pad

#define APP_KEY_ID_0            (0U)        // Key at row 0, column 0
#define APP_KEY_ID_1            (1U)        // Key at row 0, column 1
#define APP_KEY_ID_2            (2U)        // Key at row 0, column 2
#define APP_KEY_ID_3            (3U)        // Key at row 1, column 0
#define APP_KEY_ID_4            (4U)        // Key at row 1, column 1
#define APP_KEY_ID_5            (5U)        // Key at row 1, column 2
#define APP_KEY_ID_6            (6U)        // Key at row 2, column 0
#define APP_KEY_ID_7            (7U)        // Key at row 2, column 1
#define APP_KEY_ID_8            (8U)        // Key at row 2, column 2

#define APP_KEY_ID_INVALID      (0xFFU)     // Invalid key ID

#endif /* _APP_CONFIG_H_ */
