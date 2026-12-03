#pragma once
#include <stdint.h>

// Identificadores unicos para cada tarea del sistema
enum TaskId : uint8_t {
    TASK_UNKNOWN        = 0x00,
    TASK_SYSTEM         = 0x01,
    TASK_COMM_LINK      = 0x02,
    TASK_NOTIFY_TELEMETRY = 0x03,
    TASK_ALARMS_EVENTS  = 0x04,
    TASK_ISR_ROUTINE    = 0x05, // Para cuando un mensaje se origina en una interrupcion
    TASK_PMIC           = 0x06
};

// Niveles de prioridad sugeridos
enum MsgPriority : uint8_t {
    PRIORITY_LOW        = 0x00,
    PRIORITY_NORMAL     = 0x01,
    PRIORITY_HIGH       = 0x02,
    PRIORITY_CRITICAL   = 0x03
};

// Flags específicos para el control del LED (CMD_LED_NOTIFY)
// Se configuran usando operaciones bit a bit en 8 bits
enum LedNotifyFlags : uint8_t {
    LED_COLOR_OFF    = 0x00,
    LED_COLOR_RED    = 0x01,
    LED_COLOR_GREEN  = 0x02,
    LED_COLOR_BLUE   = 0x04,
    LED_COLOR_YELLOW = 0x03, // RED | GREEN
    LED_COLOR_WHITE  = 0x07, // RED | GREEN | BLUE
    LED_COLOR_MASK   = 0x07,
    
    LED_MODE_SOLID   = 0x10,
    LED_MODE_BLINK   = 0x20,
    LED_MODE_MASK    = 0x30,

    // Tiempo de encendido en modo blink (bit 3)
    LED_ON_300MS     = 0x00,
    LED_ON_1S        = 0x08,
    LED_ON_MASK      = 0x08,

    // Periodo en modo blink (bits 6..7)
    LED_PERIOD_1S    = 0x00,
    LED_PERIOD_10S   = 0x40,
    LED_PERIOD_1MIN  = 0x80,
    LED_PERIOD_MASK  = 0xC0,
    
    // Perfiles pre-armados (como los viejos setLedWarn, setLedNotif)
    LED_PROFILE_WARN  = (LED_COLOR_YELLOW | LED_MODE_SOLID),
    LED_PROFILE_NOTIF = (LED_COLOR_BLUE | LED_MODE_SOLID),
    LED_PROFILE_ALARM = (LED_COLOR_RED | LED_MODE_SOLID)
};

enum VibratorDurationFlags : uint8_t {
    VIB_DURATION_2S = 0x01,
    VIB_DURATION_4S = 0x02,
    VIB_DURATION_7S = 0x04
};

// Formato de Mensaje Universal para todas las tareas (El "Sobre") - Optimizado a 12 Bytes
struct AppMessage {
    MsgPriority priority_level; // Nivel de prioridad (1 byte)
    uint8_t event_id;           // ID del evento o comando a ejecutar (1 byte)
    TaskId emisor_id;           // Quien envia este mensaje (1 byte)
    uint8_t flags;              // Banderas de estado adicionales (1 byte)
    
    // Payload (Carga util)
    void* payload_ptr;          // Puntero genérico a buffer, datos, structs, etc. (4 bytes)
    uint16_t payload_len;       // Largo del buffer apuntado (2 bytes)
    uint16_t reserved;          // Alineación de 32 bits (2 bytes)
};

#define PRE_FALL_PROCESSED_FLAG 0x1
