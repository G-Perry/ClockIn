#include "app_clockin.h"

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include "esp_err.h"

void clockin_app_start(void)
{
    board_system_info_t system_info = {0};

    ESP_ERROR_CHECK(board_get_system_info(&system_info));

    while (1)
    {
        board_print_system_info(&system_info);
        printf("Hello-ESP32\r\n\n");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
