#include "drivers/battery_driver.h"
#include <mbed.h>
#include "utils/wire1_mutex.h"

// Tiempo de deglitch de bajada del pin CD del BQ25120A (~100 us típ.) con margen de seguridad
static constexpr uint32_t PMIC_CD_SETTLE_US = 200;

// ==================================================================
// Singleton
// ==================================================================
BatteryDriver* BatteryDriver::getInstance() {
    static BatteryDriver instance;
    return &instance;
}

// ==================================================================
// Implementación de BatteryDriver
// ==================================================================

BatteryDriver::BatteryDriver() {
    // El init() debe llamarse explicitamente por quien instancia el driver
}

void BatteryDriver::init() {
    rtos::ScopedMutexLock lock(getWire1Mutex());

    // Inicializar el controlador del sistema Nicla (PMIC BQ25120A, etc.)
    nicla::begin();
    
    // Habilitar el LDO de 3.3V
    nicla::enable3V3LDO();

    // Habilitar carga a 50mA
    nicla::enableCharging(50);
    
    // Configurar el temporizador de seguridad de carga (3 horas)
    nicla::configureChargingSafetyTimer(ChargingSafetyTimerOption::ThreeHours);

    wait_us(PMIC_CD_SETTLE_US);
}

bool BatteryDriver::runsOnBattery() {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    // Esperar a que el pin CD (p25) complete su transición a Hi-Z tras cualquier acceso previo
    wait_us(PMIC_CD_SETTLE_US);
    return nicla::runsOnBattery();
}

float BatteryDriver::getCurrentVoltage() {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    float voltage = nicla::getCurrentBatteryVoltage();
    wait_us(PMIC_CD_SETTLE_US);
    return voltage;
}

void BatteryDriver::ping() {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    // Para reiniciar el watchdog de 50 segundos del PMIC, realizamos una lectura I2C
    // directamente al registro del PMIC utilizando la instancia expuesta por nicla.
    nicla::_pmic.getFastChargeControlRegister();
    wait_us(PMIC_CD_SETTLE_US);
}

// Estructura de puntos de calibración (VBMON retornado por PMIC vs SoC real)
struct SocPoint {
    uint8_t vbmon_pct; // % retornado por nicla::getBatteryVoltagePercentage()
    uint8_t real_soc;  // % útil para mostrar al usuario
};
static const SocPoint SOC_TABLE[] = {
    { 100, 100 }, // 4.20V -> 100%
    {  96,  85 }, // 4.03V ->  85%
    {  92,  60 }, // 3.86V ->  60%
    {  89,  35 }, // 3.74V ->  35%
    {  86,  15 }, // 3.61V ->  15%
    {  84,   0 }  // 3.53V ->   0%
};
static const size_t SOC_TABLE_SIZE = sizeof(SOC_TABLE) / sizeof(SOC_TABLE[0]);

uint8_t BatteryDriver::getBatteryCharge() {
    int8_t raw_pct;
    {
        rtos::ScopedMutexLock lock(getWire1Mutex());
        raw_pct = nicla::getBatteryVoltagePercentage();
        wait_us(PMIC_CD_SETTLE_US);
    }
    
    // Si hay error en I2C o valor anómalo
    if (raw_pct <= 0) return 0;
    // Saturación por extremos
    if (raw_pct >= SOC_TABLE[0].vbmon_pct) return 100;
    if (raw_pct <= SOC_TABLE[SOC_TABLE_SIZE - 1].vbmon_pct) return 0;
    // Interpolación lineal por tramos (Piecewise Linear)
    for (size_t i = 0; i < SOC_TABLE_SIZE - 1; i++) {
        if (raw_pct <= SOC_TABLE[i].vbmon_pct && raw_pct >= SOC_TABLE[i + 1].vbmon_pct) {
            uint8_t v_high = SOC_TABLE[i].vbmon_pct;
            uint8_t v_low  = SOC_TABLE[i + 1].vbmon_pct;
            uint8_t s_high = SOC_TABLE[i].real_soc;
            uint8_t s_low  = SOC_TABLE[i + 1].real_soc;
            // SoC = s_low + (raw - v_low) * (s_high - s_low) / (v_high - v_low)
            return s_low + ((raw_pct - v_low) * (s_high - s_low)) / (v_high - v_low);
        }
    }
    return 0;
}

OperatingStatus BatteryDriver::getOperatingStatus() {
    rtos::ScopedMutexLock lock(getWire1Mutex());
    // Retornamos el estado operativo reportado por el PMIC
    OperatingStatus status = nicla::getOperatingStatus();
    wait_us(PMIC_CD_SETTLE_US);
    return status;
}