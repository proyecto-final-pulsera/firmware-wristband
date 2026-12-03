#include "drivers/bhi260_driver.h"
#include "Nicla_System.h"

BHI260Driver* BHI260Driver::getInstance() {
    static BHI260Driver instance;
    return &instance;
}

BHI260Driver::BHI260Driver() {
    // We will initialize it here or leave it for later as requested.
    _interruptPin = INT_BHI260; // Use Nicla's default BHI260 interrupt pin
    _isr_handler = nullptr;
    _active = false;
    _activityCount = 0;
    _flushing = false;
}

BHI260Driver::~BHI260Driver() {
    // Destructor implementation
}

extern BoschSensortec sensortec;

bool BHI260Driver::init() {
    // Initialize Nicla I2C/power if not already
    nicla::begin();
    nicla::enable3V3LDO();

    // Call the global sensortec to initialize the BHI260 hardware
    // This allows native Arduino_BHY2 classes like SensorXYZ to work
    return sensortec.begin();
}

void BHI260Driver::updateFifoData() {
    if (IRQPinState()) {
        _activityCount = _activityCount + 1;
    }
    sensortec.update();
}

void BHI260Driver::configureSensor(SensorConfigurationPacket& config) {
    sensortec.configureSensor(config);
}

void BHI260Driver::flushFIFOs() {
    // Vacía repetidamente hasta que el pin INT baje a LOW (evita quedar trabado en HIGH)
    _flushing = true;
    uint8_t max_attempts = 5;
    do {
        // Lee la FIFO directamente sin incrementar el contador de actividad ni disparar eventos de usuario
        sensortec.update();
        // Descarta todos los paquetes decodificados
        while (availableSensorData()) {
            SensorDataPacket dummy;
            readSensorData(dummy);
        }
    } while (IRQPinState() && --max_attempts > 0);
    _flushing = false;
}

void BHI260Driver::disableNonWakeupFIFO() {
    uint8_t stat;
    // Leer el estado actual del registro
    bhy2_get_host_intf_ctrl(&stat, &sensortec._bhy2);
    // Setear el bit de AP Suspended (bloquea la FIFO Non-Wakeup del pin fisico)
    stat |= BHY2_HIF_CTRL_AP_SUSPENDED;
    bhy2_set_host_intf_ctrl(stat, &sensortec._bhy2);
}

void BHI260Driver::enableNonWakeupFIFO() {
    uint8_t stat;
    // Leer el estado actual del registro
    bhy2_get_host_intf_ctrl(&stat, &sensortec._bhy2);
    // Limpiar el bit de AP Suspended (desbloquea la FIFO Non-Wakeup)
    stat &= ~BHY2_HIF_CTRL_AP_SUSPENDED;
    bhy2_set_host_intf_ctrl(stat, &sensortec._bhy2);
    // IMPORTANTE: El BHI260 requiere de unos 10ms aprox. para reconfigurar 
    // sus flags internos y exponer de vuelta la Non-Wakeup FIFO luego de despertar.
    delay(10);
}

bool BHI260Driver::hasSensor(uint8_t sensorId) {
    return sensortec.hasSensor(sensorId);
}

uint8_t BHI260Driver::availableSensorData() {
    return sensortec.availableSensorData();
}

uint8_t BHI260Driver::availableLongSensorData() {
    return sensortec.availableLongSensorData();
}

bool BHI260Driver::readSensorData(SensorDataPacket &data) {
    return sensortec.readSensorData(data);
}

bool BHI260Driver::readLongSensorData(SensorLongDataPacket &data) {
    return sensortec.readLongSensorData(data);
}

void BHI260Driver::setInterruptPin(uint32_t pin) {
    _interruptPin = pin;
}

uint32_t BHI260Driver::getInterruptPin() const {
    return _interruptPin;
}

bool BHI260Driver::IRQPinState() const {
    return (_interruptPin != 0xFFFFFFFF && digitalRead(_interruptPin) == HIGH);
}

void BHI260Driver::handleIrq() {
    BHI260Driver* self = getInstance();
    self->_activityCount = self->_activityCount + 1;
    if (self->_isr_handler != nullptr) {
        self->_isr_handler();
    }
}

void BHI260Driver::configureInterrupt(void (*isr_handler)(void)) {
    if (_interruptPin != 0xFFFFFFFF) {
        _isr_handler = isr_handler;
        pinMode(_interruptPin, INPUT);
        attachInterrupt(digitalPinToInterrupt(_interruptPin), &BHI260Driver::handleIrq, RISING);
    }
}

void BHI260Driver::enableInterrupt() {
    if (_interruptPin != 0xFFFFFFFF && _isr_handler != nullptr) {
        attachInterrupt(digitalPinToInterrupt(_interruptPin), &BHI260Driver::handleIrq, RISING);
    }
}

void BHI260Driver::disableInterrupt() {
    if (_interruptPin != 0xFFFFFFFF) {
        detachInterrupt(digitalPinToInterrupt(_interruptPin));
    }
}

void BHI260Driver::setActive(bool active) {
    _active = active;
    if (!_active) {
        disableNonWakeupFIFO();
    }
}

