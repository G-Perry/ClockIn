#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/*
 * 工程级调试/功能配置入口。
 * 后续新增显示、按键、网络等开关时，统一往这里扩展。
 */

#define APP_CONFIG_LCD_SHOW_SYSINFO                    1
#define APP_CONFIG_LCD_SYSINFO_REFRESH_MS              1000

#define APP_CONFIG_KEY_LONG_PRESS_MS                   1500

#define APP_CONFIG_ATTENDANCE_URL                      "http://10.16.109.174:8080/api/attendance"
#define APP_CONFIG_ATTENDANCE_DEVICE_ID                "ESP32-001"
#define APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS          5000
#define APP_CONFIG_ATTENDANCE_QUEUE_LENGTH             4

#define APP_CONFIG_ATTENDANCE_IMAGE_URL                "http://10.16.109.174:8080/api/attendance/image"
#define APP_CONFIG_ATTENDANCE_IMAGE_HTTP_TIMEOUT_MS    15000
#define APP_CONFIG_ATTENDANCE_IMAGE_QUEUE_LENGTH       2

#define APP_CONFIG_TIME_SYNC_SERVER                    "ntp.aliyun.com"
#define APP_CONFIG_TIME_SYNC_TIMEZONE                  "CST-8"
#define APP_CONFIG_TIME_SYNC_WAIT_MS                   2000
#define APP_CONFIG_TIME_SYNC_RETRY_COUNT               10
#define APP_CONFIG_TIME_SYNC_VALID_YEAR                2024
#define APP_CONFIG_TIME_SYNC_SHOW_STATUS               0

#endif /* APP_CONFIG_H */
