#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/*
 * 瀹搞儳鈻肩痪褑鐨熺拠?閸旂喕鍏橀柊宥囩枂閸忋儱褰涢妴? * 閸氬海鐢婚弬鏉款杻閺勫墽銇氶妴浣瑰瘻闁款喓鈧胶缍夌紒婊呯搼瀵偓閸忚櫕妞傞敍宀€绮烘稉鈧鈧潻娆撳櫡閹碘晛鐫嶉妴? */

#define APP_CONFIG_LCD_SHOW_SYSINFO                    1
#define APP_CONFIG_LCD_SYSINFO_REFRESH_MS              1000

#define APP_CONFIG_KEY_LONG_PRESS_MS                   1500

#define APP_CONFIG_ATTENDANCE_DEVICE_ID                "ESP32-001"
#define APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS          5000

#define APP_CONFIG_ENV_DEVELOPMENT                     0
#define APP_CONFIG_ENV_PRODUCTION                      1
#define APP_CONFIG_ENV                                 APP_CONFIG_ENV_DEVELOPMENT

#define APP_CONFIG_ATTENDANCE_IMAGE_URL_DEV            "http://10.16.109.174:8080/api/attendance/image"
#define APP_CONFIG_ATTENDANCE_IMAGE_URL_PROD           ""

#if APP_CONFIG_ENV == APP_CONFIG_ENV_PRODUCTION
#define APP_CONFIG_ATTENDANCE_IMAGE_URL                APP_CONFIG_ATTENDANCE_IMAGE_URL_PROD
#else
#define APP_CONFIG_ATTENDANCE_IMAGE_URL                APP_CONFIG_ATTENDANCE_IMAGE_URL_DEV
#endif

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





