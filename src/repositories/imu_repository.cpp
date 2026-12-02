#include "repositories/imu_repository.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>

ImuRepository* ImuRepository::getInstance() {
    static ImuRepository instance;
    return &instance;
}

ImuRepository::ImuRepository() 
    : SensorClass(SENSOR_ID_ACC_PASS), 
      _head(0), _tail(0), _count(0), _overflow(false), _totalPushed(0)
{
    // Constructor llama al padre SensorClass pasándole el ID de Acelerómetro
}

ImuRepository::~ImuRepository() {
    // Destructor
}

bool ImuRepository::begin(float rate, uint32_t latency) {
    if (!SensorClass::begin(rate, latency)) {
        return false;
    }
    setRange(8); // configuro rango dinamico en (8G)
    return true;
}

void ImuRepository::setData(SensorDataPacket &data) {
    // Parseamos el paquete nativo a un DataXYZ
    DataXYZ parsedData;
    DataParser::parse3DVector(data, parsedData);
    
    // Guardamos el último dato para toString
    _lastData = parsedData;

    // Lo agregamos a la FIFO
    push(parsedData);
    
    // Seteamos el flag de SensorClass para que el sistema sepa que hay data
    setDataAvailFlag();
}

void ImuRepository::setData(SensorLongDataPacket &data) {
    // No utilizado para este tipo de sensor (Acelerómetro usa paquetes cortos)
}

String ImuRepository::toString() {
    return _lastData.toString();
}

void ImuRepository::lock() {
    _mutex.lock();
}

void ImuRepository::unlock() {
    _mutex.unlock();
}

void ImuRepository::fifoFlush() {
    rtos::ScopedMutexLock lock(_mutex);
    fifoFlushUnprotected();
}

void ImuRepository::fifoFlushUnprotected() {
    _head = 0;
    _tail = 0;
    _count = 0;
    _overflow = false;
    // _totalPushed = 0;
    clearDataAvailFlag();
}

bool ImuRepository::push(const DataXYZ& data) {
    rtos::ScopedMutexLock lock(_mutex);
    bool overwritten = false;
    
    _totalPushed++; // Contamos estadísticamente cuántos ingresaron

    _fifo[_head] = data;
    _head = (_head + 1) % IMU_FIFO_SIZE;

    if (_count < IMU_FIFO_SIZE) {
        _count++;
    } else {
        // FIFO llena: se sobrescribe el dato más viejo. Avanzamos el tail.
        _tail = (_tail + 1) % IMU_FIFO_SIZE;
        overwritten = true;
        _overflow = true;
    }
    
    return !overwritten;
}

bool ImuRepository::pop(DataXYZ& data) {
    rtos::ScopedMutexLock lock(_mutex);
    return popUnprotected(data);
}

bool ImuRepository::popUnprotected(DataXYZ& data) {
    if (_count == 0) {
        return false; // FIFO vacía
    }

    data = _fifo[_tail];
    _tail = (_tail + 1) % IMU_FIFO_SIZE;
    _count--;

    return true;
}

uint16_t ImuRepository::getAvailableCount() const {
    rtos::ScopedMutexLock lock(_mutex);
    return _count;
}

uint16_t ImuRepository::getAvailableCountUnprotected() const {
    return _count;
}

bool ImuRepository::isFull() const {
    rtos::ScopedMutexLock lock(_mutex);
    return _count == IMU_FIFO_SIZE;
}

bool ImuRepository::hasOverflowed() const {
    rtos::ScopedMutexLock lock(_mutex);
    return _overflow;
}

void ImuRepository::clearOverflow() {
    rtos::ScopedMutexLock lock(_mutex);
    _overflow = false;
}

uint16_t ImuRepository::rewind(uint16_t steps) {
    rtos::ScopedMutexLock lock(_mutex);
    // Calculamos el historial máximo físicamente presente en la memoria
    uint32_t totalValid = (_totalPushed < IMU_FIFO_SIZE) ? _totalPushed : IMU_FIFO_SIZE;
    uint16_t maxRewind = totalValid - _count;
    
    // Evitamos retroceder más allá de los datos válidos existentes
    uint16_t actualRewind = (steps > maxRewind) ? maxRewind : steps;
    
    if (actualRewind > 0) {
        // Retrocedemos el tail lógicamente (sumando el max size antes de restar para evitar underflow)
        _tail = (_tail + IMU_FIFO_SIZE - actualRewind) % IMU_FIFO_SIZE;
        _count += actualRewind;
    }
    
    return actualRewind;
}

DataXYZ ImuRepository::getElementAt(uint16_t index) {
    rtos::ScopedMutexLock lock(_mutex);
    return getElementAtUnprotected(index);
}

DataXYZ ImuRepository::getElementAtUnprotected(uint16_t index) const {
    if (index >= _count) {
        return DataXYZ();
    }
    return _fifo[(_tail + index) % IMU_FIFO_SIZE];
}

uint16_t ImuRepository::getFifoValues(DataXYZ* buffer, uint16_t maxLen) {
    rtos::ScopedMutexLock lock(_mutex);
    uint16_t extracted = 0;
    
    // Sacamos datos hasta vaciar la FIFO o llenar el buffer provisto
    while (_count > 0 && extracted < maxLen) {
        popUnprotected(buffer[extracted]);
        extracted++;
    }
    
    return extracted;
}

const DataXYZ* ImuRepository::getLinearBuffer(uint16_t* outCount) {
    rtos::ScopedMutexLock lock(_mutex);
    return getLinearBufferUnprotected(outCount);
}

const DataXYZ* ImuRepository::getLinearBufferUnprotected(uint16_t* outCount) {
    if (_count == 0) {
        if (outCount) *outCount = 0;
        return nullptr;
    }
    if (_tail != 0) {
        if (_count == IMU_FIFO_SIZE) {
            std::rotate(&_fifo[0], &_fifo[_tail], &_fifo[IMU_FIFO_SIZE]);
            _tail = 0;
            _head = 0;
        } else if (_head > _tail) {
            std::memmove(&_fifo[0], &_fifo[_tail], _count * sizeof(DataXYZ));
            _tail = 0;
            _head = _count;
        } else {
            std::rotate(&_fifo[0], &_fifo[_tail], &_fifo[IMU_FIFO_SIZE]);
            _tail = 0;
            _head = _count % IMU_FIFO_SIZE;
        }
    }
    if (outCount) *outCount = _count;
    return _fifo;
}

uint16_t ImuRepository::copyFifoValues(DataXYZ* buffer, uint16_t maxLen) {
    rtos::ScopedMutexLock lock(_mutex);
    return copyFifoValuesUnprotected(buffer, maxLen, 0);
}

uint16_t ImuRepository::copyFifoValues(DataXYZ* buffer, uint16_t maxLen, uint16_t index) {
    rtos::ScopedMutexLock lock(_mutex);
    return copyFifoValuesUnprotected(buffer, maxLen, index);
}

uint16_t ImuRepository::copyFifoValuesUnprotected(DataXYZ* buffer, uint16_t maxLen, uint16_t index) const {
    if (index >= _count) {
        return 0;
    }

    uint16_t elementsToCopy = _count - index;
    if (elementsToCopy > maxLen) {
        elementsToCopy = maxLen;
    }
    
    for (uint16_t i = 0; i < elementsToCopy; i++) {
        buffer[i] = _fifo[(_tail + index + i) % IMU_FIFO_SIZE];
    }
    
    return elementsToCopy;
}

uint32_t ImuRepository::getTotalPushed() const {
    return _totalPushed;
}

void ImuRepository::resetTotalPushed() {
    _totalPushed = 0;
}


uint16_t ImuRepository::sumaPitagorica(int16_t x, int16_t y, int16_t z) {
    uint16_t abs_x = abs(x);
    uint16_t abs_y = abs(y);
    uint16_t abs_z = abs(z);
    uint16_t mag_xy = approx2DImproved(abs_x, abs_y);
    return approx2DImproved(mag_xy, abs_z);
}

uint16_t ImuRepository::copyFifoMagnitudes(uint16_t* buffer, uint16_t maxLen, uint16_t index) {
    rtos::ScopedMutexLock lock(_mutex);
    if (index >= _count || buffer == nullptr) {
        return 0;
    }

    uint16_t elementsToCopy = _count - index;
    if (elementsToCopy > maxLen) {
        elementsToCopy = maxLen;
    }

    for (uint16_t i = 0; i < elementsToCopy; i++) {
        const DataXYZ& sample = _fifo[(_tail + index + i) % IMU_FIFO_SIZE];
        buffer[i] = sumaPitagorica(sample.x, sample.y, sample.z);
    }

    return elementsToCopy;
}
