#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/*
 * Project-wide runtime configuration.
 * Change device name and environment-specific endpoints here before flashing.
 */

#define APP_CONFIG_LCD_SHOW_SYSINFO                    1
#define APP_CONFIG_LCD_SYSINFO_REFRESH_MS              1000

#define APP_CONFIG_KEY_LONG_PRESS_MS                   1500

#define APP_CONFIG_DEVICE_ID                           "ESP32-001"
#define APP_CONFIG_DEVICE_NAME                         "XXXX\u8003\u52e4\u673a"
#define APP_CONFIG_DEVICE_MODEL                        "DNESP32S3"
#define APP_CONFIG_ATTENDANCE_DEVICE_ID                APP_CONFIG_DEVICE_ID
#define APP_CONFIG_DEVICE_CODE_SM4_KEY                 "3F7E9A2C8B5D1F4E"
#define APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS          5000

#define APP_CONFIG_ENV_DEVELOPMENT                     0
#define APP_CONFIG_ENV_PRODUCTION                      1
#define APP_CONFIG_ENV                                 APP_CONFIG_ENV_PRODUCTION

#define APP_CONFIG_DEVICE_SAVE_URL_DEV                 "http://10.16.109.167:8080/device/save"
#define APP_CONFIG_DEVICE_SAVE_URL_PROD                "http://10.17.1.14:8080/device/save"
/*
#define APP_CONFIG_CLOCKIN_URL_DEV                     "http://10.16.109.174:8080/api/attendance/image"
*/
#define APP_CONFIG_CLOCKIN_URL_DEV                     "http://10.16.109.167:8080/clockIn/clockIn"
#define APP_CONFIG_CLOCKIN_URL_PROD                    "http://10.17.1.14:8080/clockIn/clockIn"

#if APP_CONFIG_ENV == APP_CONFIG_ENV_PRODUCTION
#define APP_CONFIG_DEVICE_SAVE_URL                     APP_CONFIG_DEVICE_SAVE_URL_PROD
#define APP_CONFIG_CLOCKIN_URL                         APP_CONFIG_CLOCKIN_URL_PROD
#else
#define APP_CONFIG_DEVICE_SAVE_URL                     APP_CONFIG_DEVICE_SAVE_URL_DEV
#define APP_CONFIG_CLOCKIN_URL                         APP_CONFIG_CLOCKIN_URL_DEV
#endif

#define APP_CONFIG_ATTENDANCE_IMAGE_URL                APP_CONFIG_CLOCKIN_URL

#define APP_CONFIG_ATTENDANCE_IMAGE_HTTP_TIMEOUT_MS    15000
#define APP_CONFIG_ATTENDANCE_IMAGE_QUEUE_LENGTH       2

#define APP_CONFIG_TIME_SYNC_SERVER                    "ntp.aliyun.com"
#define APP_CONFIG_TIME_SYNC_TIMEZONE                  "CST-8"
#define APP_CONFIG_TIME_SYNC_WAIT_MS                   2000
#define APP_CONFIG_TIME_SYNC_RETRY_COUNT               10
#define APP_CONFIG_TIME_SYNC_VALID_YEAR                2024
#define APP_CONFIG_TIME_SYNC_SHOW_STATUS               0

#define APP_CONFIG_FACE_DETECT_TRIGGER_FLOW            1
#define APP_CONFIG_FACE_DETECT_CONSECUTIVE_FRAMES      2
#define APP_CONFIG_FACE_DETECT_INTERVAL_MS             120
#define APP_CONFIG_FACE_DETECT_START_DELAY_MS          800
#define APP_CONFIG_FACE_DETECT_PAUSE_AFTER_FOUND_MS    2000
#define APP_CONFIG_CAMERA_PREVIEW_INTERVAL_MS          80
#endif /* APP_CONFIG_H */
