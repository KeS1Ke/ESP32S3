#include "voice_session.h"

#include "esp_heap_caps.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "model_path.h"

extern "C" {
#include "audio_input.h"
}
#include "resource_guard.h"
#include "voice_model.h"
#include "voice_pcm.h"
#include "voice_policy.h"

#include <expected>
#include <memory>
#include <span>

namespace {
constexpr size_t input_frames = 512;
constexpr uint32_t pcm_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

class ModelMapping {
public:
    ModelMapping() = default;
    ModelMapping(const ModelMapping &) = delete;
    ModelMapping &operator=(const ModelMapping &) = delete;

    [[nodiscard]] std::expected<std::span<const uint8_t>, esp_err_t> map()
    {
        const auto *partition = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "model");
        if (!partition) return std::unexpected(ESP_ERR_NOT_FOUND);

        const void *data;
        const esp_err_t err = esp_partition_mmap(partition, 0, partition->size,
                                                ESP_PARTITION_MMAP_DATA, &data, &handle_);
        if (err != ESP_OK) return std::unexpected(err);
        mapped_ = true;
        return std::span(static_cast<const uint8_t *>(data), partition->size);
    }

    ~ModelMapping()
    {
        if (mapped_) esp_partition_munmap(handle_);
    }

private:
    esp_partition_mmap_handle_t handle_{};
    bool mapped_{};
};

/* Guards only the startup allocation peak (model load + buffers + ADC start).
   Released explicitly once audio_input_start() succeeds so long listening
   sessions do not block other features from passing resource_guard_begin(). */
class StartupAdmission {
public:
    StartupAdmission() = default;
    StartupAdmission(const StartupAdmission &) = delete;
    StartupAdmission &operator=(const StartupAdmission &) = delete;
    ~StartupAdmission() { release(); }

    void release()
    {
        if (!held_) return;
        resource_guard_end();
        held_ = false;
    }

private:
    bool held_ = true;  // Construct only after resource_guard_begin succeeds.
};

class Recognizer {
public:
    Recognizer() = default;
    Recognizer(const Recognizer &) = delete;
    Recognizer &operator=(const Recognizer &) = delete;

    ~Recognizer()
    {
        if (commands_) esp_mn_commands_free();
        if (model_) iface_->destroy(model_);
        if (models_) esp_srmodel_deinit(models_);
    }

    [[nodiscard]] esp_err_t listen(std::span<const uint8_t> image, uint32_t session,
                                   const voice_session_hooks_t &hooks, StartupAdmission &admission)
    {
        models_ = srmodel_load(image.data());
        if (!models_) return ESP_FAIL;
        resource_guard_log("voice directory loaded");

        char *name = esp_srmodel_filter(models_, "mn6_cn", nullptr);
        if (!name) return ESP_ERR_NOT_FOUND;
        iface_ = esp_mn_handle_from_name(name);
        if (!iface_) return ESP_FAIL;
        if (!hooks.current(session)) return ESP_OK;
        model_ = iface_->create(name, 3000);
        if (!model_) return ESP_ERR_NO_MEM;
        resource_guard_log("voice model created");

        const int count = iface_->get_samp_chunksize(model_);
        if (iface_->get_samp_rate(model_) != 16000 || count <= 0 || count > 4096) {
            return ESP_ERR_INVALID_SIZE;
        }
        esp_err_t err = esp_mn_commands_alloc(iface_, model_);
        if (err != ESP_OK) return err;
        commands_ = true;
        for (size_t i = 0; i < k_voice_command_count; ++i) {
            err = esp_mn_commands_add(static_cast<int>(k_voice_commands[i].id),
                                      k_voice_commands[i].phrase);
            if (err != ESP_OK) return err;
        }
        if (esp_mn_commands_update() != nullptr) return ESP_FAIL;
        iface_->set_det_threshold(model_, VOICE_MIN_PROBABILITY);
        resource_guard_log("voice commands ready");

        // i2s_channel_read copies from internal DMA RAM into these CPU buffers.
        input_.reset(static_cast<int16_t *>(heap_caps_malloc(input_frames * 2 * sizeof(int16_t), pcm_caps)));
        chunk_.reset(static_cast<int16_t *>(heap_caps_malloc(static_cast<size_t>(count) * sizeof(int16_t), pcm_caps)));
        if (!input_ || !chunk_) return ESP_ERR_NO_MEM;
        if (!hooks.current(session)) return ESP_OK;
        err = audio_input_start();
        if (err != ESP_OK) return err;
        admission.release();
        hooks.listening(session);

        return capture(std::span(input_.get(), input_frames * 2),
                       std::span(chunk_.get(), static_cast<size_t>(count)), session, hooks);
    }

private:
    [[nodiscard]] esp_err_t capture(std::span<int16_t> input, std::span<int16_t> chunk,
                                    uint32_t session, const voice_session_hooks_t &hooks)
    {
        voice_pcm_t resampler{};
        size_t used = 0;
        int failures = 0;
        int64_t last = -1;
        // Drop startup ADC/DMA settling data.
        size_t settle = 4410;
        while (hooks.current(session)) {
            size_t frames = 0;
            const esp_err_t err = audio_input_read(input.data(), input.size() / 2, &frames);
            if (err != ESP_OK && err != ESP_ERR_TIMEOUT) return hooks.current(session) ? err : ESP_OK;
            if (frames == 0) {
                if (++failures >= 10) return hooks.current(session) ? ESP_ERR_TIMEOUT : ESP_OK;
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            failures = 0;
            for (size_t i = 0; i < frames; ++i) {
                if (settle) {
                    --settle;
                    continue;
                }
                if (!voice_pcm_push(&resampler, input[i * 2], &chunk[used])) continue;
                if (++used != chunk.size()) continue;
                used = 0;
                if (!hooks.current(session)) break;
                const auto detected = iface_->detect(model_, chunk.data());
                if (detected == ESP_MN_STATE_DETECTED) {
                    const auto *results = iface_->get_results(model_);
                    const int64_t now = esp_timer_get_time();
                    if (results && results->num > 0 &&
                        voice_candidate_valid(results->command_id[0], results->prob[0], now, last) &&
                        hooks.dispatch(session, results->command_id[0])) last = now;
                    iface_->clean(model_);
                } else if (detected == ESP_MN_STATE_TIMEOUT) {
                    iface_->clean(model_);
                }
            }
        }
        return ESP_OK;
    }

    srmodel_list_t *models_{};
    const esp_mn_iface_t *iface_{};
    model_iface_data_t *model_{};
    bool commands_{};
    std::unique_ptr<int16_t[], decltype(&heap_caps_free)> input_{nullptr, heap_caps_free};
    std::unique_ptr<int16_t[], decltype(&heap_caps_free)> chunk_{nullptr, heap_caps_free};
};
}

esp_err_t voice_session_run(uint32_t session, const voice_session_hooks_t *hooks)
{
    ModelMapping model;
    const auto image = model.map();
    if (!image) return image.error();
    if (!voice_model_valid(image->data(), image->size())) return ESP_ERR_INVALID_SIZE;

    const esp_err_t admitted = resource_guard_begin(RESOURCE_VOICE);
    if (admitted != ESP_OK) return admitted;
    StartupAdmission admission;
    esp_err_t result;
    {
        Recognizer recognizer;
        result = recognizer.listen(*image, session, *hooks, admission);
        const esp_err_t stopped = hooks->stop_input();
        if (stopped != ESP_OK) result = stopped;
    }
    resource_guard_log("voice model released");
    return result;
}
