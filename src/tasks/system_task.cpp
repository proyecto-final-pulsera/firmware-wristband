#include "tasks/system_task.h"
#include "mbed.h"
#include "tasks/comm_link_task.h"
#include "drivers/bhi260_driver.h"
#include "repositories/event_repository.h"
#include "tasks/notify_telemetry_task.h"
#include "tasks/pmic_task.h"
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
        _periodic_timers_mask |= PERIODIC_KEEP_ALIVE;
    } else {
        _periodic_timers_mask &= ~PERIODIC_KEEP_ALIVE;
    }
    _keep_alive_ticks = 0;
}

void SystemTask::setMetricsTimer(bool enable) {
    if (enable) {
        _periodic_timers_mask |= PERIODIC_METRICS;
    } else {
        _periodic_timers_mask &= ~PERIODIC_METRICS;
    }
    _metrics_ticks = 0;
}

void SystemTask::armSleepSensors() {
    _bhi260->disableInterrupt();
    _bhi260->disableNonWakeupFIFO();

    _motion_repo->clearEventFlag();
    _no_motion_repo->clearEventFlag();
    _wrist_off_repo->clearEventFlag();

    _motion_repo->begin(1.0f, 0);
    if (_off_wrist_mde_state != STATE_WRIST_OFF) {
        _wrist_off_repo->begin(FREQ_WRIST_OFF_HZ, 0);
    }

    // Drena META_EVENT_WU generado por el cambio de rate y garantiza INT en LOW
    _bhi260->flushFIFOs();
    _motion_repo->clearEventFlag();
    _no_motion_repo->clearEventFlag();
    _wrist_off_repo->clearEventFlag();

    _bhi260->enableInterrupt();
}

void SystemTask::setBhiActive(bool enable) {
    if (!enable) {
        _bhi260->disableInterrupt();
        _bhi260->setActive(false);
        _bhi_mde_state = STATE_IDLE_SLEEP;
        _bhi_disconnect_counter = 0;
        _wrist_off_repo->resetConsecutiveCount();
        if (_off_wrist_mde_state == STATE_WRIST_SUSPECTED) {
            _off_wrist_mde_state = STATE_WRIST_ON;
        }
        _flag_bhi_irq = false;
        _flag_bhi_updated = false;
        _flag_imu_processed = false;
        _flag_bhi_wdg_irq_stuck = false;
        _flag_bhi_wdg_silent = false;
        return;
    }

    // Si ya estaba activo (ej. cambio entre estados activos), no reiniciamos la MDE del BHI
    if (_bhi260->isActive()) {
        return;
    }

    // Transicion inactivo -> activo: re-armar sensores de reposo y reiniciar MDE en IDLE_SLEEP
    _wrist_off_repo->resetConsecutiveCount();
    _off_wrist_mde_state = STATE_WRIST_ON;
    _flag_bhi_irq = false;
    _flag_bhi_updated = false;
    _flag_imu_processed = false;
    _flag_bhi_wdg_irq_stuck = false;
    _flag_bhi_wdg_silent = false;

    _bhi_mde_state = STATE_IDLE_SLEEP;
    _bhi_disconnect_counter = 0;
    armSleepSensors();
    _bhi260->touchActivity();
    _bhi260->setActive(true);
}

void SystemTask::onMasterTick() {
    static uint32_t wdg_last_activity_seq = 0;
    static uint8_t wdg_irq_stuck_ticks = 0;
    static uint8_t wdg_silent_ticks = 0;

    // 1. Watchdog del BHI260AP (primera prioridad: solo lectura GPIO y contadores, 0 bloqueo)
    if (_bhi260 != nullptr && _bhi260->isActive()) {
        bool pinHigh = _bhi260->IRQPinState();
        uint32_t currentActivity = _bhi260->getActivityCount();

        if (currentActivity != wdg_last_activity_seq) {
            wdg_last_activity_seq = currentActivity;
            wdg_silent_ticks = 0;
            wdg_irq_stuck_ticks = pinHigh ? 1 : 0;
        } else if (pinHigh) {
            wdg_silent_ticks = 0;
            if (++wdg_irq_stuck_ticks >= TICKS_WDG_IRQ_STUCK) {
                wdg_irq_stuck_ticks = 0;
                _wdg_dispatched_activity_count = currentActivity;
                notifyTask<SystemTask>(EVT_BHI_WDG_IRQ_STUCK, TASK_ISR_ROUTINE, PRIORITY_HIGH);
            }
        } else {
            wdg_irq_stuck_ticks = 0;
            if (++wdg_silent_ticks >= TICKS_WDG_STATE_REVALIDATE) {
                wdg_silent_ticks = 0;
                _wdg_dispatched_activity_count = currentActivity;
                notifyTask<SystemTask>(EVT_BHI_WDG_SILENT, TASK_ISR_ROUTINE, PRIORITY_NORMAL);
            }
        }
    } else {
        wdg_irq_stuck_ticks = 0;
        wdg_silent_ticks = 0;
    }

    // 2. PMIC (segunda prioridad: despierta PmicTask por ThreadFlag cada 1 tick = 30s)
    PmicTask::getInstance().triggerTick();

    // 3. Keep-Alive (cada 2 ticks = 60s si esta habilitado)
    if (_periodic_timers_mask & PERIODIC_KEEP_ALIVE) {
        if (++_keep_alive_ticks >= TICKS_KEEP_ALIVE) {
            _keep_alive_ticks = 0;
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_NOTIF_BATTERY_DATA, TASK_SYSTEM, PRIORITY_LOW);
            notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_KEEP_ALIVE, TASK_SYSTEM, PRIORITY_LOW, 0, &NotifyTelemetryTask::_shared_battery_data, sizeof(BatteryData));
        }
    }

    // 4. Metricas (cada 10 ticks = 300s si esta habilitado)
    if (_periodic_timers_mask & PERIODIC_METRICS) {
        if (++_metrics_ticks >= TICKS_METRICS) {
            _metrics_ticks = 0;
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_NOTIF_ACTIVITY_DATA, TASK_SYSTEM, PRIORITY_LOW);
        }
    }
}

void SystemTask::run() {
    AppMessage msg;
    _bhi260 = BHI260Driver::getInstance();
    _btn_rst = BtnRst::getInstance();
    _btn_interfaz = BtnInterfaz::getInstance();
    _motion_repo = MotionRepository::getInstance();
    _no_motion_repo = NoMotionRepository::getInstance();
    _wrist_off_repo = WristOffRepository::getInstance();
    CommLinkTask& comm_task = CommLinkTask::getInstance();
    
    DEBUG_PRINTLN("Tarea Sys iniciada - MODO RESET INICIAL");

    // Estado inicial en Reset: sin timers ni adquisición BHI
    _sys_ui_state = STATE_SYS_RESET;
    _prev_sys_ui_state = STATE_SYS_RESET;
    _flag_ble_connected = comm_task.isAuthenticated();
    setBhiActive(false);
    setKeepAliveTimer(false);
    setMetricsTimer(false);
    notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_LED_STOP);
    notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_STOP);

    // Unico Ticker Maestro de 30 s para Watchdog BHI, PMIC, Keep-Alive y Metricas
    _masterTicker.attach(mbed::callback(this, &SystemTask::onMasterTick), std::chrono::seconds(MASTER_TICK_PERIOD_SEC));

    while (true) {
        // Timeout condicional: si algún botón está procesando su MDE, iteramos cada 10ms.
        // Si no hay nada en curso, bloqueamos indefinidamente hasta que llegue un evento.
        uint32_t timeout = (_btn_rst->isProcessing() || _btn_interfaz->isProcessing()) ? 10 : osWaitForever;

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
#if defined(DEBUG) || defined(DISABLE_CHARGING_STATE)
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
                case EVT_FALL_DETECTED:
                    DEBUG_PRINTLN("[SystemTask] *** ALARMA: CAIDA DETECTADA (RX) ***");
                    _flag_fall_active = true;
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
                case EVT_BHI_WDG_IRQ_STUCK:
                    if (_bhi260->getActivityCount() == _wdg_dispatched_activity_count) {
                        _flag_bhi_wdg_irq_stuck = true;
                    }
                    break;
                case EVT_BHI_WDG_SILENT:
                    if (_bhi260->getActivityCount() == _wdg_dispatched_activity_count) {
                        _flag_bhi_wdg_silent = true;
                    }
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
    }
}

void SystemTask::updateOffWristMde(bool motionDetected) {
    switch (_off_wrist_mde_state) {
        case STATE_WRIST_ON:
        case STATE_WRIST_SUSPECTED:
            if (motionDetected) {
                _wrist_off_repo->resetConsecutiveCount();
                _off_wrist_mde_state = STATE_WRIST_ON;
            } else if (_wrist_off_repo->hasEventOccurred()) {
                bool cancelled = _wrist_off_repo->wasMotionCancelled();
                uint8_t count = _wrist_off_repo->getConsecutiveCount();
                bool confirmed = _wrist_off_repo->isOffWristConfirmed();
                _wrist_off_repo->clearEventFlag();

                DEBUG_PRINT("[WRIST_MDE] WristOff (161) disparado. cancelado=");
                DEBUG_PRINT(cancelled ? 1 : 0);
                DEBUG_PRINT(" | contador=");
                DEBUG_PRINT(count);
                DEBUG_PRINT("/");
                DEBUG_PRINTLN(OFF_WRIST_CONSECUTIVE_TARGET);

                if (confirmed) {
                    DEBUG_PRINTLN("[WRIST_MDE] Dispositivo quitado confirmado! Notificando...");
                    notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_OFF_WRIST);
                    _off_wrist_mde_state = STATE_WRIST_OFF;
                } else {
                    _bhi260->disableInterrupt();
                    _wrist_off_repo->begin(FREQ_WRIST_OFF_HZ, 0);
                    _bhi260->flushFIFOs();
                    _wrist_off_repo->clearEventFlag();
                    _bhi260->enableInterrupt();
                    _off_wrist_mde_state = STATE_WRIST_SUSPECTED;
                }
            }
            break;

        case STATE_WRIST_OFF:
            if (motionDetected) {
                DEBUG_PRINTLN("[WRIST_MDE] Dispositivo vuelto a colocar (wakeup). Notificando...");
                notifyTask<CommLinkTask>(CommLinkTask::CMD_TX_WARNING, TASK_SYSTEM, PRIORITY_NORMAL, WARN_DEVICE_ON_WRIST);
                _wrist_off_repo->resetConsecutiveCount();
                _off_wrist_mde_state = STATE_WRIST_ON;
            } else if (_wrist_off_repo->hasEventOccurred()) {
                _wrist_off_repo->clearEventFlag();
            }
            break;
    }
}

void SystemTask::updateBhiMde() {
    // Validar desde BHI260Driver si el sensor se encuentra activo
    if (!_bhi260->isActive()) {
        _flag_bhi_irq = false;
        _flag_bhi_updated = false;
        _flag_imu_processed = false;
        _flag_bhi_wdg_irq_stuck = false;
        _flag_bhi_wdg_silent = false;
        return;
    }

    // Validar si hay algun evento pendiente para la MDE del BHI
    if (!(_flag_bhi_irq || _flag_bhi_updated || _flag_imu_processed || _flag_bhi_wdg_irq_stuck || _flag_bhi_wdg_silent)) {
        return;
    }

    // --- Evaluacion Universal de Caida Reportada por AlarmsEventsTask ---
    if (_flag_imu_processed && (_last_imu_flags & FLAG_FALL_DETECTED)) {
        DEBUG_PRINTLN("[SystemTask] Posible caida detectada por IMU -> Enviando buffers y alarma");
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
            } else if (_flag_bhi_wdg_irq_stuck) {
                if (_bhi260->IRQPinState()) {
                    DEBUG_PRINTLN("[BHI_WDG] INT colgada en IDLE_SLEEP -> rescatando Wakeup FIFO");
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = WAKEUP_WAIT_FIRST_FIFO_UPDATE;
                }
            } else if (_flag_bhi_wdg_silent) {
                if (!_motion_repo->isEnabled()) {
                    DEBUG_PRINTLN("[BHI_WDG] Sensor Motion desarmado en IDLE_SLEEP -> re-armando sensores");
                    armSleepSensors();
                }
            }
            break;

        // ====================================================================
        // 1. ESCENARIO DE INICIALIZACION POST-DORMIDA (WAKEUP)
        // ====================================================================
        case WAKEUP_WAIT_FIRST_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                if (_motion_repo->hasEventOccurred()) {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado! Activating sensors...");
                    updateOffWristMde(true);

                    // Apagar sensor Off-Wrist mientras el sistema esta en regimen activo
                    _wrist_off_repo->end();
                    _wrist_off_repo->clearEventFlag();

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
                    updateOffWristMde(false);
                    _bhi_mde_state = STATE_IDLE_SLEEP;
                }
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en WAKEUP_WAIT_FIRST_FIFO_UPDATE -> limpiando y re-armando IDLE_SLEEP");
                _bhi260->flushFIFOs();
                armSleepSensors();
                _bhi_mde_state = STATE_IDLE_SLEEP;
            }
            break;

        case WAKEUP_WAIT_SECOND_FIFO_UPDATE:
            if (_flag_bhi_updated) {
                DEBUG_PRINTLN("[BHI_MDE] Enviando WAKEUP_PROCESS -> WAKEUP_WAIT_PROCESS_RESULT");
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::CMD_PROCESS_IMU_WAKEUP);
                _flag_process_full_buffer = false;
                _bhi_mde_state = WAKEUP_WAIT_PROCESS_RESULT;
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en WAKEUP_WAIT_SECOND_FIFO_UPDATE -> recuperando a REGIME");
                _bhi260->flushFIFOs();
                _bhi260->enableNonWakeupFIFO();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;

        case WAKEUP_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                DEBUG_PRINTLN("[BHI_MDE] Proceso WAKEUP completado -> REGIME_WAIT_FIFO_IRQ");
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en WAKEUP_WAIT_PROCESS_RESULT -> recuperando a REGIME");
                _bhi260->flushFIFOs();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;

        // ====================================================================
        // 2. ESCENARIO DE REGIMEN (MONITOREO CONTINUO)
        // ====================================================================
        case REGIME_WAIT_FIFO_IRQ:
            if (_flag_bhi_irq) {
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
            } else if (_flag_bhi_wdg_irq_stuck) {
                if (_bhi260->IRQPinState()) {
                    DEBUG_PRINTLN("[BHI_WDG] INT colgada en REGIME -> drenando FIFO");
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                }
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
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en REGIME_WAIT_FIFO_UPDATE -> recuperando a REGIME");
                _bhi260->flushFIFOs();
                _bhi260->enableNonWakeupFIFO();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;

        case REGIME_WAIT_PROCESS_RESULT:
            if (_flag_imu_processed) {
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en REGIME_WAIT_PROCESS_RESULT -> recuperando");
                _bhi260->flushFIFOs();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                }
            }
            break;

        // ====================================================================
        // 3. ESCENARIO DE PUESTA A DORMIR (VERIFICACION DE INMOVILIDAD)
        // ====================================================================
        case SLEEP_WAIT_VERIFICATION_IRQ:
            if (_flag_bhi_irq) {
                notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
            } else if (_flag_bhi_wdg_irq_stuck) {
                if (_bhi260->IRQPinState()) {
                    DEBUG_PRINTLN("[BHI_WDG] INT colgada en SLEEP_WAIT -> drenando FIFO");
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
                }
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
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en SLEEP_WAIT_FIFO_UPDATE -> recuperando a SLEEP_WAIT");
                _bhi260->flushFIFOs();
                _bhi260->enableNonWakeupFIFO();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = SLEEP_WAIT_VERIFICATION_IRQ;
                }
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
                        _wrist_off_repo->resetConsecutiveCount();
                        _off_wrist_mde_state = STATE_WRIST_ON;
                        _bhi_disconnect_counter = 0;
                        armSleepSensors();
                        _bhi_mde_state = STATE_IDLE_SLEEP;
                    } else if (_bhi260->IRQPinState()) {
                        notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                        _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
                    } else {
                        _bhi_mde_state = SLEEP_WAIT_VERIFICATION_IRQ;
                    }
                } else {
                    DEBUG_PRINTLN("[BHI_MDE] Movimiento detectado por magnitud! Abortando dormida -> REGIME_WAIT_FIFO_IRQ");
                    _motion_repo->clearEventFlag();
                    _no_motion_repo->clearEventFlag();
                    _no_motion_repo->begin(1.0f, 0);
                    _bhi_disconnect_counter = 0;
                    if (_bhi260->IRQPinState()) {
                        notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                        _bhi_mde_state = REGIME_WAIT_FIFO_UPDATE;
                    } else {
                        _bhi_mde_state = REGIME_WAIT_FIFO_IRQ;
                    }
                }
            } else if (_flag_bhi_wdg_irq_stuck) {
                DEBUG_PRINTLN("[BHI_WDG] Timeout en SLEEP_WAIT_PROCESS_RESULT -> recuperando a SLEEP_WAIT");
                _bhi260->flushFIFOs();
                if (_bhi260->IRQPinState()) {
                    notifyTask<AlarmsEventsTask>(AlarmsEventsTask::UPDATE_BUFFER_BHI);
                    _bhi_mde_state = SLEEP_WAIT_FIFO_UPDATE;
                } else {
                    _bhi_mde_state = SLEEP_WAIT_VERIFICATION_IRQ;
                }
            }
            break;
    }

    // Limpiar flags para la proxima corrida
    _flag_bhi_irq = false;
    _flag_bhi_updated = false;
    _flag_imu_processed = false;
    _flag_bhi_wdg_irq_stuck = false;
    _flag_bhi_wdg_silent = false;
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
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_LED_STOP);
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_VIBRATOR_STOP);
            break;

        case STATE_SYS_BLE_DISCONNECTED:
            setBhiActive(false);
            setKeepAliveTimer(false);
            setMetricsTimer(false);
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_BLUE | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_1S
            );
            break;

        case STATE_SYS_PANIC:
        case STATE_SYS_FALL:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(true);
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
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_RED | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_10S
            );
            break;

        case STATE_SYS_LOW_BATTERY:
            setBhiActive(true);
            setKeepAliveTimer(true);
            setMetricsTimer(false);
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
            notifyTask<NotifyTelemetryTask>(
                NotifyTelemetryTask::CMD_LED_NOTIFY,
                TASK_SYSTEM,
                PRIORITY_NORMAL,
                LED_COLOR_GREEN | LED_MODE_BLINK | LED_ON_300MS | LED_PERIOD_10S
            );
            break;

        default:
            notifyTask<NotifyTelemetryTask>(NotifyTelemetryTask::CMD_LED_STOP);
            break;
    }
}


