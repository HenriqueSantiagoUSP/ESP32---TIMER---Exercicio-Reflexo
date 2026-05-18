# ESP32 Reaction Timer

Projeto embarcado para medir o **tempo de reação humana** usando ESP32. Um LED acende após um intervalo aleatório de 1 a 5 segundos, e o usuário deve pressionar um botão o mais rápido possível. O tempo entre o LED acender e o botão ser pressionado é medido com precisão de microssegundos via **GPTimer**.

---

## Sumário

- [ESP32 Reaction Timer](#esp32-reaction-timer)
  - [Sumário](#sumário)
  - [Hardware necessário](#hardware-necessário)
  - [Pinagem](#pinagem)
  - [Como funciona](#como-funciona)
    - [Fase 1 — Espera aleatória](#fase-1--espera-aleatória)
    - [Fase 2 — Estímulo e cronometragem](#fase-2--estímulo-e-cronometragem)
    - [Fase 3 — Detecção e resultado](#fase-3--detecção-e-resultado)
  - [Arquitetura do software](#arquitetura-do-software)
    - [Semáforo binário (`button_sem`)](#semáforo-binário-button_sem)
    - [GPTimer (1 MHz)](#gptimer-1-mhz)
    - [ISR do botão (`button_isr_handler`)](#isr-do-botão-button_isr_handler)
  - [Fluxo de execução](#fluxo-de-execução)
  - [Configuração e build](#configuração-e-build)
    - [Pré-requisitos](#pré-requisitos)
    - [Build e flash](#build-e-flash)
    - [Dependências (`CMakeLists.txt`)](#dependências-cmakeliststxt)
  - [Saída esperada](#saída-esperada)

---

## Hardware necessário

| Componente | Quantidade |
|---|---|
| ESP32 (qualquer variante) | 1 |
| LED + resistor (~330 Ω) | 1 |
| Botão push-button | 1 |

---

## Pinagem

| Sinal | GPIO |
|---|---|
| LED | 43 |
| Botão | 0 |

> **Nota:** O GPIO 0 usa o pull-up interno do ESP32. O botão deve ser ligado entre o pino e o **GND**. Se o seu hardware usar pull-down com o botão ligado ao VCC, troque `NEGEDGE` → `POSEDGE` e `PULLUP_ENABLE` → `PULLDOWN_ENABLE` na configuração do GPIO.

---

## Como funciona

O projeto implementa um jogo de reação em três fases por rodada:

### Fase 1 — Espera aleatória
Ao iniciar cada rodada, o firmware sorteia um intervalo entre **1 e 5 segundos** usando `esp_random()`. Durante esse tempo o LED permanece apagado e o usuário não sabe quando o estímulo virá — evitando que ele antecipe o aperto.

```
"Preparar..."
```

### Fase 2 — Estímulo e cronometragem
Quando o intervalo termina, o **GPTimer é zerado e iniciado** e o **LED acende** simultaneamente. O timer conta em microssegundos (resolução de 1 MHz). Um alarme é armado para **5 segundos** — caso o usuário não responda, é considerado timeout.

```
"AGORA!"
```

### Fase 3 — Detecção e resultado
A **ISR do botão** (borda de descida no GPIO 0) para o timer imediatamente e sinaliza a task principal via semáforo binário. O valor congelado no contador é lido e convertido para milissegundos.

```
"Tempo de reação: 243.17 ms"
```

Se o alarme de timeout disparar antes do botão ser pressionado, o LED apaga automaticamente e a rodada é encerrada como falha.

```
"Tempo esgotado! Muito lento."
```

---

## Arquitetura do software

O projeto usa três mecanismos do ESP-IDF/FreeRTOS trabalhando em conjunto:

```
┌─────────────────────────────────────────────────────┐
│                      app_main                        │
│                  (task principal)                    │
│                                                      │
│  vTaskDelay ──► LED ON ──► gptimer_start()           │
│                                │                     │
│           xSemaphoreTake() ◄───┘  (bloqueia aqui)   │
│                  │                                   │
│     ┌────────────┴────────────┐                      │
│     │                         │                      │
│  ISR botão               Callback alarme             │
│  (GPIO NEGEDGE)          (timeout 5s)                │
│     │                         │                      │
│  gptimer_stop()          gptimer_stop()              │
│  xSemaphoreGiveFromISR() xSemaphoreGiveFromISR()     │
│     │                         │                      │
│     └────────────┬────────────┘                      │
│                  │                                   │
│        task desbloqueia                              │
│        lê raw_count → calcula ms                     │
└─────────────────────────────────────────────────────┘
```

### Semáforo binário (`button_sem`)
É o ponto de sincronização central. A task principal fica **suspensa** em `xSemaphoreTake(button_sem, portMAX_DELAY)` — sem consumir CPU — até que a ISR ou o callback de alarme chame `xSemaphoreGiveFromISR()`.

Um `xSemaphoreTake(button_sem, 0)` sem bloqueio é executado logo antes de cada rodada para garantir que o semáforo está vazio, descartando possíveis sinais espúrios de bouncing do botão.

### GPTimer (1 MHz)
Configurado com resolução de **1 µs por tick**. É iniciado imediatamente antes de o LED acender para maximizar a precisão. A leitura do contador ocorre **após** o timer ser parado pela ISR, garantindo que o valor reflete exatamente o instante do aperto.

| Parâmetro | Valor |
|---|---|
| Fonte de clock | `GPTIMER_CLK_SRC_DEFAULT` |
| Direção | Crescente (`COUNT_UP`) |
| Resolução | 1.000.000 Hz (1 µs/tick) |
| Alarme de timeout | 5.000.000 ticks (5 s) |
| Auto-reload | Desativado |

### ISR do botão (`button_isr_handler`)
Registrada via `gpio_isr_handler_add()`. Executa em contexto de interrupção com a anotação `IRAM_ATTR`, garantindo que reside na RAM interna e não sofre cache miss. Para o timer na primeira instrução para congelar o contador o mais cedo possível.

---

## Fluxo de execução

```
INÍCIO
  │
  ▼
Inicializa GPIO (LED + Botão)
Instala serviço de ISR
Cria GPTimer + registra callbacks
Cria semáforo binário
  │
  ▼
╔══════════════════════════════╗
║         LOOP PRINCIPAL       ║
╠══════════════════════════════╣
║                              ║
║  Sorteia espera (1–5 s)      ║
║  vTaskDelay(espera)          ║
║         │                    ║
║  Limpa semáforo              ║
║  Zera e configura alarme     ║
║  gptimer_start()             ║
║  LED ON                      ║
║         │                    ║
║  xSemaphoreTake() ◄─ BLOQUEIA║
║         │                    ║
║    ┌────┴─────┐              ║
║    │          │              ║
║  Botão    Timeout            ║
║  pressionado  (5s)           ║
║    │          │              ║
║    └────┬─────┘              ║
║         │                    ║
║  LED OFF                     ║
║  Lê raw_count                ║
║  Exibe resultado             ║
║  vTaskDelay(2s)              ║
║         │                    ║
║         └──────► (repete)    ║
╚══════════════════════════════╝
```

---

## Configuração e build

### Pré-requisitos
- [ESP-IDF v5.x](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/)
- Toolchain para ESP32 configurada

### Build e flash

```bash
# Na raiz do projeto
idf.py set-target esp32s3       # ou esp32, esp32c3, etc.
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

### Dependências (`CMakeLists.txt`)
Nenhuma componente externa é necessária. Todas as APIs usadas (`driver/gptimer.h`, `driver/gpio.h`, `esp_random.h`) fazem parte do ESP-IDF.

---

## Saída esperada

```
I (312) REACTION: Iniciando jogo de reação...
I (312) REACTION: Preparar... (aguardando 3000 ms)
I (3312) REACTION: AGORA!
I (3555) REACTION: Tempo de reação: 243.17 ms
I (5555) REACTION: Preparar... (aguardando 1000 ms)
I (6555) REACTION: AGORA!
I (11555) REACTION: Tempo esgotado! Muito lento.
```

---
