#include "driver/gptimer.h"
#include "driver/gpio.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define TAG "REACTION"

#define LED_PIN    17
#define BUTTON_PIN 15

#define REACTION_TIMEOUT_US 5000000ULL  // 5 segundos em microssegundos
#define DEBOUNCE_US 200000  // 200 ms

static SemaphoreHandle_t button_sem = NULL;
static gptimer_handle_t  timer      = NULL;
static volatile bool timed_out = false;
static volatile int64_t last_press_time_us = 0;

// ─── ISR do botão ────────────────────────────────────────────────────────────
// Chamada na borda de subida do GPIO0.
// Para o timer imediatamente e sinaliza a task principal.
static void IRAM_ATTR button_isr_handler(void *arg)
{
    // Apaga o LED e sinaliza a task (timeout)
    gpio_set_level(LED_PIN, 0);

    int64_t now = esp_timer_get_time();  // microssegundos, seguro em ISR

    if ((now - last_press_time_us) < DEBOUNCE_US) {
        return;  // ignora — ainda dentro da janela de bouncing
    }
    last_press_time_us = now;

    BaseType_t higher_prio_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(button_sem, &higher_prio_task_woken);
    portYIELD_FROM_ISR(higher_prio_task_woken);
}

// ─── Callback de alarme do GPTimer ───────────────────────────────────────────
// Disparado se a pessoa não apertar o botão em 5 segundos (timeout).
static bool IRAM_ATTR timer_alarm_callback(gptimer_handle_t t,
                                           const gptimer_alarm_event_data_t *edata,
                                           void *user_ctx)
{
    timed_out = true;

    // Apaga o LED e sinaliza a task (timeout)
    gpio_set_level(LED_PIN, 0);

    BaseType_t higher_prio_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(button_sem, &higher_prio_task_woken);

    return higher_prio_task_woken;
}

void app_main(void)
{

    esp_log_level_set(TAG, ESP_LOG_VERBOSE);

    // ── Semáforo binário ─────────────────────────────────────────────────────
    button_sem = xSemaphoreCreateBinary();

    // ── GPIO: LED ────────────────────────────────────────────────────────────
    gpio_config_t led_cfg = {
        .pin_bit_mask  = 1ULL << LED_PIN,
        .mode          = GPIO_MODE_OUTPUT,
        .pull_up_en    = GPIO_PULLUP_DISABLE,
        .pull_down_en  = GPIO_PULLDOWN_DISABLE,
        .intr_type     = GPIO_INTR_DISABLE,
    };
    gpio_config(&led_cfg);
    gpio_set_level(LED_PIN, 0);

    // ── GPIO: Botão ──────────────────────────────────────────────────────────
    gpio_config_t btn_cfg = {
        .pin_bit_mask  = 1ULL << BUTTON_PIN,
        .mode          = GPIO_MODE_INPUT,
        .pull_up_en    = GPIO_PULLUP_ENABLE,   // pull-up interno — botão liga ao GND
        .pull_down_en  = GPIO_PULLDOWN_DISABLE,
        .intr_type     = GPIO_INTR_NEGEDGE,    // borda de descida com pull-up
    };
    gpio_config(&btn_cfg);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(BUTTON_PIN, button_isr_handler, NULL);

    // ── GPTimer (1 MHz → 1 µs por tick) ─────────────────────────────────────
    gptimer_config_t timer_cfg = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,  // 1 MHz
    };
    gptimer_new_timer(&timer_cfg, &timer);

    // Alarme de timeout: 5 segundos, sem auto-reload
    gptimer_alarm_config_t alarm_cfg = {
        .reload_count            = 0,
        .alarm_count             = REACTION_TIMEOUT_US,
        .flags.auto_reload_on_alarm = false,
    };
    gptimer_set_alarm_action(timer, &alarm_cfg);

    gptimer_event_callbacks_t cbs = { .on_alarm = timer_alarm_callback };
    gptimer_register_event_callbacks(timer, &cbs, NULL);

    gptimer_enable(timer);

    // ── Resolução real (para conversão exata) ─────────────────────────────────
    uint32_t resolution_hz;
    gptimer_get_resolution(timer, &resolution_hz);

    ESP_LOGI(TAG, "Iniciando jogo de reação...");

    while (1)
    {
        // 1) Espera aleatória de 1–5 s antes de acender o LED
        uint32_t wait_ms = ((esp_random() % 5) + 1) * 1000;
        ESP_LOGI(TAG, "Preparar...");
        gpio_intr_disable(BUTTON_PIN); // Desabilita interrupção do botao
        vTaskDelay(pdMS_TO_TICKS(wait_ms));

        // 2) Garante que o semáforo está "vazio" antes de começar
        // Tenta pegar o semáforo sem bloquear
        if (xSemaphoreTake(button_sem, 0) == pdTRUE) {
            // Semáforo estava dado → botão foi pressionado antes do LED
            ESP_LOGW(TAG, "TRAPAÇA DETECTADA! Botão pressionado antes do LED.");
            vTaskDelay(pdMS_TO_TICKS(2000));
            gpio_intr_enable(BUTTON_PIN);
            continue; // pula para a próxima rodada
        }

        // 3) Zera e inicia o timer, depois acende o LED
        gptimer_set_raw_count(timer, 0);
        gptimer_set_alarm_action(timer, &alarm_cfg);  // recarrega o alarme
        gptimer_start(timer);

        gpio_set_level(LED_PIN, 1);
        gpio_intr_enable(BUTTON_PIN); // habilita interrupção do botao
        ESP_LOGI(TAG, "AGORA!");

        // 4) Bloqueia aqui até a ISR do botão (ou timeout) dar o semáforo
        xSemaphoreTake(button_sem, portMAX_DELAY);

        // 5) Lê o contador — o timer já foi parado na ISR/alarme
        gptimer_stop(timer);

        if (timed_out) {
            ESP_LOGW(TAG, "Tempo esgotado!");
            timed_out = false;
        } else {
            uint64_t raw_count;
            gptimer_get_raw_count(timer, &raw_count);
            double reaction_ms = (double)raw_count / resolution_hz * 1000.0;
            ESP_LOGI(TAG, "Tempo de reação: %.2f ms", reaction_ms);
        }

        vTaskDelay(pdMS_TO_TICKS(2000));  // pausa antes da próxima rodada
    }
}