#pragma once
#include <mbed.h>

/**
 * @brief Mutex compartido para serializar el acceso al bus I2C interno (Wire1)
 *        entre BatteryDriver (PMIC BQ25120A) y LedDriver (LED RGB IS31FL3194).
 *
 * @note Solo debe adquirirse desde contexto de hilo (Thread), nunca desde una ISR/Ticker.
 */
inline rtos::Mutex& getWire1Mutex() {
    static rtos::Mutex instance;
    return instance;
}
