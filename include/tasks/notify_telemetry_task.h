#pragma once
#include <mbed.h>
#include <stdint.h>
#include "tasks/app_messages.h"
#include "utils/message_queue.h"
#include "tasks/comm_link_task.h" // Para MetricsData
#include "repositories/event_repository.h"
#include "app/config.h"

class VibratorDriver;
class LedDriver;
class BatteryDriver;
class StepCounterRepository;

// Tick de actualización de las MDEs de notificación (en ms)
#define NOTIFY_MDE_TICK_MS              50

// Tiempos del vibrador (en ms)
#define VIB_TIME_2S_MS                  2000
#define VIB_TIME_4S_MS                  4000
#define VIB_TIME_7S_MS                  7000
#define VIB_INTERMITTENT_ON_MS          250
#define VIB_INTERMITTENT_PERIOD_MS      500
#define VIB_CRESCENDO_STEP_MS           100

// Intensidades máximas por defecto del vibrador (0 a 100)
#define VIB_DEFAULT_MAX_STRENGTH        70
#define VIB_CRESCENDO_MAX_STRENGTH      100

// Modos de reproducción del vibrador para la MDE
#define VIB_MODE_NONE                   0x00
#define VIB_MODE_INTERMITTENT           0x01
#define VIB_MODE_CONTINUOUS             0x02
#define VIB_MODE_CRESCENDO              0x04

// Tiempos del LED (en ms)
#define LED_ON_TIME_300MS_MS            300
#define LED_ON_TIME_1S_MS               1000
#define LED_PERIOD_1S_MS                1000
#define LED_PERIOD_10S_MS               10000
#define LED_PERIOD_1MIN_MS              60000

// Macros de decodificación de flags
#define DECODE_VIBRATOR_DURATION(flags) \
    (((flags) & VIB_DURATION_4S) ? VIB_TIME_4S_MS : \
    (((flags) & VIB_DURATION_7S) ? VIB_TIME_7S_MS : VIB_TIME_2S_MS))

#define DECODE_LED_ON_TIME(flags) \
    ((((flags) & LED_ON_MASK) == LED_ON_1S) ? LED_ON_TIME_1S_MS : LED_ON_TIME_300MS_MS)

#define DECODE_LED_PERIOD(flags) \
    ((((flags) & LED_PERIOD_MASK) == LED_PERIOD_1MIN) ? LED_PERIOD_1MIN_MS : \
    ((((flags) & LED_PERIOD_MASK) == LED_PERIOD_10S) ? LED_PERIOD_10S_MS : LED_PERIOD_1S_MS))

// Estructuras de datos a compartir 
struct BatteryData {
    uint8_t charge_percent;
    bool is_charging;
};

class NotifyTelemetryTask {
    friend class SystemTask;
    friend class CommLinkTask;

private:
    NotifyTelemetryTask()
        : _thread(osPriorityNormal, STACK_SIZE_NOTIFY_TELEMETRY_TASK),
          _vib_state(VIB_STATE_IDLE),
          _vib_active(false),
          _vib_mode(VIB_MODE_NONE),
          _vib_max_strength(0),
          _vib_start_ms(0),
          _vib_cycle_ms(0),
          _vib_duration_ms(0),
          _vib_ton_ms(0),
          _vib_period_ms(0),
          _vib_crescendo_step(0),
          _led_state(LED_STATE_IDLE),
          _led_active(false),
          _led_cycle_ms(0),
          _led_ton_ms(0),
          _led_period_ms(0) {}
    ~NotifyTelemetryTask() {}
    NotifyTelemetryTask(const NotifyTelemetryTask&) = delete;
    NotifyTelemetryTask& operator=(const NotifyTelemetryTask&) = delete;

    enum VibratorState : uint8_t {
        VIB_STATE_IDLE = 0,
        VIB_STATE_ON,
        VIB_STATE_OFF
    };

    enum LedMdeState : uint8_t {
        LED_STATE_IDLE = 0,
        LED_STATE_ON,
        LED_STATE_OFF
    };

    rtos::Thread _thread;
    MessageQueue<AppMessage, TASK_QUEUE_SIZE> _mailbox;
    
    // Instancias estáticas (Compartidas mediante punteros y payload_len)
    static BatteryData _shared_battery_data;
    static MetricsData _shared_metrics_data;

    // Estado MDE del vibrador (parametrizada por Ton, Periodo, Duración y Max Strength)
    VibratorState _vib_state;
    bool _vib_active;
    uint8_t _vib_mode;
    uint8_t _vib_max_strength;
    uint32_t _vib_start_ms;
    uint32_t _vib_cycle_ms;
    uint32_t _vib_duration_ms;
    uint32_t _vib_ton_ms;
    uint32_t _vib_period_ms;
    uint32_t _vib_crescendo_step;

    // Estado MDE del LED (parametrizada por Ton y Periodo)
    LedMdeState _led_state;
    bool _led_active;
    uint32_t _led_cycle_ms;
    uint32_t _led_ton_ms;
    uint32_t _led_period_ms;

    // Instancias de Singletons cacheadas al inicio de run()
    VibratorDriver* _vibrador = nullptr;
    LedDriver* _led = nullptr;
    BatteryDriver* _battery = nullptr;
    StepCounterRepository* _step_repo = nullptr;

    void run();
    void updateMetrics();

    // Actualización no bloqueante de las MDEs
    void updateVibratorMDE();
    void stopVibrator();
    void updateLedMDE();
    void stopLed();

protected:
    bool sendMsg(AppMessage* msg);

    template <typename TargetTask>
    void notifyTask(uint8_t event_id, TaskId emisor_id = TASK_NOTIFY_TELEMETRY, MsgPriority priority = PRIORITY_NORMAL, void* payload_ptr = nullptr, uint16_t payload_len = 0) {
        AppMessage msg;
        msg.event_id = event_id;
        msg.emisor_id = emisor_id;
        msg.priority_level = priority;
        msg.flags = 0;
        msg.payload_ptr = payload_ptr;
        msg.payload_len = payload_len;
        TargetTask::getInstance().sendMsg(&msg);
    }

public:
    enum EventId : uint8_t {
        CMD_VIBRATOR_INTERMITTENT, // flag = tiempo (VibratorDurationFlags)
        CMD_VIBRATOR_CONTINUOUS,   // flag = tiempo (VibratorDurationFlags)
        CMD_VIBRATOR_CRESCENDO,    // flag = tiempo (VibratorDurationFlags)
        CMD_VIBRATOR_STOP,         // detiene el vibrador y limpia la MDE
        CMD_LED_NOTIFY,            // flag = color / modo / tiempo on / periodo (LedNotifyFlags)
        CMD_LED_STOP,              // detiene el LED y limpia la MDE
        CMD_KEEP_ALIVE_ENA,
        CMD_KEEP_ALIVE_DES,
        CMD_FORCE_KEEP_ALIVE,
        CMD_NOTIF_BATTERY_DATA,
        CMD_NOTIF_ACTIVITY_DATA
    };

    static NotifyTelemetryTask& getInstance() {
        static NotifyTelemetryTask instance;
        return instance;
    }

    void init();
};
