#ifndef FACE_DETECT_TRIGGER_H
#define FACE_DETECT_TRIGGER_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FACE_DETECT_IDLE = 0,
    FACE_DETECT_RUNNING,
    FACE_DETECT_PAUSED,
} face_detect_state_t;

esp_err_t face_detect_trigger_init(void);
esp_err_t face_detect_trigger_start(void);
esp_err_t face_detect_trigger_stop(void);
esp_err_t face_detect_trigger_pause(void);
esp_err_t face_detect_trigger_resume(void);
face_detect_state_t face_detect_trigger_get_state(void);

#ifdef __cplusplus
}
#endif

#endif /* FACE_DETECT_TRIGGER_H */
