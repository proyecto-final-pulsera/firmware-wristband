#include "drivers/battery_driver.h"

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
    // Inicializar el controlador del sistema Nicla (PMIC BQ25120A, etc.)
    nicla::begin();
    
    // Habilitar el LDO de 3.3V
    nicla::enable3V3LDO();

    // Habilitar carga a 50mA
    nicla::enableCharging(50);
    
    // Configurar el temporizador de seguridad de carga (3 horas)
    nicla::configureChargingSafetyTimer(ChargingSafetyTimerOption::ThreeHours);
}

bool BatteryDriver::runsOnBattery() {
    return nicla::runsOnBattery();
}

float BatteryDriver::getCurrentVoltage() {
    return nicla::getCurrentBatteryVoltage();
}

void BatteryDriver::ping() {
    // Para reiniciar el watchdog de 50 segundos del PMIC, realizamos una lectura I2C
    // directamente al registro del PMIC utilizando la instancia expuesta por nicla.
    nicla::_pmic.getFastChargeControlRegister();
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
    int8_t raw_pct = nicla::getBatteryVoltagePercentage();
    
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
    // Retornamos el estado operativo reportado por el PMIC
    return nicla::getOperatingStatus();
}