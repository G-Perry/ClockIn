#ifndef CLOCKIN_BOARD_H
#define CLOCKIN_BOARD_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct
{
    uint32_t flash_size_bytes;
    size_t psram_size_bytes;
    uint8_t cpu_cores;
} board_system_info_t;

esp_err_t board_get_system_info(board_system_info_t *info);
void board_print_system_info(const board_system_info_t *info);

#endif /* CLOCKIN_BOARD_H */
