#include "board.h"

#include <stdio.h>
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"

esp_err_t board_get_system_info(board_system_info_t *info)
{
    esp_chip_info_t chip_info = {0};
    esp_err_t ret = ESP_OK;

    if (info == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = esp_flash_get_size(NULL, &info->flash_size_bytes);
    if (ret != ESP_OK)
    {
        return ret;
    }

    esp_chip_info(&chip_info);
    info->cpu_cores = chip_info.cores;
    info->psram_size_bytes = esp_psram_get_size();

    return ESP_OK;
}

void board_print_system_info(const board_system_info_t *info)
{
    if (info == NULL)
    {
        return;
    }

    printf("CPU cores: %u\n", info->cpu_cores);
    printf("FLASH size: %lu MB\n", (unsigned long)(info->flash_size_bytes / (1024 * 1024)));
    printf("PSRAM size: %u bytes\n", (unsigned int)info->psram_size_bytes);
}
