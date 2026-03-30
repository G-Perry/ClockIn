#ifndef AUDIO_PROMPT_H
#define AUDIO_PROMPT_H

#include <stdbool.h>
#include "esp_err.h"

esp_err_t audio_prompt_init(void);
void audio_prompt_play_success(void);
void audio_prompt_play_failed(void);
void audio_prompt_play_result(bool success);

#endif /* AUDIO_PROMPT_H */
