#ifndef CLOCKIN_FLOW_H
#define CLOCKIN_FLOW_H

#include <stdbool.h>
#include "esp_err.h"

esp_err_t clockin_flow_init(void);
void clockin_flow_trigger(void);
bool clockin_flow_is_busy(void);

#endif /* CLOCKIN_FLOW_H */
