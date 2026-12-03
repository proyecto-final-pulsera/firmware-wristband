# Arquitectura de Tareas RTOS y Flujo de Datos

Este documento describe la arquitectura final de Tareas (Threads) del RTOS, detallando las responsabilidades de cada una, cómo interactúan entre sí, a qué drivers de hardware tienen acceso y qué repositorios de software utilizan para almacenar la información.

## 1. Diagrama General de Arquitectura (Interacciones)

El siguiente diagrama muestra el flujo de comunicación desde el hardware hasta las colas de mensajes (Mailboxes) de las tareas del RTOS.

```mermaid
flowchart TD
    %% HARDWARE
    subgraph HW [Hardware Físico]
        BHI260[BHI260AP IMU]
        BQ25120A[PMIC y ADC Batería]
        RGB[LED RGB]
        VIB[Motor Vibrador]
        BTNS[Botones Físicos]
        UART[UART Serial]
    end

    %% DRIVERS
    subgraph DRV [Capa de Drivers]
        BhiDrv[BHI260 Driver]
        BatDrv[Battery Driver]
        LedDrv[LED Driver]
        VibDrv[Vibrator Driver]
        BtnDrv[Button Driver]
        CommDrv[Comm Driver]
    end

    %% ISRs
    subgraph ISR_Group [Rutas de Interrupción ISR]
        HW_ISR[Pines de Interrupción]
        TICK_ISR[Timers Cíclicos Mbed]
    end

    %% REPOSITORIES
    subgraph REPO [Repositorios de Datos]
        ImuRepo[(IMU Repo)]
        PressRepo[(Pressure Repo)]
        TempRepo[(Temp Repo)]
        StepRepo[(Step Repo)]
        MotRepo[(Motion Repo)]
        NoMotRepo[(NoMotion Repo)]
    end

    %% TASKS
    subgraph TASKS [Capa RTOS - Tareas]
        SysTask[System Task]
        AlarmsTask[Alarms y Events Task]
        CommTask[Comm Link Task]
        NotifTask[Notify y Telemetry Task]
        PmicTask[PMIC Task]
    end

    %% HW to Drivers
    BHI260 <--> BhiDrv
    BQ25120A <--> BatDrv
    RGB <--> LedDrv
    VIB <--> VibDrv
    BTNS --> BtnDrv
    UART <--> CommDrv

    %% ISR to Tasks
    HW_ISR -->|Encola Evento| SysTask
    TICK_ISR -->|Encola Evento| CommTask
    TICK_ISR -->|Encola Evento| NotifTask

    %% Tasks to Tasks (Mailboxes)
    SysTask -->|Comandos MDE / Eval| AlarmsTask
    SysTask -->|Comandos UI / Leds| NotifTask
    SysTask -->|S.O.S / KeepAlive| CommTask
    AlarmsTask -->|Trama Caída / Buffer| CommTask
    NotifTask -->|Trama Batería / Métricas| CommTask

    %% Tasks to Drivers
    SysTask --> BhiDrv
    SysTask --> BtnDrv
    AlarmsTask --> BhiDrv
    CommTask --> CommDrv
    NotifTask --> LedDrv
    NotifTask --> VibDrv
    NotifTask --> BatDrv
    PmicTask --> BatDrv

    %% Tasks to Repositories
    SysTask -.->|Lee Estado| MotRepo
    SysTask -.->|Lee Estado| NoMotRepo
    AlarmsTask -.->|Escribe| ImuRepo
    AlarmsTask -.->|Escribe| PressRepo
    AlarmsTask -.->|Escribe| TempRepo
    AlarmsTask -.->|Escribe| StepRepo
    AlarmsTask -.->|Limpia| MotRepo
    AlarmsTask -.->|Limpia| NoMotRepo
  
    CommTask -.->|Lee Trama| ImuRepo
    CommTask -.->|Lee Trama| PressRepo
    CommTask -.->|Lee Trama| TempRepo
  
    NotifTask -.->|Extrae Métricas| StepRepo
```

---

## 2. Descripción de las Tareas (Threads)

A continuación, se detalla el rol, los disparadores, la comunicación y el acceso de cada tarea.

### A. System Task (`SystemTask`)

* **Rol / Responsabilidad:** Actúa como el orquestador principal (Master) del sistema. Maneja las Máquinas de Estado (MDE) del acelerómetro BHI260 para minimizar el consumo energético (hibernación y despertar) y gestiona los rebotes/estados de los botones físicos (Notificación y Pánico).
* **Disparadores y Condiciones:**
  * La tarea duerme esperando un mensaje en su buzón (Mailbox).
  * **ISRs de Hardware:** Cuando un botón se presiona o el IMU genera una interrupción, sus respectivas funciones ISR (`panic_button_isr`, `bhi_isr_handler`) inyectan un comando en el buzón de esta tarea (`CMD_EVALUATE_PANIC_BUTTON`, `EVT_BHI_INTERRUPT`).
  * **Timeouts Condicionales:** Si un botón está en pleno análisis de rebote, la tarea reemplaza la espera infinita por un _timeout_ corto (ej. 10ms) para procesar activamente las máquinas de estado locales (`updateButtonsMde()`).
* **Interacciones (Envía Mensajes a):**
  * `AlarmsEventsTask`: Le ordena drenar los buffers del IMU (`UPDATE_BUFFER_BHI`) y evaluar el algoritmo de caídas (`CMD_PROCESS_IMU`).
  * `NotifyTelemetryTask`: Le manda notificaciones para la UI (Encender/apagar LEDs).
  * `CommLinkTask`: Reporta apretadas del botón de pánico (`CMD_TX_PANIC_BTN_PRESS`).
* **ISRs de Tareas Cíclicas:** Posee Mbed Tickers (timers asíncronos por hardware) que, al agotarse su tiempo (`KEEP_ALIVE_PERIOD_SEC` o `METRICS_PERIOD_SEC`), mandan mensajes directamente al buzón de `CommLinkTask` y `NotifyTelemetryTask` respectivamente.
* **Hardware y Repositorios:** Interactúa con `BHI260Driver` (para prender/apagar FIFOs) y `ButtonDriver`. Lee los repositorios lógicos de gestos `MotionRepository` y `NoMotionRepository` para decidir transiciones de estado.

### B. Alarms & Events Task (`AlarmsEventsTask`)

* **Rol / Responsabilidad:** Ejecutar el procesamiento algorítmico y matemático complejo. Extrae los datos desde el sensor IMU (I2C) y corre la lógica (Ventana de análisis de 6 segundos) que determina si el usuario se cayó o no.
  * **Algoritmo de Detección:** Evalúa secuencialmente la fase de ingravidez (`THRESHOLD_FREE_FALL = 2000`) y la fase de impacto (`THRESHOLD_IMPACT = 7000`). La calibración del umbral de caída libre en 2000 confiere alta sensibilidad para capturar caídas dinámicas y desbalances amortiguados, minimizando drásticamente los falsos negativos sin generar falsos positivos.
* **Disparadores y Condiciones:** Duerme bloqueada de forma infinita hasta que `SystemTask` le envía un mensaje por buzón pidiéndole actualizar memoria o procesar un impacto.
* **Interacciones (Envía Mensajes a):**
  * `CommLinkTask`: Si detecta una caída u otro evento, empaqueta los datos de alerta (`CMD_TX_ALARM`) y le ordena transmitir el historial completo de sensores (`CMD_TX_FALL_SENSORS` o `CMD_TX_IMU_BUFFER`).
* **Hardware y Repositorios:** Llama recurrentemente a `BHI260Driver->getSensorData()`. Actualiza los repositorios con nuevos datos mediante `push()`: `ImuRepository`, `PressureRepository`, `TemperatureRepository`, y `StepCounterRepository`. Al escribir, `push()` adquiere brevemente el Mutex interno de cada repositorio para proteger la estructura frente a accesos concurrentes.

### C. Notify & Telemetry Task (`NotifyTelemetryTask`)

* **Rol / Responsabilidad:** Gestionar toda la retroalimentación hacia el usuario (Interfaces y Feedback) y agrupar los datos de telemetría secundaria (Métricas y Batería) antes de comunicarlos.
* **Disparadores y Condiciones:** Duerme permanentemente esperando comandos de interfaz o solicitudes de estado cíclicas. El Timer cíclico originado en `SystemTask` deposita solicitudes periódicas aquí.
* **Interacciones (Envía Mensajes a):**
  * `CommLinkTask`: Una vez que la tarea recopila los datos del estado de la batería o cuenta de pasos actual, encola mensajes (`CMD_TX_BATTERY_DATA`, `CMD_TX_METRICS`) conteniendo los _pointers_ a la memoria de esos datos para que el enlace de red los envíe hacia afuera.
* **Hardware y Repositorios:** Es la única dueña de `LedDriver` y `VibratorDriver`. También consulta a `BatteryDriver` por voltajes/estados de carga. Extrae y blanquea el conteo de pasos desde el `StepCounterRepository`.

### D. Communication Link Task (`CommLinkTask`)

* **Rol / Responsabilidad:** Encargada del envío y recepción hacia el mundo exterior (enlace UART binario estructurado con tramas y doble CRC-8). Se responsabiliza de empaquetar, calcular CRC, y asegurar la integridad en las tramas salientes.
* **Disparadores y Condiciones:** Duerme permanentemente. Únicamente se despierta cuando cualquier otra tarea del sistema le deposita un paquete (o un _pointer_ al mismo) en su Mailbox solicitando que lo transmita.
* **Interacciones:** Funciona como un _sumidero_ pasivo. Las demás tareas se comunican _hacia_ ella, pero ella solo transmite por hardware (Tx) hacia afuera.
* **Hardware y Repositorios:** Domina en exclusiva el `CommDriver`. Para tramas pesadas (como el snapshot de caída `CMD_TX_FALL_SENSORS` o `CMD_TX_IMU_BUFFER`), no duplica buffers en RAM; en su lugar, accede a la memoria contigua de `ImuRepository` y `PressureRepository` bajo un esquema de **bloqueo extendido** (`repo->lock()`), extrayendo el buffer lineal (`getLinearBufferUnprotected()`), transmitiéndolo vía `sendPayload()` y vaciando lo enviado (`fifoFlushUnprotected()`) antes de liberar el cerrojo (`repo->unlock()`).

### E. PMIC Task (`PmicTask`)

* **Rol / Responsabilidad:** Tarea simplificada de ultra-bajo consumo cuya única meta es evitar que el controlador de energía (BQ25120A) se apague por seguridad, mediante la técnica de "Watchdog Pinging".
* **Disparadores y Condiciones:** No posee mailbox ni espera mensajes de nadie. Posee un bucle infinito con un descanso (`rtos::ThisThread::sleep_for()`) de 40 segundos exactos.
* **Interacciones:** Nulas. Es una isla independiente.
* **Hardware y Repositorios:** Hace uso del `BatteryDriver` para enviar comandos I2C al PMIC.

---

## 3. Manejo de IRQs (Hardware e ISRs)

La filosofía del RTOS impone que los tiempos muertos dentro de una ISR (Interrupt Service Routine) de hardware sean nulos o mínimos, prohibiendo totalmente las llamadas I2C/UART bloqueantes.

* **Pines de Hardware (Botones e IMU):** Los rebotes de GPIO o el pin HINT del BHI260 disparan funciones en código asíncrono. Ninguna de estas funciones ejecuta lógica. Su única directiva es construir un `AppMessage` extremadamente corto y enviarlo mediante `_mailbox.try_put()` o equivalentes a la `SystemTask`. Esto saca al procesador de la IRQ inmediatamente y delega todo el cómputo pesado al entorno seguro del RTOS Threading de la System Task.
* **Ticker Maestro Único (Watchdog BHI / PMIC / Keep-Alive / Métricas):** Todos los despertares periódicos se concentran en un único `mbed::Ticker` (`_masterTicker` en `SystemTask`, base `30 s`). En su callback `onMasterTick()` (100% no bloqueante) evalúa contadores internos en orden estricto: 1) Watchdog de línea `INT` y actividad BHI (`EVT_BHI_WATCHDOG`), 2) señalización a `PmicTask` vía `Thread::flags_set` cada `1` tick (`30 s`), 3) `Keep-Alive` cada `2` ticks (`60 s`) y 4) `Métricas` cada `10` ticks (`300 s`), ambos gobernados por la máscara única `_periodic_timers_mask`.

---

## 4. Sincronización y Exclusión Mutua en Repositorios (Locks de Transmisión vs. Escritura)

Debido a que `ImuRepository` y `PressureRepository` son accedidos concurrentemente por `AlarmsEventsTask` (productor que escribe vía `push()`) y `CommLinkTask` (consumidor que lee y transmite bloques de hasta 4.8 KB):

1. **Riesgo de Inconsistencia:** Si la transmisión I/O se realizara fuera de una sección crítica, `AlarmsEventsTask` podría inyectar nuevas muestras en el buffer mientras `CommLinkTask` las transmite, corrompiendo la memoria contigua o provocando que el posterior vaciado (`fifoFlush`) destruya las muestras recién ingresadas.
2. **Patrón Atómico Lock / Unlock:** `CommLinkTask` encierra la lectura contigua, la transmisión serie y el vaciado entre `repo->lock()` y `repo->unlock()`, utilizando exclusivamente las variantes `*Unprotected()` (`getLinearBufferUnprotected()`, `fifoFlushUnprotected()`).
3. **Comportamiento en Escritura:** Si `AlarmsEventsTask` intenta escribir mediante `push()` durante el lapso de transmisión, la llamada a `rtos::ScopedMutexLock lock(_mutex)` se suspenderá automáticamente de forma transparente en el RTOS hasta que `CommLinkTask` invoque `repo->unlock()`, garantizando cero pérdida o corrupción de datos.

---

## 5. Máquina de Estados de Interfaz de Usuario (UI) y Tiempos de Control

La interfaz de usuario y el modo operativo general de la pulsera están gobernados por la MDE `updateSystemUiMde()` dentro de `SystemTask`, mientras que la ejecución física no bloqueante de los patrones lumínicos y hápticos reside exclusivamente en `NotifyTelemetryTask` (`updateLedMDE()` y `updateVibratorMDE()`). Ninguna otra tarea o driver acciona directamente `LedDriver` ni `VibratorDriver`.

### 5.1. Tiempos Configurados (Macros)

#### Ticker Maestro y Watchdog BHI (`include/app/config.h`)

| Macro                        | Valor         | Descripción                                                                                   |
| :--------------------------- | :-----------: | :-------------------------------------------------------------------------------------------- |
| `MASTER_TICK_PERIOD_SEC`     | `30 s`        | Base de tiempo única del `_masterTicker` (`< 50 s` del watchdog hardware del PMIC).           |
| `TICKS_PMIC_PING`            | `1` (`30 s`)  | Despierta `PmicTask` vía `PMIC_TICK_FLAG` para ping I2C y lectura de batería/cargador.       |
| `TICKS_KEEP_ALIVE`           | `2` (`60 s`)  | Envío de `Keep-Alive` cuando `PERIODIC_KEEP_ALIVE` está activo en `_periodic_timers_mask`.    |
| `TICKS_METRICS`              | `10` (`300 s`)| Envío de `Métricas` cuando `PERIODIC_METRICS` está activo en `_periodic_timers_mask`.         |
| `TICKS_WDG_IRQ_STUCK`        | `2` (`60 s`)  | Ticks sin actividad BHI con `INT == HIGH` para disparar `EVT_BHI_WATCHDOG (IRQ_STUCK)`.       |
| `TICKS_WDG_STATE_REVALIDATE` | `4` (`120 s`) | Ticks de silencio total BHI (`INT == LOW`) para revalidar sensores *one-shot* en la MDE.      |

#### Pulsadores (`include/drivers/button_driver.h`)

| Macro                    |         Valor         | Descripción                                                                                                                                     |
| :----------------------- | :-------------------: | :----------------------------------------------------------------------------------------------------------------------------------------------- |
| `BTN_DEBOUNCE_TIME_MS` |       `50 ms`       | Tiempo de filtrado antirebote al presionar y al soltar (`BtnRst` y `BtnInterfaz`).                                                           |
| `BTN_PRESS_TIME_MS`    | `5000 ms` (`5 s`) | Umbral único de discriminación: si se suelta antes de `5 s` dispara `shortPress()`; al cumplir `5 s` presionado dispara `longPress()`. |

#### Vibrador y LED (`include/tasks/notify_telemetry_task.h`)

| Macro                          |          Valor          | Descripción                                                                                                                                                                                     |
| :----------------------------- | :----------------------: | :----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `NOTIFY_MDE_TICK_MS`         |        `50 ms`        | Período de actualización de las MDEs de `NotifyTelemetryTask` cuando el vibrador o el parpadeo del LED están activos. Cuando ambos están inactivos, la tarea duerme con `osWaitForever`. |
| `VIB_TIME_2S_MS`             |  `2000 ms` (`2 s`)  | Duración total para vibración corta (`VIB_DURATION_2S`).                                                                                                                                     |
| `VIB_TIME_4S_MS`             |  `4000 ms` (`4 s`)  | Duración total para vibración media (`VIB_DURATION_4S`).                                                                                                                                     |
| `VIB_TIME_7S_MS`             |  `7000 ms` (`7 s`)  | Duración total para vibración larga (`VIB_DURATION_7S`).                                                                                                                                     |
| `VIB_INTERMITTENT_ON_MS`     |        `250 ms`        | Tiempo de encendido (`Ton`) por ciclo en modo vibración intermitente.                                                                                                                         |
| `VIB_INTERMITTENT_PERIOD_MS` |        `500 ms`        | Período total del ciclo en modo vibración intermitente (`250 ms` ON / `250 ms` OFF).                                                                                                       |
| `VIB_CRESCENDO_STEP_MS`      |        `100 ms`        | Paso de actualización secuencial de intensidad en modo *crescendo*.                                                                                                                           |
| `VIB_DEFAULT_MAX_STRENGTH`   |         `70 %`         | Intensidad máxima por defecto para vibración continua e intermitente.                                                                                                                          |
| `VIB_CRESCENDO_MAX_STRENGTH` |        `100 %`        | Intensidad máxima final para el modo *crescendo*.                                                                                                                                             |
| `LED_ON_TIME_300MS_MS`       |        `300 ms`        | Tiempo de encendido (`Ton`) corto del LED en modo intermitente (`LED_ON_300MS`).                                                                                                             |
| `LED_ON_TIME_1S_MS`          |  `1000 ms` (`1 s`)  | Tiempo de encendido (`Ton`) largo del LED en modo intermitente (`LED_ON_1S`).                                                                                                                |
| `LED_PERIOD_1S_MS`           |  `1000 ms` (`1 s`)  | Período de parpadeo rápido del LED (`LED_PERIOD_1S`).                                                                                                                                        |
| `LED_PERIOD_10S_MS`          | `10000 ms` (`10 s`) | Período de parpadeo medio del LED (`LED_PERIOD_10S`).                                                                                                                                         |
| `LED_PERIOD_1MIN_MS`         | `60000 ms` (`1 min`) | Período de parpadeo lento del LED (`LED_PERIOD_1MIN`).                                                                                                                                        |

---

### 5.2. Estados de la MDE del Sistema (`SystemUiState`) y Orden de Prioridad

El sistema evalúa los estados según el siguiente orden estricto de prioridad (de mayor a menor), además del estado inicial/especial de `RESET`:

|       Prioridad       | Estado (`SystemUiState`)     | Condición de Entrada                                                                                                                | Condición de Salida                                                     | LED (`CMD_LED_NOTIFY`)                                       | Vibrador (`CMD_VIBRATOR_*`)                                             |          Procesamiento BHI / Caídas (`updateBhiMde()`)          |                 Timers Cíclicos (`Metrics` / `KeepAlive`)                 |
| :-------------------: | :----------------------------- | :----------------------------------------------------------------------------------------------------------------------------------- | :----------------------------------------------------------------------- | :------------------------------------------------------------- | :------------------------------------------------------------------------ | :-----------------------------------------------------------------: | :----------------------------------------------------------------------------: |
|  **Especial**  | `STATE_SYS_RESET`            | Arranque inicial del sistema, o `btnRst` en presión larga (`>= 5 s`) desde cualquier estado **excepto** Pánico y Caída. | `btnRst` en presión larga (`>= 5 s`).                               | Apagado (`CMD_LED_STOP`)                                     | Apagado (`CMD_VIBRATOR_STOP`)                                           | **Desactivado** (`_flag_bhi_enabled = false`, FIFO apagada) |                               Todos desactivados                               |
| **1 (Máxima)** | `STATE_SYS_BLE_DISCONNECTED` | Sin enlace BLE autenticado (`!_flag_ble_connected`).                                                                               | Autenticación/conexión exitosa (`EVT_BLE_CONNECTED`).                | **Azul** intermitente (`Ton = 300 ms`, `T = 10 s`)   | —                                                                        | **Desactivado** (`_flag_bhi_enabled = false`, FIFO apagada) |                               Todos desactivados                               |
|      **2**      | `STATE_SYS_PANIC`            | `btnInterfaz` en presión larga (`>= 5 s`).                                                                                      | `btnInterfaz` en presión corta (`< 5 s`). *(Bloquea `btnRst`)*. | **Blanco** intermitente (`Ton = 300 ms`, `T = 1 s`)  | Al entrar: Intermitente corto (`2 s`). Al salir: `CMD_VIBRATOR_STOP`. |                          **Activo**                          |                                    Activos                                    |
|      **3**      | `STATE_SYS_FALL`             | Caída confirmada por `AlarmsEventsTask` (`FLAG_FALL_DETECTED`).                                                                 | `btnInterfaz` en presión corta (`< 5 s`). *(Bloquea `btnRst`)*. | **Blanco** intermitente (`Ton = 300 ms`, `T = 1 s`)  | Al entrar: Intermitente corto (`2 s`). Al salir: `CMD_VIBRATOR_STOP`. |                          **Activo**                          |                                    Activos                                    |
|      **4**      | `STATE_SYS_MEDICATION`       | Recepción de `MSG_MEDICATION_NOTIF` (`0x0D`) por comunicación.                                                                 | `btnInterfaz` en presión corta (`< 5 s`).                           | **Amarillo** continuo (`LED_MODE_SOLID`)               | Al entrar: Intermitente largo (`7 s`). Al salir: `CMD_VIBRATOR_STOP`. |                          **Activo**                          |                                    Activos                                    |
|      **5**      | `STATE_SYS_CHARGING`         | `PmicTask` detecta cargador conectado (`EVT_CHARGER_CONNECTED`).                                                                 | `PmicTask` detecta desconexión (`EVT_CHARGER_DISCONNECTED`).        | **Blanco** continuo (`LED_MODE_SOLID`)                 | Flanco de conexión y flanco de desconexión: Continuo corto (`2 s`).   | **Desactivado** (`_bhi260->setActive(false)`, FIFO apagada) |           `KeepAlive` y `Metrics` activos; `OffWrist` (BHI ID 161) apagado |
|      **6**      | `STATE_SYS_NO_INTERNET`      | Recepción de `MSG_SERVIDOR_STATUS` (`0x0E`) con payload `0x00`.                                                               | Recepción de `MSG_SERVIDOR_STATUS` (`0x0E`) con payload `0x01`.   | **Rojo** intermitente (`Ton = 300 ms`, `T = 1 min`)  | —                                                                        |                          **Activo**                          |                                    Activos                                    |
|      **7**      | `STATE_SYS_LOW_BATTERY`      | `PmicTask` detecta batería `<= 20%` (`EVT_BATTERY_LOW`).                                                                      | `PmicTask` detecta batería `> 20%` (`EVT_BATTERY_OK`).            | **Rojo** intermitente (`Ton = 300 ms`, `T = 10 s`)   | —                                                                        |                          **Activo**                          | **Pausa `Metrics`** (`setMetricsTimer(false)`); `KeepAlive` activo |
| **8 (Mínima)** | `STATE_SYS_CONNECTED`        | Enlace conectado y ninguna condición de prioridad 1–7 activa.                                                                      | Activación de cualquier condición superior o `btnRst` largo.         | **Verde** intermitente (`Ton = 300 ms`, `T = 1 min`) | —                                                                        |                          **Activo**                          |                                 Todos activos                                 |

---

### 5.3. Detalle de Procesamiento por Caso

1. **Ciclo de Ejecución en `SystemTask::run()`:**

   - La tarea lee su cola `_system_task_queue` y únicamente enciende los flags internos asociados al evento recibido (`_flag_btn_rst_long`, `_flag_btn_interfaz_short`, `_flag_btn_interfaz_long`, `_flag_ble_connected`, `_flag_charging_active`, `_flag_low_battery_active`, `_flag_no_internet_active`, `_flag_medication_active`, flags de BHI, etc.).
   - A continuación ejecuta en orden:
     1. `updateSystemUiMde()`: evalúa el estado actual dentro del `switch (_sys_ui_state)` y, si corresponde transicionar a un estado de mayor o menor prioridad, ejecuta en la propia transición los envíos a `NotifyTelemetryTask`, `CommLinkTask`, el ajuste de timers y el flag `_flag_bhi_enabled`.
     2. `updateButtonsMde()`: se ejecuta **siempre** en todos los estados para garantizar la detección de pulsaciones cortas y largas de `btnRst` y `btnInterfaz`.
     3. `updateBhiMde()`: valida al inicio de la función si `_flag_bhi_enabled` es `true` y si existen flags pendientes del BHI. Si `_flag_bhi_enabled` es `false` (estados `RESET`, `BLE_DISCONNECTED` y `CHARGING`), limpia los flags del BHI y retorna sin procesar. Si detecta una caída (`FLAG_FALL_DETECTED`), activa `_flag_fall_active = true`, envía `CMD_TX_FALL_SENSORS` y `CMD_TX_ALARM` a `CommLinkTask`, y dispara inmediatamente la transición a `STATE_SYS_FALL` en `updateSystemUiMde()`.
2. **Procesamiento No Bloqueante en `NotifyTelemetryTask`:**

   - **Vibrador (`updateVibratorMDE()`):**
     - Si llega un comando de vibración (`CMD_VIBRATOR_INTERMITTENT`, `CMD_VIBRATOR_CONTINUOUS`, `CMD_VIBRATOR_CRESCENDO`) mientras `_vib_active` es `true`, el mensaje no interrumpe la vibración actual sino que se reencola automáticamente en `_mailbox` para ejecutarse al finalizar el gesto en curso.
     - Al recibir el mensaje con el vibrador libre, solo se configuran `_vib_duration_ms`, `_vib_ton_ms`, `_vib_period_ms`, `_vib_max_strength`, `_vib_mode` y `_vib_active = true`. La propia MDE enciende el driver y gestiona los tiempos `ON`/`OFF` o los incrementos secuenciales de intensidad (`VIB_MODE_CRESCENDO`) hasta cumplir `_vib_duration_ms` o recibir `CMD_VIBRATOR_STOP`.
   - **LED (`updateLedMDE()`):**
     - Al recibir `CMD_LED_NOTIFY`, decodifica color, `Ton` (`300 ms` / `1 s`) y `Periodo` (`1 s` / `10 s` / `1 min`).
     - Si el modo es `LED_MODE_SOLID`, deja el LED encendido con `_led_active = false` para no requerir ticks periódicos.
     - Si el modo es `LED_MODE_BLINK`, activa `_led_active = true` y alterna entre `LED_STATE_ON` (durante `_led_ton_ms`) y `LED_STATE_OFF` (hasta completar `_led_period_ms`) de forma indefinida hasta recibir otro `CMD_LED_NOTIFY` o `CMD_LED_STOP`.
