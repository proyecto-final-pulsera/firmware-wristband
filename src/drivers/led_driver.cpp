#include "drivers/led_driver.h"
#include <mbed.h>
#include "utils/wire1_mutex.h"

LedDriver* LedDriver::getInstance() {
    static LedDriver instance;
    return &instance;
}

LedDriver::LedDriver() : _ledState(false), _ledColor(RGBColors::off) {
}

void LedDriver::init() {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    nicla::leds.begin();
    // Dar margen tras el reset I2C del IS31FL3194 y forzar apagado inmediato
    delay(5);
    // Estado inicial: Apagado (el sistema amanece en modo Reset y solo NotifyTelemetryTask controla el LED)
    _ledColor = RGBColors::off;
    _ledState = false;
    nicla::leds.setColor(RGBColors::off);
}

void LedDriver::setLedState(bool active) {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    _ledState = active;
    if (_ledState) {
        nicla::leds.setColor(_ledColor);
    } else {
        nicla::leds.setColor(RGBColors::off); 
    }
}

void LedDriver::setLedColor(RGBColors color) {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    _ledColor = color;
    if (_ledState) {
        nicla::leds.setColor(_ledColor);
    }
}
