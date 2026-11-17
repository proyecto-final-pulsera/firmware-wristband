#pragma once
#include <Arduino.h>
#include <mbed.h>

#define RST_BUTTON_PIN          10
#define INTERFAZ_BUTTON_PIN     11

// Compatibilidad con nombres anteriores
#define PANIC_BUTTON_PIN        RST_BUTTON_PIN
#define NOTIF_BUTTON_PIN        INTERFAZ_BUTTON_PIN

// Tiempos de la MDE de pulsadores (en ms)
#define BTN_DEBOUNCE_TIME_MS    50
#define BTN_PRESS_TIME_MS       5000 // < BTN_PRESS_TIME_MS: shortPress | >= BTN_PRESS_TIME_MS: longPress

using InterruptMode = decltype(FALLING);

// =============================================================================
// Clase Base: ButtonDriver
// =============================================================================
class ButtonDriver {
public:
    ButtonDriver(uint8_t pin, bool pullup, InterruptMode mode);
    virtual ~ButtonDriver() {}

    // Asignación de IRQ externa
    void setIrqHandler(void (*handler)());
    void enableInterrupt();
    void disableInterrupt();
    
    // Lee el pin (devuelve true si está siendo presionado físicamente)
    bool getState() const;

    // Dispara el inicio de la Máquina de Estados. 
    // Retorna true si arrancó exitosamente (ignorando los rebotes)
    bool onInterrupt();

    // MDE no bloqueante: Procesa el Debounce, tiempos de presión y dispara shortPress/longPress
    void updateMDE();

    // Devuelve true mientras la MDE está procesando un evento (para mantener activa la tarea)
    bool isProcessing() const { return _mdeActive; }

    // Devuelve true si la MDE está inactiva (IDLE)
    bool isIdle() const { return !_mdeActive; }

    // Lectura de eventos de presión corta y larga (limpian el flag interno al leerse)
    bool getShortPressed();
    bool getLongPressed();
    bool getPressed() { return getShortPressed(); }

protected:
    void init();

    // Métodos llamados por la MDE al detectar cada tipo de presión
    virtual void shortPress();
    virtual void longPress();

    uint8_t _pin;
    bool _pullup;
    InterruptMode _mode;
    void (*_irqHandler)();
    class mbed::InterruptIn* _mbedIrq;

    // Estados de la MDE
    enum ButtonState {
        IDLE,
        DEBOUNCE_PRESS,
        WAIT_RELEASE,
        DEBOUNCE_RELEASE
    };

    volatile ButtonState _mdeState;
    volatile bool _mdeActive;
    volatile unsigned long _mdeTimer;
    unsigned long _pressTimer;
    bool _longPressTriggered;
    bool _shortPressPending;
    bool _longPressPending;
};

// =============================================================================
// Singleton: BtnRst (ex PanicButton)
// =============================================================================
class BtnRst : public ButtonDriver {
public:
    static BtnRst* getInstance();

    BtnRst(const BtnRst&) = delete;
    BtnRst& operator=(const BtnRst&) = delete;

private:
    BtnRst();
};

// =============================================================================
// Singleton: BtnInterfaz (ex NotifButton)
// =============================================================================
class BtnInterfaz : public ButtonDriver {
public:
    static BtnInterfaz* getInstance();

    BtnInterfaz(const BtnInterfaz&) = delete;
    BtnInterfaz& operator=(const BtnInterfaz&) = delete;

private:
    BtnInterfaz();
};

using PanicButton = BtnRst;
using NotifButton = BtnInterfaz;

