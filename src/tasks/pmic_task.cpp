#include "tasks/pmic_task.h"
#include "drivers/battery_driver.h"
#include "tasks/system_task.h"

void PmicTask::init() {
    _thread.start(mbed::callback(this, &PmicTask::run));
}

void PmicTask::run() {
    BatteryDriver* battery = BatteryDriver::getInstance();

    while (true) {
        if (battery != nullptr) {
            // Ping al PMIC para evitar que el watchdog de 50s se dispare
            battery->ping();

            // Monitoreo de conexión/desconexión del cargador
            bool is_charging = (battery->getOperatingStatus() == OperatingStatus::Charging) || (!battery->runsOnBattery());
            if (is_charging && !_was_charging) {
                _was_charging = true;
                notifyTask<SystemTask>(SystemTask::EVT_CHARGER_CONNECTED);
            } else if (!is_charging && _was_charging) {
                _was_charging = false;
                notifyTask<SystemTask>(SystemTask::EVT_CHARGER_DISCONNECTED);
            }

            // Monitoreo de nivel de batería bajo
            uint8_t charge = battery->getBatteryCharge();
            bool is_low = (charge <= LOW_BATTERY_THRESHOLD_PERCENT);
            if (is_low && !_was_low_battery) {
                _was_low_battery = true;
                notifyTask<SystemTask>(SystemTask::EVT_BATTERY_LOW);
            } else if (!is_low && _was_low_battery) {
                _was_low_battery = false;
                notifyTask<SystemTask>(SystemTask::EVT_BATTERY_OK);
            }
        }
        // Espera sincronizada al Ticker Maestro (30 s) sin sleep_for independiente
        rtos::ThisThread::flags_wait_any(PMIC_TICK_FLAG);
    }
}
