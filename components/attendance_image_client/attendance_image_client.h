#ifndef ATTENDANCE_IMAGE_CLIENT_H
#define ATTENDANCE_IMAGE_CLIENT_H

#include <stddef.h>
#include "esp_err.h"
#include "camera_capture.h"

#define ATTENDANCE_IMAGE_CLIENT_USER_MAX_LEN   31
#define ATTENDANCE_IMAGE_CLIENT_TYPE_MAX_LEN   23
#define ATTENDANCE_IMAGE_CLIENT_ERROR_MAX_LEN  63

typedef enum
{
    ATTENDANCE_IMAGE_RESULT_SUCCESS = 0,
    ATTENDANCE_IMAGE_RESULT_FAILED,
    ATTENDANCE_IMAGE_RESULT_DUPLICATE,
    ATTENDANCE_IMAGE_RESULT_NOT_FOUND,
    ATTENDANCE_IMAGE_RESULT_NO_FACE,
    ATTENDANCE_IMAGE_RESULT_NET_ERROR,
    ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL,
    ATTENDANCE_IMAGE_RESULT_PARSE_ERROR,
} attendance_image_result_t;

typedef struct
{
    attendance_image_result_t result;
    int http_status;
    size_t image_size;
    char user[ATTENDANCE_IMAGE_CLIENT_USER_MAX_LEN + 1];
    char type[ATTENDANCE_IMAGE_CLIENT_TYPE_MAX_LEN + 1];
    char error[ATTENDANCE_IMAGE_CLIENT_ERROR_MAX_LEN + 1];
} attendance_image_client_info_t;

esp_err_t attendance_image_client_init(void);
esp_err_t attendance_image_client_request(void);
esp_err_t attendance_image_client_submit_frame(const camera_frame_t *frame, attendance_image_result_t *result);
const char *attendance_image_client_result_text(attendance_image_result_t result);
esp_err_t attendance_image_client_get_last_info(attendance_image_client_info_t *info);

#endif /* ATTENDANCE_IMAGE_CLIENT_H */
