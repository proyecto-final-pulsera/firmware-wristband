#include "drivers/button_driver.h"
#include "utils/debug.h"
#include "mbed.h"

// ==================================================================
// Implementación de ButtonDriver (Clase Base)
// ==================================================================

ButtonDriver::ButtonDriver(uint8_t pin, bool pullup, InterruptMode mode) 
    : _pin(pin), _pullup(pullup), _mode(mode), _irqHandler(nullptr), _mbedIrq(nullptr),
      _mdeState(IDLE), _mdeActive(false), _mdeTimer(0), _pressTimer(0),
      _longPressTriggered(false), _shortPressPending(false), _longPressPending(false)
{
    init();
}

void ButtonDriver::init() {
    // Solo configuramos el pin para lectura si NO vamos a usar _mbedIrq aun.
    // Mbed maneja la dirreccion y pull cuando creamos el InterruptIn.
    // Arduino pinMode a veces entra en conflicto con Mbed InterruptIn.
}

void ButtonDriver::setIrqHandler(void (*handler)()) {
    _irqHandler = handler;
}

void ButtonDriver::enableInterrupt() {
    if (_irqHandler != nullptr) {
        if (_mbedIrq == nullptr) {
            _mbedIrq = new mbed::InterruptIn(digitalPinToPinName(_pin));
            if (_pullup) {
                _mbedIrq->mode(PullUp);
            } else {
                _mbedIrq->mode(PullNone); // Usa PullNone para no interferir con tu pull-down externo
            }
        }
        
        if (_mode == RISING) {
            _mbedIrq->rise(_irqHandler);
        } else if (_mode == FALLING) {
            _mbedIrq->fall(_irqHandler);
        } else {
            _mbedIrq->rise(_irqHandler);
            _mbedIrq->fall(_irqHandler);
        }
    }
}

void ButtonDriver::disableInterrupt() {
    if (_mbedIrq != nullptr) {
        _mbedIrq->rise(nullptr);
        _mbedIrq->fall(nullptr);
    }
}

bool ButtonDriver::getState() const {
    // Si es pullup, presionado significa nivel BAJO.
    // Usamos mbedIrq->read() si esta inicializado, sino digitalRead.
    bool pinState;
    if (_mbedIrq != nullptr) {
        pinState = (_mbedIrq->read() == 1);
    } else {
        pinState = (digitalRead(_pin) == HIGH);
    }
    return _pullup ? !pinState : pinState;
}

bool ButtonDriver::onInterrupt() {
    if (_mdeState == IDLE) {
        // En MbedOS no podemos llamar a detachInterrupt() adentro de una ISR porque usa un Mutex
        // En su lugar, hacemos un enmascaramiento por software (ignoramos los siguientes rebotes)
        _mdeTimer = millis();
        _mdeState = DEBOUNCE_PRESS;
        _mdeActive = true;
        return true; // Se aceptó la interrupción
    }
    return false; // Estaba en rebote, se ignora
}

void ButtonDriver::updateMDE() {
    if (!_mdeActive) {
        return;
    }

    switch (_mdeState) {
        case IDLE:
            _mdeActive = false;
            break;

        case DEBOUNCE_PRESS:
            if ((millis() - _mdeTimer) >= BTN_DEBOUNCE_TIME_MS) {
                if (getState() == true) { 
                    _pressTimer = millis();     // Iniciamos conteo de tiempo de presión
                    _longPressTriggered = false;
                    _mdeState = WAIT_RELEASE;   // Esperamos liberación o cumplimiento de longPress
                } else {
                    _mdeState = IDLE;           // Falso contacto
                    _mdeActive = false;
                }
            }
            break;

        case WAIT_RELEASE:
            // Si aún no se disparó longPress y superó el umbral de tiempo configurado
            if (!_longPressTriggered && ((millis() - _pressTimer) >= BTN_PRESS_TIME_MS)) {
                _longPressTriggered = true;
                longPress();
            }

            if (getState() == false) {          // Si el usuario soltó el botón
                _mdeTimer = millis();
                _mdeState = DEBOUNCE_RELEASE;
            }
            break;

        case DEBOUNCE_RELEASE:
            if ((millis() - _mdeTimer) >= BTN_DEBOUNCE_TIME_MS) {
                if (getState() == false) {
                    // Si se soltó antes de cumplir el tiempo de longPress, es un shortPress
                    if (!_longPressTriggered) {
                        shortPress();
                    }
                    _mdeState = IDLE;           // Rebote superado
                    _mdeActive = false;
                } else {
                    _mdeState = WAIT_RELEASE;   // Sigue presionado físicamente
                }
            }
            break;
    }
}

void ButtonDriver::shortPress() {
    _shortPressPending = true;
}

void ButtonDriver::longPress() {
    _longPressPending = true;
}

bool ButtonDriver::getShortPressed() {
    if (_shortPressPending) {
        _shortPressPending = false;
        return true;
    }
    return false;
}

bool ButtonDriver::getLongPressed() {
    if (_longPressPending) {
        _longPressPending = false;
        return true;
    }
    return false;
}

// ==================================================================
// Implementación de BtnRst (ex PanicButton)
// ==================================================================

BtnRst::BtnRst() 
    : ButtonDriver(RST_BUTTON_PIN, false, RISING) 
{
}

BtnRst* BtnRst::getInstance() {
    static BtnRst instance;
    return &instance;
}

// ==================================================================
// Implementación de BtnInterfaz (ex NotifButton)
// ==================================================================

BtnInterfaz::BtnInterfaz() 
    : ButtonDriver(INTERFAZ_BUTTON_PIN, false, RISING) 
{
}

BtnInterfaz* BtnInterfaz::getInstance() {
    static BtnInterfaz instance;
    return &instance;
}
