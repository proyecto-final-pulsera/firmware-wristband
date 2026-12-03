#include "tasks/notify_telemetry_task.h"
#include "tasks/comm_link_task.h"
#include "drivers/battery_driver.h"
#include "repositories/imu_repository.h"
#include "drivers/led_driver.h"
#include "drivers/vibrator_driver.h"
#include "utils/debug.h"

static RGBColors decodeLedColor(uint8_t flags) {
    switch (flags & LED_COLOR_MASK) {
        case LED_COLOR_RED:                             return RGBColors::red;
        case LED_COLOR_GREEN:                           return RGBColors::green;
        case LED_COLOR_BLUE:                            return RGBColors::blue;
        case LED_COLOR_YELLOW:                          return RGBColors::yellow;
        case (LED_COLOR_RED | LED_COLOR_BLUE):          return RGBColors::magenta;
        case (LED_COLOR_GREEN | LED_COLOR_BLUE):        return RGBColors::cyan;
        case (LED_COLOR_RED | LED_COLOR_GREEN | LED_COLOR_BLUE): return RGBColors::white;
        default:                                        return RGBColors::off;
    }
}

BatteryData NotifyTelemetryTask::_shared_battery_data = {0, false};
MetricsData NotifyTelemetryTask::_shared_metrics_data = {0};

void NotifyTelemetryTask::init() {
    osStatus stat = _thread.start(mbed::callback(this, &NotifyTelemetryTask::run));
    if (stat != osOK) {
        DEBUG_PRINT("[ERROR] NotifyTelemetryTask: Fallo al iniciar hilo (codigo ");
        DEBUG_PRINT((int)stat);
        DEBUG_PRINTLN(" - Memoria insuficiente)");
    }
}

bool NotifyTelemetryTask::sendMsg(AppMessage* msg) {
    return _mailbox.send(msg);
}

void NotifyTelemetryTask::updateMetrics() {
    // Actualizar step_count desde el repositorio
    _shared_metrics_data.step_count = _step_repo->getEventCount();
    _step_repo->clearEventCount();
}

void NotifyTelemetryTask::run() {
    AppMessage msg;
    _vibrador = VibratorDriver::getInstance();
    _led = LedDriver::getInstance();
    _battery = BatteryDriver::getInstance();
    _step_repo = StepCounterRepository::getInstance();
    stopLed();
    
    while (true) {
        // Si alguna MDE está activa, esperamos con timeout periódico; si ambas están inactivas, bloqueamos sin consumir CPU
        uint32_t timeout_ms = (_vib_active || _led_active) ? NOTIFY_MDE_TICK_MS : osWaitForever;
        bool requeued_vib = false;

        if (_mailbox.receive(&msg, timeout_ms)) {
            switch (msg.event_id) {
                case CMD_VIBRATOR_INTERMITTENT: {
                    if (_vib_active) {
                        if (!sendMsg(&msg)) {
                            DEBUG_PRINTLN("[NOTIFY_TELEMETRY] Mailbox lleno al reencolar vibracion");
                        }
                        requeued_vib = true;
                        break;
                    }
                    _vib_duration_ms = DECODE_VIBRATOR_DURATION(msg.flags);
                    _vib_ton_ms = VIB_INTERMITTENT_ON_MS;
                    _vib_period_ms = VIB_INTERMITTENT_PERIOD_MS;
                    _vib_max_strength = VIB_DEFAULT_MAX_STRENGTH;
                    _vib_mode = VIB_MODE_INTERMITTENT;
                    _vib_active = true;
                    break;
                }
                case CMD_VIBRATOR_CONTINUOUS: {
                    if (_vib_active) {
                        if (!sendMsg(&msg)) {
                            DEBUG_PRINTLN("[NOTIFY_TELEMETRY] Mailbox lleno al reencolar vibracion");
                        }
                        requeued_vib = true;
                        break;
                    }
                    _vib_duration_ms = DECODE_VIBRATOR_DURATION(msg.flags);
                    _vib_ton_ms = _vib_duration_ms;
                    _vib_period_ms = _vib_duration_ms;
                    _vib_max_strength = VIB_DEFAULT_MAX_STRENGTH;
                    _vib_mode = VIB_MODE_CONTINUOUS;
                    _vib_active = true;
                    break;
                }
                case CMD_VIBRATOR_CRESCENDO: {
                    if (_vib_active) {
                        if (!sendMsg(&msg)) {
                            DEBUG_PRINTLN("[NOTIFY_TELEMETRY] Mailbox lleno al reencolar vibracion");
                        }
                        requeued_vib = true;
                        break;
                    }
                    _vib_duration_ms = DECODE_VIBRATOR_DURATION(msg.flags);
                    _vib_ton_ms = VIB_CRESCENDO_STEP_MS;
                    _vib_period_ms = VIB_CRESCENDO_STEP_MS;
                    _vib_max_strength = VIB_CRESCENDO_MAX_STRENGTH;
                    _vib_mode = VIB_MODE_CRESCENDO;
                    _vib_active = true;
                    break;
                }
                case CMD_VIBRATOR_STOP: {
                    stopVibrator();
                    break;
                }
                case CMD_LED_NOTIFY: {
                    uint8_t led_flags = msg.flags;
                    RGBColors color = decodeLedColor(led_flags);
                    uint8_t mode = (led_flags & LED_MODE_MASK);

                    if (color == RGBColors::off) {
                        stopLed();
                        break;
                    }

                    switch (mode) {
                        case LED_MODE_SOLID:
                            _led->setLedState(false);
                            _led->setLedColor(color);
                            _led->setLedState(true);
                            _led_ton_ms = LED_PERIOD_1S_MS;
                            _led_period_ms = LED_PERIOD_1S_MS;
                            _led_state = LED_STATE_ON;
                            _led_active = false;
                            break;

                        case LED_MODE_BLINK: {
                            uint32_t ton_ms = DECODE_LED_ON_TIME(led_flags);
                            uint32_t period_ms = DECODE_LED_PERIOD(led_flags);

                            _led->setLedState(false);
                            _led->setLedColor(color);
                            _led->setLedState(true);
                            _led_ton_ms = ton_ms;
                            _led_period_ms = period_ms;
                            _led_cycle_ms = millis();
                            _led_state = LED_STATE_ON;
                            _led_active = (ton_ms < period_ms);
                            break;
                        }

                        default:
                            // Modo no definido o ambiguo: apagado determinístico
                            DEBUG_PRINTLN("[NOTIFY_TELEMETRY] Modo LED no definido -> apagando LED");
                            stopLed();
                            break;
                    }
                    break;
                }
                case CMD_LED_STOP: {
                    stopLed();
                    break;
                }
                case CMD_NOTIF_BATTERY_DATA: {
                    // Actualizamos valores reales
                    _shared_battery_data.charge_percent = _battery->getBatteryCharge();
                    _shared_battery_data.is_charging = (_battery->getOperatingStatus() == OperatingStatus::Charging);
                    
                    DEBUG_PRINT("[NOTIFY_TELEMETRY] Nivel de bateria ");
                    DEBUG_PRINTLN(_shared_battery_data.is_charging);
                    
                    // Notificamos a la cola usando el pointer en el envelope
                    notifyTask<CommLinkTask>(
                        CommLinkTask::CMD_TX_BATTERY_DATA,
                        TASK_NOTIFY_TELEMETRY,
                        PRIORITY_LOW,
                        &_shared_battery_data,
                        sizeof(BatteryData)
                    );
                    break;
                }
                case CMD_NOTIF_ACTIVITY_DATA: {
                    // 1. Actualizamos los datos internos
                    updateMetrics();
                    
                    // 2. Enviamos explcitamente la variable estǭtica de la clase
                    notifyTask<CommLinkTask>(
                        CommLinkTask::CMD_TX_METRICS,
                        TASK_NOTIFY_TELEMETRY,
                        PRIORITY_LOW,
                        &_shared_metrics_data,
                        sizeof(MetricsData)
                    );
                    break;
                }
            }
        }

        // Actualizamos ambas MDEs en cada iteración
        updateVibratorMDE();
        updateLedMDE();

        // Evitamos busy-loop cuando se reencoló una vibración porque el vibrador sigue ocupado
        if (requeued_vib) {
            rtos::ThisThread::sleep_for(std::chrono::milliseconds(NOTIFY_MDE_TICK_MS));
        }
    }
}

void NotifyTelemetryTask::stopVibrator() {
    _vibrador->setStrength(0);
    _vibrador->disable();
    _vib_state = VIB_STATE_IDLE;
    _vib_mode = VIB_MODE_NONE;
    _vib_active = false;
}

void NotifyTelemetryTask::updateVibratorMDE() {
    if (!_vib_active) {
        return;
    }

    uint32_t now = millis();

    // Arranque inicial dentro de la MDE al activarse el flag
    if (_vib_state == VIB_STATE_IDLE) {
        _vib_start_ms = now;
        _vib_cycle_ms = now;
        _vib_crescendo_step = 1;

        uint8_t strength = _vib_max_strength;
        if (_vib_mode == VIB_MODE_CRESCENDO) {
            uint32_t steps = _vib_duration_ms / _vib_period_ms;
            if (steps == 0) steps = 1;
            strength = (uint8_t)((_vib_crescendo_step * _vib_max_strength) / steps);
            if (strength > _vib_max_strength) strength = _vib_max_strength;
        }

        _vibrador->enable();
        _vibrador->setStrength(strength);
        _vib_state = VIB_STATE_ON;
        return;
    }

    if ((now - _vib_start_ms) >= _vib_duration_ms) {
        stopVibrator();
        return;
    }

    uint32_t elapsed = now - _vib_cycle_ms;

    if (_vib_state == VIB_STATE_ON) {
        if (_vib_ton_ms < _vib_period_ms && elapsed >= _vib_ton_ms) {
            _vibrador->setStrength(0);
            _vib_state = VIB_STATE_OFF;
        } else if (elapsed >= _vib_period_ms) {
            _vib_cycle_ms = now;
            if (_vib_mode == VIB_MODE_CRESCENDO) {
                _vib_crescendo_step++;
                uint32_t steps = _vib_duration_ms / _vib_period_ms;
                if (steps == 0) steps = 1;
                uint8_t strength = (uint8_t)((_vib_crescendo_step * _vib_max_strength) / steps);
                if (strength > _vib_max_strength) strength = _vib_max_strength;
                _vibrador->setStrength(strength);
            }
        }
    } else if (_vib_state == VIB_STATE_OFF) {
        if (elapsed >= _vib_period_ms) {
            _vib_cycle_ms = now;
            _vibrador->setStrength(_vib_max_strength);
            _vib_state = VIB_STATE_ON;
        }
    }
}

void NotifyTelemetryTask::stopLed() {
    _led->setLedState(false);
    _led->setLedColor(RGBColors::off);
    _led_state = LED_STATE_IDLE;
    _led_active = false;
}

void NotifyTelemetryTask::updateLedMDE() {
    if (!_led_active || _led_state == LED_STATE_IDLE) {
        return;
    }

    uint32_t now = millis();
    uint32_t elapsed = now - _led_cycle_ms;

    if (_led_state == LED_STATE_ON) {
        if (_led_ton_ms < _led_period_ms && elapsed >= _led_ton_ms) {
            _led->setLedState(false);
            _led_state = LED_STATE_OFF;
        } else if (elapsed >= _led_period_ms) {
            _led_cycle_ms = now;
        }
    } else if (_led_state == LED_STATE_OFF) {
        if (elapsed >= _led_period_ms) {
            _led_cycle_ms = now;
            _led->setLedState(true);
            _led_state = LED_STATE_ON;
        }
    } else {
        stopLed();
    }
}
