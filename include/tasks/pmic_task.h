#pragma once
#include <mbed.h>
#include "app/config.h"
#include "tasks/app_messages.h"

class PmicTask {
private:
    PmicTask()
        : _thread(osPriorityNormal, STACK_SIZE_PMIC_TASK),
          _was_charging(false),
          _was_low_battery(false) {}
    ~PmicTask() {}
    PmicTask(const PmicTask&) = delete;
    PmicTask& operator=(const PmicTask&) = delete;

    rtos::Thread _thread;
    bool _was_charging;
    bool _was_low_battery;

    void run();

    template <typename TargetTask>
    void notifyTask(uint8_t event_id, TaskId emisor_id = TASK_PMIC, MsgPriority priority = PRIORITY_NORMAL) {
        AppMessage msg;
        msg.event_id = event_id;
        msg.emisor_id = emisor_id;
        msg.priority_level = priority;
        msg.flags = 0;
        msg.payload_ptr = nullptr;
        msg.payload_len = 0;
        TargetTask::getInstance().sendMsg(&msg);
    }

public:
    static PmicTask& getInstance() {
        static PmicTask instance;
        return instance;
    }
    void init();
};
