#ifndef TIME_SYNC_H
#define TIME_SYNC_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t time_sync_init(void);
bool time_sync_is_synchronized(void);
int64_t time_sync_get_timestamp_ms(void);

#endif /* TIME_SYNC_H */
