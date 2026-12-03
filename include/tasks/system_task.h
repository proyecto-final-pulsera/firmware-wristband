#pragma once
#include <mbed.h>
#include <stdint.h>
#include "tasks/app_messages.h"
#include "utils/message_queue.h"
#include "app/config.h"

#define PERIODIC_KEEP_ALIVE       0x01
#define PERIODIC_METRICS          0x02

class BHI260Driver;
class BtnRst;
class BtnInterfaz;
class MotionRepository;
class NoMotionRepository;
class WristOffRepository;

enum TestState {
    WAIT_MOTION,
    WAIT_STILLgit 
};

class SystemTask {
    // Permitimos que el SystemTask orqueste y envie mensajes a esta tarea

private:
    SystemTask() : _thread(osPriorityNormal, STACK_SIZE_SYSTEM_TASK) {}
    ~SystemTask() {}

    // Evitar copias
    SystemTask(const SystemTask&) = delete;
    SystemTask& operator=(const SystemTask&) = delete;

    rtos::Thread _thread;
    MessageQueue<AppMessage, SYSTEM_TASK_QUEUE_SIZE> _system_task_queue;

    // --- Ticker Maestro Único (ISR) ---
    mbed::Ticker _masterTicker;
    /// @brief ISR del ticker maestro: supervisa el watchdog BHI, dispara el PMIC y programa keep-alive y métricas.
    void onMasterTick();

    /// @brief Habilita o deshabilita el envío periódico de keep-alive en el ticker maestro.
    void setKeepAliveTimer(bool enable);
    /// @brief Habilita o deshabilita el envío periódico de métricas en el ticker maestro.
    void setMetricsTimer(bool enable);
    /// @brief Activa o desactiva el subsistema BHI260AP y reinicia su MDE al reactivarse.
    void setBhiActive(bool enable);
    
    // --- Variables para la MDE del BHI260 ---
    enum BhiMdeState {
        // --- Estado de Reposo Base ---
        STATE_IDLE_SLEEP,

        // --- 1. Inicialización Post-Dormida ---
        WAKEUP_WAIT_FIRST_FIFO_UPDATE,
        WAKEUP_WAIT_SECOND_FIFO_UPDATE,
        WAKEUP_WAIT_PROCESS_RESULT,

        // --- 2. Estados de Régimen (Monitoreo Continuo) ---
        REGIME_WAIT_FIFO_IRQ,
        REGIME_WAIT_FIFO_UPDATE,
        REGIME_WAIT_PROCESS_RESULT,

        // --- 3. Estados para Poner a Dormir (Verificación de Inmovilidad) ---
        SLEEP_WAIT_VERIFICATION_IRQ,
        SLEEP_WAIT_FIFO_UPDATE,
        SLEEP_WAIT_PROCESS_RESULT
    };
    BhiMdeState _bhi_mde_state = STATE_IDLE_SLEEP;
    uint8_t _bhi_disconnect_counter = 0;

    enum OffWristMdeState : uint8_t {
        STATE_WRIST_ON = 0,
        STATE_WRIST_SUSPECTED,
        STATE_WRIST_OFF
    };
    OffWristMdeState _off_wrist_mde_state = STATE_WRIST_ON;
    bool _flag_bhi_irq = false;
    bool _flag_bhi_updated = false;
    bool _flag_imu_processed = false;
    bool _flag_bhi_wdg_irq_stuck = false;
    bool _flag_bhi_wdg_silent = false;
    uint8_t _last_imu_flags = 0;
    bool _flag_process_full_buffer = false;
    uint32_t _delayed_tx_count = 0;

    // --- Contadores del Ticker Maestro y Watchdog BHI ---
    volatile uint32_t _wdg_dispatched_activity_count = 0;
    uint8_t _keep_alive_ticks = 0;
    uint8_t _metrics_ticks = 0;
    uint8_t _periodic_timers_mask = 0;

    // --- Estados y Flags para la MDE de Control / Interfaz de Usuario ---
    enum SystemUiState : uint8_t {
        STATE_SYS_RESET = 0,
        STATE_SYS_BLE_DISCONNECTED,
        STATE_SYS_PANIC,
        STATE_SYS_FALL,
        STATE_SYS_MEDICATION,
        STATE_SYS_CHARGING,
        STATE_SYS_NO_INTERNET,
        STATE_SYS_LOW_BATTERY,
        STATE_SYS_CONNECTED
    };
    SystemUiState _sys_ui_state = STATE_SYS_RESET;
    SystemUiState _prev_sys_ui_state = STATE_SYS_RESET;

    // Flags de condiciones del sistema (persisten según estado de periféricos/alertas)
    bool _flag_ble_connected = false;
    bool _flag_panic_active = false;
    bool _flag_fall_active = false;
    bool _flag_medication_active = false;
    bool _flag_charging_active = false;
    bool _flag_charger_connected_edge = false;
    bool _flag_charger_disconnected_edge = false;
    bool _flag_no_internet_active = false;
    bool _flag_low_battery_active = false;

    // Instancias de Singletons cacheadas al inicio de run()
    BHI260Driver* _bhi260 = nullptr;
    BtnRst* _btn_rst = nullptr;
    BtnInterfaz* _btn_interfaz = nullptr;
    MotionRepository* _motion_repo = nullptr;
    NoMotionRepository* _no_motion_repo = nullptr;
    WristOffRepository* _wrist_off_repo = nullptr;

    /// @brief Configura los sensores one-shot de reposo (Motion y WristOff) y drena las FIFOs para dormir.
    void armSleepSensors();
    /// @brief Bucle principal de la tarea: recibe eventos de la cola y ejecuta las MDE del sistema.
    void run();
    /// @brief Evalúa los flags de estado del sistema y calcula las transiciones de la MDE de interfaz/control.
    void updateSystemUiMde();
    /// @brief Aplica las acciones asociadas al estado actual de la MDE de interfaz (LEDs, BLE, timers y BHI).
    void applySystemUiStateActions();
    /// @brief Ejecuta la MDE principal del BHI260AP (reposo, despertar, régimen continuo y dormida).
    void updateBhiMde();
    /// @brief Ejecuta la MDE independiente de detección de pulsera quitada/colocada.
    void updateOffWristMde(bool motionDetected);
    /// @brief Actualiza las MDE de los botones físicos (reset e interfaz).
    void updateButtonsMde();

    /// @brief Envía un AppMessage a la cola de otra tarea del sistema.
    template <typename TargetTask>
    void notifyTask(uint8_t event_id, TaskId emisor_id = TASK_SYSTEM, MsgPriority priority = PRIORITY_NORMAL, uint8_t flags = 0, void* payload_ptr = nullptr, uint16_t payload_len = 0) {
        AppMessage msg;
        // Se pueden inicializar el resto en 0 o dejarlos como están si no se usan
        msg.event_id = event_id;
        msg.emisor_id = emisor_id;
        msg.priority_level = priority;
        msg.flags = flags;
        msg.payload_ptr = payload_ptr;
        msg.payload_len = payload_len;
        TargetTask::getInstance().sendMsg(&msg);
    }

public: // API Publica: Todas las tareas pueden reportar al SystemTask
    // Protegido: Solo los 'friend' (como SystemTask) pueden encolar trabajos aca.
    // Garantiza que nadie salte el esquema arquitectonico por error.
    /// @brief Encola un mensaje en el mailbox de SystemTask.
    bool sendMsg(AppMessage* msg);

public:
    // Comandos y eventos exclusivos de esta tarea
    enum EventId : uint8_t {
        CMD_PROCESS_ALARM,
        CMD_UPDATE_STATE,
        EVT_BATTERY_LOW,
        EVT_BATTERY_OK,
        EVT_CHARGER_CONNECTED,
        EVT_CHARGER_DISCONNECTED,
        EVT_BLE_CONNECTED,
        EVT_BLE_DISCONNECTED,
        EVT_INTERNET_CONNECTED,
        EVT_INTERNET_DISCONNECTED,
        EVT_MEDICATION_NOTIF,
        EVT_FALL_DETECTED,
        EVT_BUTTON_IRQ,
        BHI_UPDATED,
        EVT_BHI_INTERRUPT,
        EVT_TX_DELAYED,
        EVT_IMU_PROCESSED,
        EVT_BHI_WDG_IRQ_STUCK,
        EVT_BHI_WDG_SILENT,
    };

    /// @brief Devuelve la cantidad acumulada de transmisiones demoradas (EVT_TX_DELAYED).
    uint32_t getDelayedTxCount() const { return _delayed_tx_count; }

    /// @brief Devuelve la instancia singleton de SystemTask.
    static SystemTask& getInstance() {
        static SystemTask instance;
        return instance;
    }

    /// @brief Inicializa el hilo de SystemTask y arranca el ticker maestro.
    void init();
};
