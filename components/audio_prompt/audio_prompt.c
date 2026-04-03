#include "audio_prompt.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "es8388.h"
#include "i2s.h"
#include "iic.h"
#include "xl9555.h"

#define AUDIO_PROMPT_BITS_PER_SAMPLE   16
#define AUDIO_PROMPT_PCM_CHUNK_BYTES   1024
#define AUDIO_PROMPT_VOLUME            30

extern const uint8_t audio_prompt_success_wav_start[] asm("_binary_clockin_success_wav_start");
extern const uint8_t audio_prompt_success_wav_end[] asm("_binary_clockin_success_wav_end");
extern const uint8_t audio_prompt_failed_wav_start[] asm("_binary_clockin_failed_wav_start");
extern const uint8_t audio_prompt_failed_wav_end[] asm("_binary_clockin_failed_wav_end");

typedef struct
{
    const uint8_t *data;
    size_t data_len;
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
} audio_prompt_wav_info_t;

static const char *TAG = "audio_prompt";
static bool s_audio_hw_ready = false;
static i2c_obj_t s_audio_i2c = {0};

static uint16_t audio_prompt_read_le16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t audio_prompt_read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static esp_err_t audio_prompt_hw_init(void)
{
    esp_err_t ret;

    if (s_audio_hw_ready)
    {
        return ESP_OK;
    }

    if (s_audio_i2c.init_flag != ESP_OK)
    {
        s_audio_i2c = iic_init(I2C_NUM_0);
    }

    if (s_audio_i2c.init_flag != ESP_OK)
    {
        return ESP_FAIL;
    }

    if (es8388_init(s_audio_i2c) != 0)
    {
        return ESP_FAIL;
    }

    ret = i2s_init();
    if (ret != ESP_OK)
    {
        return ret;
    }

    es8388_sai_cfg(0, 3);
    es8388_adda_cfg(1, 0);
    es8388_input_cfg(0);
    es8388_output_cfg(1, 1);
    es8388_hpvol_set(AUDIO_PROMPT_VOLUME);
    es8388_spkvol_set(AUDIO_PROMPT_VOLUME);
    xl9555_pin_write(SPK_EN_IO, 0);

    s_audio_hw_ready = true;
    ESP_LOGI(TAG, "audio prompt ready");
    return ESP_OK;
}

static esp_err_t audio_prompt_parse_wav(const uint8_t *wav,
                                        size_t wav_len,
                                        audio_prompt_wav_info_t *info)
{
    size_t offset = 12;
    bool fmt_found = false;
    bool data_found = false;

    if (wav == NULL || info == NULL || wav_len < 44)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }

    memset(info, 0, sizeof(*info));

    while (offset + 8 <= wav_len)
    {
        const uint8_t *chunk = wav + offset;
        uint32_t chunk_size = audio_prompt_read_le32(chunk + 4);
        size_t chunk_data_offset = offset + 8;
        size_t next_offset = chunk_data_offset + chunk_size;

        if (next_offset > wav_len)
        {
            return ESP_ERR_INVALID_SIZE;
        }

        if (memcmp(chunk, "fmt ", 4) == 0)
        {
            if (chunk_size < 16)
            {
                return ESP_ERR_INVALID_SIZE;
            }

            if (audio_prompt_read_le16(wav + chunk_data_offset) != 1)
            {
                return ESP_ERR_NOT_SUPPORTED;
            }

            info->channels = audio_prompt_read_le16(wav + chunk_data_offset + 2);
            info->sample_rate = audio_prompt_read_le32(wav + chunk_data_offset + 4);
            info->bits_per_sample = audio_prompt_read_le16(wav + chunk_data_offset + 14);
            fmt_found = true;
        }
        else if (memcmp(chunk, "data", 4) == 0)
        {
            info->data = wav + chunk_data_offset;
            info->data_len = chunk_size;
            data_found = true;
        }

        if (fmt_found && data_found)
        {
            break;
        }

        offset = next_offset + (chunk_size & 1U);
    }

    if (!fmt_found || !data_found)
    {
        return ESP_ERR_NOT_FOUND;
    }

    if ((info->channels != 1U && info->channels != 2U) ||
        info->bits_per_sample != AUDIO_PROMPT_BITS_PER_SAMPLE)
    {
        return ESP_ERR_NOT_SUPPORTED;
    }

    return ESP_OK;
}

static esp_err_t audio_prompt_write_pcm(const audio_prompt_wav_info_t *info)
{
    uint8_t *stereo_buffer = NULL;
    size_t stereo_buffer_size = AUDIO_PROMPT_PCM_CHUNK_BYTES * 2U;
    size_t offset = 0;
    size_t total_written = 0;

    if (info == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    stereo_buffer = (uint8_t *)heap_caps_malloc(stereo_buffer_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (stereo_buffer == NULL)
    {
        ESP_LOGW(TAG, "alloc stereo buffer failed");
        return ESP_ERR_NO_MEM;
    }

    es8388_sai_cfg(0, 3);
    i2s_set_samplerate_bits_sample((int)info->sample_rate, I2S_BITS_PER_SAMPLE_16BIT);
    i2s_trx_start();

    while (offset < info->data_len)
    {
        size_t bytes_to_write = info->data_len - offset;

        if (info->channels == 1U)
        {
            size_t mono_bytes = bytes_to_write;
            size_t mono_offset = 0;

            if (mono_bytes > AUDIO_PROMPT_PCM_CHUNK_BYTES)
            {
                mono_bytes = AUDIO_PROMPT_PCM_CHUNK_BYTES;
            }

            mono_bytes &= ~((size_t)1U);

            while (mono_offset < mono_bytes)
            {
                stereo_buffer[mono_offset * 2U + 0U] = info->data[offset + mono_offset + 0U];
                stereo_buffer[mono_offset * 2U + 1U] = info->data[offset + mono_offset + 1U];
                stereo_buffer[mono_offset * 2U + 2U] = info->data[offset + mono_offset + 0U];
                stereo_buffer[mono_offset * 2U + 3U] = info->data[offset + mono_offset + 1U];
                mono_offset += 2U;
            }

            total_written += i2s_tx_write(stereo_buffer, (uint32_t)(mono_bytes * 2U));
            offset += mono_bytes;
        }
        else
        {
            if (bytes_to_write > stereo_buffer_size)
            {
                bytes_to_write = stereo_buffer_size;
            }

            total_written += i2s_tx_write((uint8_t *)(info->data + offset), (uint32_t)bytes_to_write);
            offset += bytes_to_write;
        }

        vTaskDelay(1);
    }

    heap_caps_free(stereo_buffer);

    ESP_LOGI(TAG, "audio pcm written: src=%uHz %uch %ubit data=%u bytes tx=%u bytes",
             (unsigned int)info->sample_rate,
             (unsigned int)info->channels,
             (unsigned int)info->bits_per_sample,
             (unsigned int)info->data_len,
             (unsigned int)total_written);
    return ESP_OK;
}

static void audio_prompt_hw_deinit(void)
{
    if (!s_audio_hw_ready)
    {
        return;
    }

    i2s_trx_stop();
    i2s_deinit();
    (void)es8388_deinit();
    xl9555_pin_write(SPK_EN_IO, 1);
    s_audio_hw_ready = false;
}

static void audio_prompt_play_embedded(const uint8_t *wav, size_t wav_len, const char *name)
{
    audio_prompt_wav_info_t info = {0};
    esp_err_t ret;
    uint32_t bytes_per_second;
    uint32_t play_time_ms;

    ret = audio_prompt_hw_init();
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "audio hw init failed for %s: %s", name, esp_err_to_name(ret));
        return;
    }

    ret = audio_prompt_parse_wav(wav, wav_len, &info);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "parse wav failed for %s: %s", name, esp_err_to_name(ret));
        audio_prompt_hw_deinit();
        return;
    }

    ESP_LOGI(TAG, "play %s wav: %uHz %uch %ubit payload=%u bytes",
             name,
             (unsigned int)info.sample_rate,
             (unsigned int)info.channels,
             (unsigned int)info.bits_per_sample,
             (unsigned int)info.data_len);

    ret = audio_prompt_write_pcm(&info);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "play wav failed for %s: %s", name, esp_err_to_name(ret));
    }

    bytes_per_second = info.sample_rate * info.channels * (info.bits_per_sample / 8U);
    play_time_ms = (bytes_per_second == 0U) ? 0U : (uint32_t)(((uint64_t)info.data_len * 1000ULL) / bytes_per_second);
    if (play_time_ms < 120U)
    {
        play_time_ms = 120U;
    }

    vTaskDelay(pdMS_TO_TICKS(play_time_ms + 120U));
    audio_prompt_hw_deinit();
}

esp_err_t audio_prompt_init(void)
{
    return ESP_OK;
}

void audio_prompt_play_success(void)
{
    audio_prompt_play_embedded(audio_prompt_success_wav_start,
                               (size_t)(audio_prompt_success_wav_end - audio_prompt_success_wav_start),
                               "success");
}

void audio_prompt_play_failed(void)
{
    audio_prompt_play_embedded(audio_prompt_failed_wav_start,
                               (size_t)(audio_prompt_failed_wav_end - audio_prompt_failed_wav_start),
                               "failed");
}

void audio_prompt_play_result(bool success)
{
    if (success)
    {
        audio_prompt_play_success();
    }
    else
    {
        audio_prompt_play_failed();
    }
}
