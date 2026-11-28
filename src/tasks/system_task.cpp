#include "tasks/system_task.h"
#include "mbed.h"
#include "tasks/comm_link_task.h"
#include "drivers/bhi260_driver.h"
#include "repositories/event_repository.h"
#include "tasks/notify_telemetry_task.h"

#include "tasks/alarms_events_task.h"
#include "drivers/button_driver.h"
#include "utils/debug.h"
#include "Arduino_BHY2.h"
#include "drivers/battery_driver.h"
extern BoschSensortec sensortec;

void SystemTask::init() {
    osStatus stat = _thread.start(mbed::callback(this, &SystemTask::run));
    if (stat != osOK) {
        DEBUG_PRINT("[ERROR] SystemTask: Fallo al iniciar hilo (codigo ");
        DEBUG_PRINT((int)stat);
        DEBUG_PRINTLN(" - Memoria insuficiente)");
    }
}

bool SystemTask::sendMsg(AppMessage* msg) {
    return _system_task_queue.send(msg);
}

void SystemTask::setKeepAliveTimer(bool enable) {
    if (enable) {
        _keepAliveTicker.attach(mbed::callback(this, &SystemTask::onKeepAliveTick), std::chrono::seconds(KEEP_ALIVE_PERIOD_SEC));
    } else {
        _keepAliveTicker.detach();
    }
}

void SystemTask::setMetricsTimer(bool enable) {
    if (enable) {
        _metricsTicker.attach(mbed::callback(this, &SystemTask::onMetricsTick), std::chrono::seconds(METRICS_PERIOD_SEC));
    } else {
        _metricsTicker.detach();
    }
}

void SystemTask::setOffWristTimer(bool enable) {
    if (enable) {
        _offWristTicker.attach(mbed::callback(this, &SystemTask::onOffWristTick), std::chrono::seconds(OFF_WRIST_PROBE_INTERVAL_SEC));
    } else {
        _offWristTicker.detach();
    }
}

void SystemTask::setBhiActive(bool enable) {
    if (!enable) {
        _bhi260->disableInterrupt();
        _bhi260->setActive(false);
        _bhi_mde_state = STATE_IDLE_SLEEP;
        _bhi_disconnect_counter = 0;
        _flag_bhi_irq = false;
        _flag_bhi_updated = false;
        _flag_imu_processed = false;
        _flag_probe_off_wrist = false;
        return;
    }

    // Si ya estaba activo (ej. cambio entre estados activos), no reiniciamos la MDE del BHI
    if (_bhi260->isActive()) {
        return;
    }

    // Transicion inactivo -> activo: destrabar INT, re-armar gesto de movimiento y reiniciar MDE en IDLE_SLEEP
    _bhi260->disableInterrupt();
    _bhi260->disableNonWakeupFIFO();

    _motion_repo->clearEventFlag();
    _no_motion_repo->clearEventFlag();
    _motion_repo->begin(1.0f, 0);

    _bhi260->flushFIFOs();
    _motion_repo->clearEventFlag();
    _no_motion_repo->clearEventFlag();

    _bhi_mde_state = STATE_IDLE_SLEEP;
    _bhi_disconnect_counter = 0;
    _flag_bhi_irq = false;
    _flag_bhi_updated = false;
    _flag_imu_processed = false;
    _flag_probe_off_wrist = false;

    _bhi260->setActive(true);
    _bhi260->enableInterrupt();
}

void SystemTask::onKeepAliveTick() {
    // Desde la ISR del Ticker, metemos el evento a CommLinkTask
    notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_KEEP_ALIVE, TASK_SYSTEM, PRIORITY_LOW);
}

void SystemTask::onMetricsTick() {
    // Desde la ISR del Ticker, metemos el evento a NotifyTelemetryTask
    notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_NOTIF_ACTIVITY_DATA, TASK_SYSTEM, PRIORITY_LOW);
}

void SystemTask::onOffWristTick() {
    notifyTask<SystemTask>(CMD_PROBE_OFF_WRIST, TASK_SYSTEM, PRIORITY_LOW);
}

static const char* sysUiStateToString(uint8_t state) {
    switch (state) {
        case 0: return "STATE_SYS_RESET";
        case 1: return "STATE_SYS_BLE_DISCONNECTED";
        case 2: return "STATE_SYS_PANIC";
        case 3: return "STATE_SYS_FALL";
        case 4: return "STATE_SYS_MEDICATION";
        case 5: return "STATE_SYS_CHARGING";
        case 6: return "STATE_SYS_NO_INTERNET";
        case 7: return "STATE_SYS_LOW_BATTERY";
        case 8: return "STATE_SYS_CONNECTED";
        default: return "UNKNOWN";
    }
}

void SystemTask::run() {
    AppMessage msg;
    _bhi260 = BHI260Driver::getInstance();
    _btn_rst = BtnRst::getInstance();
    _btn_interfaz = BtnInterfaz::getInstance();
    _motion_repo = MotionRepository::getInstance();
    _no_motion_repo = NoMotionRepository::getInstance();
    CommLinkTask& comm_task = CommLinkTask::getInstance();
    
    DEBUG_PRINTLN("Tarea Sys iniciada - MODO RESET INICIAL");

    // Estado inicial en Reset: sin timers ni adquisición BHI
    _sys_ui_state = STATE_SYS_RESET;
    _prev_sys_ui_state = STATE_SYS_RESET;
    _flag_ble_connected = comm_task.isAuthenticated();
    setBhiActive(false);
    setKeepAliveTimer(false);
    setMetricsTimer(false);
    setOffWristTimer(false);
    notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_LED_STOP);
    notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_STOP);

    unsigned long last_mde_print_ms = millis();

    while (true) {
        // Timeout condicional: si algún botón está procesando su MDE, iteramos cada 10ms.
        // Si no hay nada en curso, despertamos cada 1000ms para el print de debug de la MDE.
        uint32_t timeout = (_btn_rst->isProcessing() || _btn_interfaz->isProcessing()) ? 10 : 1000;

        if (_system_task_queue.receive(&msg, timeout)) {
            switch (msg.event_id) {
                case EVT_BUTTON_IRQ:
                    // El propio driver ya activó su flag interno en onInterrupt(); este evento solo despierta la tarea
                    break;
                case EVT_BLE_CONNECTED:
                    _flag_ble_connected = true;
                    break;
                case EVT_BLE_DISCONNECTED:
                    _flag_ble_connected = false;
                    break;
                case EVT_CHARGER_CONNECTED:
#ifdef DEBUG
                    _flag_charging_active = false;
#else
                    _flag_charging_active = true;
#endif
                    _flag_charger_connected_edge = true;
                    break;
                case EVT_CHARGER_DISCONNECTED:
                    _flag_charging_active = false;
                    _flag_charger_disconnected_edge = true;
                    break;
                case EVT_BATTERY_LOW:
                    _flag_low_battery_active = true;
                    break;
                case EVT_BATTERY_OK:
                    _flag_low_battery_active = false;
                    break;
                case EVT_INTERNET_DISCONNECTED:
                    _flag_no_internet_active = true;
                    break;
                case EVT_INTERNET_CONNECTED:
                    _flag_no_internet_active = false;
                    break;
                case EVT_MEDICATION_NOTIF:
                    _flag_medication_active = true;
                    break;
                case EVT_BHI_INTERRUPT:
                    _flag_bhi_irq = true;
                    break;
                case BHI_UPDATED:
                    _flag_bhi_updated = true;
                    break;
                case EVT_IMU_PROCESSED:
                    _flag_imu_processed = true;
                    _last_imu_flags = msg.flags;
                    break;
                case CMD_PROBE_OFF_WRIST:
                    _flag_probe_off_wrist = true;
                    break;
                case EVT_TX_DELAYED:
                    _flag_process_full_buffer = true;
                    _delayed_tx_count++;
                    DEBUG_PRINTLN("[SystemTask] Recibido EVT_TX_DELAYED: Proximo procesamiento evaluara buffer completo");
                    break;
            }
        }

        // --- 1. Evaluar Maquinas de Estado de Botones (validan internamente su estado activo) ---
        updateButtonsMde();

        // --- 2. Evaluar Maquina de Estado del BHI (valida internamente si está activo y sus flags) ---
        updateBhiMde();

        // --- 3. Evaluar Maquina de Estado de Control/UI y aplicar acciones si cambió el estado ---
        updateSystemUiMde();
        applySystemUiStateActions();

        // --- 4. Debug: Imprimir estado de la MDE cada 1 segundo ---
        if ((millis() - last_mde_print_ms) >= 1000) {
            last_mde_print_ms = millis();
            DEBUG_PRINT("[SystemTask] Estado MDE: ");
            DEBUG_PRINTLN(sysUiStateToString(_sys_ui_state));
        }
    }
}

void SystemTask::updateBhiMde() {
    // Validar desde BHI260Driver si el sensor se encuentra activo
    if (!_bhi260->isActive()) {
        _flag_bhi_irq = false;
        _flag_bhi_updated = false;
        _flag_imu_processed = false;
        _flag_probe_off_wrist = false;
        return;
    }

    // Validar si hay algun evento pendiente para la MDE del BHI
    if (!(_flag_bhi_irq || _flag_bhi_updated || _flag_imu_processed || _flag_probe_off_wrist)) {
        return;
    }

    // --- Evaluacion Universal de Caida Reportada por AlarmsEventsTask ---
    if (_flag_imu_processed && (_last_imu_flags & FLAG_FALL_DETECTED)) {
        DEBUG_PRINTLN("[SystemTask] *** ALARMA: CAIDA DETECTADA ***");
        _flag_fall_active = true;
        uint8_t alarm_flags = (_last_imu_flags & FLAG_IS_WAKEUP) ? PRE_FALL_PROCESSED_FLAG : 0;
        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_FALL_SENSORS);
        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_ALARM, TASK_SYSTEM, PRIORITY_NORMAL, alarm_flags);
        _last_imu_flags &= ~FLAG_FALL_DETECTED;
    }

    switch (_bhi_mde_state) {
        // ====================================================================
        // ESTADO DE REPOSO BASE
        // ====================================================================
        case STATE_IDLE_SLEEP:
            if (_flag_bhi_irq) {
                DEBUG_PRINTLN("[BHI_MDE] IRQ recibida. IDLE_SLEEP -> WAKEUP_WAIT_FIRST_FIFO_UPDATE");
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = WAKEUP_WAIT_FIRST_FIFO_UPDATE;
            } else if (_flag_probe_off_wrist) {
                DEBUG_PRINTLN("[BHI_MDE] Sondeo Off-Wrist. IDLE_SLEEP -> OFF_WRIST_WAIT_FIFO_UPDATE");
                _bhi260->enableNonWakeupFIFO();
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = OFF_WRIST_WAIT_FIFO_UPDATE;
            }
            break;

        // ====================================================================
        // 1. ESCENARIO DE INICIALIZACION POST-DORMIDA (WAKEUP)
        // ====================================================================
        case WAKEUP_WAIT_FIRST_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                if (_motion_repo->hasEventOccurred()) {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado! Activating sensors...");
                    if (_is_device_off_wrist) {
                        DEBUG_PRINTLN("[BHI_MDE] Dispositivo vuelto a colocar (wakeup). Notificando...");
                        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_ON_WRIST);
                        _is_device_off_wrist = false;
                    }
                    _off_wrist_consecutive_count = 0;

                    // Activar non wakeup fifo
                    _bhi260->enableNonWakeupFIFO();
                    
                    // Limpiar flags
                    _motion_repo->clearEventFlag();
                    _no_motion_repo->clearEventFlag();
                    
                    // Reactivar gesto de no movimiento
                    _no_motion_repo->begin(1.0f, 0);
                    
                    // Enviar update de nuevo inmediatamente
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    
                    _bhi_mde_state = WAKEUP_WAIT_SECOND_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = STATE_IDLE_SLEEP;
                }
            }
            break;

        case WAKEUP_WAIT_SECOND_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                DEBUG_PRINTLN("[BHI_MDE] Enviando WAKEUP_PROCESS -> WAKEUP_WAIT_PROCESS_RESULT");
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU_WAKEUP);
                _flag_process_full_buffer = false;
                _bhi_mde_state = WAKEUP_WAIT_PROCESS_RESULT;
            }
            break;

        case WAKEUP_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                DEBUG_PRINTLN("[BHI_MDE] Proceso WAKEUP completado -> REGIME_WAIT_FIFO_IRQ");
                _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
            }
            break;

        // ====================================================================
        // 2. ESCENARIO DE REGIMEN (MONITOREO CONTINUO)
        // ====================================================================
        case REGIME_WAIT_FIFO_IRQ:
            if (_flag_bhi_irq) {
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
            }
            break;

        case REGIME_WAIT_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                if (_no_motion_repo->hasEventOccurred()) {
                    DEBUG_PRINTLN("[BHI_MDE] No-Movimiento BHI detectado. Iniciando pase a SLEEP...");
                    // Reactivar gesto de movimiento para despertar a futuro
                    _motion_repo->clearEventFlag();
                    _motion_repo->begin(1.0f, 0);

                    _no_motion_repo->clearEventFlag();
                    _bhi_disconnect_counter = 0;
                    _bhi_mde_state = SLEEP_WAIT_VERIFICATION_IRQ;
                } else {
                    if (_flag_process_full_buffer) {
                        DEBUG_PRINTLN("[BHI_MDE] Procesando buffer completo debido a retardo en TX");
                        notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU_WAKEUP);
                        _flag_process_full_buffer = false;
                    } else {
                        notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU);
                    }
                    _bhi_mde_state = REGIME_WAIT_PROCESS_RESULT;
                }
            }
            break;

        case REGIME_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
            }
            break;

        // ====================================================================
        // 3. ESCENARIO DE PUESTA A DORMIR (VERIFICACION DE INMOVILIDAD)
        // ====================================================================
        case SLEEP_WAIT_VERIFICATION_IRQ:
            if (_flag_bhi_irq) {
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
            }
            break;

        case SLEEP_WAIT_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                if (_flag_process_full_buffer) {
                    DEBUG_PRINTLN("[BHI_MDE] Procesando buffer completo en desconexion debido a retardo en TX");
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU_WAKEUP);
                    _flag_process_full_buffer = false;
                } else {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU);
                }
                _bhi_mde_state = SLEEP_WAIT_PROCESS_RESULT;
            }
            break;

        case SLEEP_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                if (_last_imu_flags & FLAG_NO_MOVEMENT_LOW) {
                    _bhi_disconnect_counter++;
                    DEBUG_PRINT("[BHI_MDE] Inmovilidad confirmada por magnitud. Contador: ");
                    DEBUG_PRINT(_bhi_disconnect_counter);
                    DEBUG_PRINT("/");
                    DEBUG_PRINTLN(NUM_PROCESS_POST_NOMOTION);

                    if (_bhi_disconnect_counter >= NUM_PROCESS_POST_NOMOTION) {
                        DEBUG_PRINTLN("[BHI_MDE] Desconexion completada. Entrando en Hibernacion (IDLE_SLEEP)");
                        // Entrar en hibernacion
                        _bhi260->disableNonWakeupFIFO();
                        _bhi_mde_state = STATE_IDLE_SLEEP;
                    } else {
                        _bhi_mde_state = SLEEP_WAIT_VERIFICATION_IRQ;
                    }
                } else {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado por magnitud! Abortando dormida -> REGIME_WAIT_FIFO_IRQ");
                    _motion_repo->clearEventFlag();
                    _no_motion_repo->clearEventFlag();
                    _no_motion_repo->begin(1.0f, 0);
                    _bhi_disconnect_counter = 0;
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;

        // ====================================================================
        // 4. ESCENARIO DE SONDEO OFF-WRIST
        // ====================================================================
        case OFF_WRIST_WAIT_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                if (_motion_repo->hasEventOccurred()) {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado! Abortando sondeo Off-Wrist -> REGIME_WAIT_FIFO_IRQ");
                    if (_is_device_off_wrist) {
                        DEBUG_PRINTLN("[BHI_MDE] Dispositivo vuelto a colocar. Notificando...");
                        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_ON_WRIST);
                        _is_device_off_wrist = false;
                    }
                    _motion_repo->clearEventFlag();
                    _no_motion_repo->clearEventFlag();
                    _no_motion_repo->begin(1.0f, 0);
                    _off_wrist_consecutive_count = 0;
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                } else {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU_PROBE);
                    _bhi_mde_state = OFF_WRIST_WAIT_PROCESS_RESULT;
                }
            }
            break;

        case OFF_WRIST_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                if (_last_imu_flags & FLAG_NO_MOVEMENT_HIGH) {
                    _off_wrist_consecutive_count++;
                    DEBUG_PRINT("[BHI_MDE] Inmovilidad estricta detectada. Contador: ");
                    DEBUG_PRINT(_off_wrist_consecutive_count);
                    DEBUG_PRINT("/");
                    DEBUG_PRINTLN(OFF_WRIST_CONSECUTIVE_TARGET);

                    if (_off_wrist_consecutive_count >= OFF_WRIST_CONSECUTIVE_TARGET) {
                        if (!_is_device_off_wrist) {
                            DEBUG_PRINTLN("[BHI_MDE] Dispositivo quitado confirmado! Notificando...");
                            notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_OFF_WRIST);
                            _is_device_off_wrist = true;
                        }
                    }
                    _bhi260->disableNonWakeupFIFO();
                    _bhi_mde_state = STATE_IDLE_SLEEP;
                } else {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado en sondeo Off-Wrist -> REGIME_WAIT_FIFO_IRQ");
                    if (_is_device_off_wrist) {
                        DEBUG_PRINTLN("[BHI_MDE] Dispositivo vuelto a colocar. Notificando...");
                        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_ON_WRIST);
                        _is_device_off_wrist = false;
                    }
                    _motion_repo->clearEventFlag();
                    _no_motion_repo->clearEventFlag();
                    _no_motion_repo->begin(1.0f, 0);
                    _off_wrist_consecutive_count = 0;
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;
    }

    // Limpiar flags para la proxima corrida
    _flag_bhi_irq = false;
    _flag_bhi_updated = false;
    _flag_imu_processed = false;
    _flag_probe_off_wrist = false;
}

void SystemTask::updateButtonsMde() {
    _btn_rst->updateMDE();
    _btn_interfaz->updateMDE();
}

void SystemTask::updateSystemUiMde() {
    bool btn_rst_long = _btn_rst->getLongPressed();
    bool btn_interfaz_short = _btn_interfaz->getShortPressed();
    bool btn_interfaz_long = _btn_interfaz->getLongPressed();

    // Fuera de Reset, la presión larga de btnInterfaz activa el evento de Pánico y notifica a CommLink
    if (_sys_ui_state != STATE_SYS_RESET && btn_interfaz_long) {
        _flag_panic_active = true;
        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_FALL_SENSORS);
        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_ALARM, TASK_SYSTEM, PRIORITY_NORMAL, 0);
        notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_PANIC_BTN_PRESS);
    }

    // Fuera de Reset, los flancos de conexión/desconexión del cargador generan vibración corta continua
    if (_sys_ui_state != STATE_SYS_RESET && (_flag_charger_connected_edge || _flag_charger_disconnected_edge)) {
        notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_CONTINUOUS, TASK_SYSTEM, PRIORITY_NORMAL, VIB_DURATION_2S);
    }
    _flag_charger_connected_edge = false;
    _flag_charger_disconnected_edge = false;

    switch (_sys_ui_state) {
        case STATE_SYS_RESET:
            if (!btn_rst_long)           { break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_BLE_DISCONNECTED:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_PANIC:
            // En Pánico no se permite resetear el dispositivo
            (void)btn_rst_long;
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (!btn_interfaz_short)     { break; }
            _flag_panic_active = false;
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_FALL:
            // En Caída no se permite resetear el dispositivo
            (void)btn_rst_long;
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (!btn_interfaz_short)     { break; }
            _flag_fall_active = false;
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_MEDICATION:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (!btn_interfaz_short)     { break; }
            _flag_medication_active = false;
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_CHARGING:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_NO_INTERNET:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_LOW_BATTERY:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ break; }
            _sys_ui_state = STATE_SYS_CONNECTED;
            break;

        case STATE_SYS_CONNECTED:
            if (btn_rst_long)            { _sys_ui_state = STATE_SYS_RESET;            break; }
            if (!_flag_ble_connected)    { _sys_ui_state = STATE_SYS_BLE_DISCONNECTED; break; }
            if (_flag_panic_active)      { _sys_ui_state = STATE_SYS_PANIC;            break; }
            if (_flag_fall_active)       { _sys_ui_state = STATE_SYS_FALL;             break; }
            if (_flag_medication_active) { _sys_ui_state = STATE_SYS_MEDICATION;       break; }
            if (_flag_charging_active)   { _sys_ui_state = STATE_SYS_CHARGING;         break; }
            if (_flag_no_internet_active){ _sys_ui_state = STATE_SYS_NO_INTERNET;      break; }
            if (_flag_low_battery_active){ _sys_ui_state = STATE_SYS_LOW_BATTERY;      break; }
            break;
    }
}

void SystemTask::applySystemUiStateActions() {
    if (_sys_ui_state == _prev_sys_ui_state) {
        return;
    }

    // Si salimos de Pánico, Caída o Medicación, detenemos la vibración en curso
    if (_prev_sys_ui_state == STATE_SYS_PANIC ||
        _prev_sys_ui_state == STATE_SYS_FALL ||
        _prev_sys_ui_state == STATE_SYS_MEDICATION) {
        notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_STOP);
    }

    _prev_sys_ui_state = _sys_ui_state;

    switch (_sys_ui_state) {
        case STATE_SYS_RESET:
            setBhiActive(false);
            setKeepAliveTimer(false);
            setMetricsTimer(false);
            setOffWristTimer(false);
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_LED_STOP);
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_STOP);
            break;

        case STATE_SYS_BLE_DISCONNECTED:
            setBhiActive(false);
            setKeepAliveTimer(false);
            setMetricsTimer(false);
            setOffWristTimer(false);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_BLUE | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_10S
            );
            break;

        case STATE_SYS_PANIC:
        case STATE_SYS_FALL:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
            setOffWristTimer(true);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_WHITE | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_1S
            );
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_VIBRATOR_INTERMITTENT,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                VIB_DURATION_2S
            );
            break;

        case STATE_SYS_MEDICATION:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
            setOffWristTimer(true);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_YELLOW | LED_MODE_SOLID
            );
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_VIBRATOR_INTERMITTENT,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                VIB_DURATION_7S
            );
            break;

        case STATE_SYS_CHARGING:
            setBhiActive(false);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
            setOffWristTimer(false);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_WHITE | LED_MODE_SOLID
            );
            break;

        case STATE_SYS_NO_INTERNET:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
            setOffWristTimer(true);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_RED | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_1MIN
            );
            break;

        case STATE_SYS_LOW_BATTERY:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(false);
            setOffWristTimer(true);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_RED | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_10S
            );
            break;

        case STATE_SYS_CONNECTED:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
            setOffWristTimer(true);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_GREEN | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_1MIN
            );
            break;
    }
}


