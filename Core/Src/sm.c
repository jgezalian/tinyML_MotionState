#include "sm.h"
#include "main.h"
#include "model.h"
#include "motion_features.h"
#include "motion_sample.h"
#include "sensors.h"
#include "uart_cmd.h"
#include <stdio.h>

typedef enum
{
    NO_STATE,
    BOOT,
    SENSOR_INIT,
    DATA_READ,
    CLASSIFY,
    DEGRADED,
    SAFE_MODE
} States;

const char *const EventsStr[] = {[NO_EVENT] = "NO_EVENT",
                                 [EVENT_BOOT] = "EVENT_BOOT",
                                 [EVENT_BOOT_SUCCESS] = "EVENT_BOOT_SUCESS",
                                 [EVENT_SENSOR_INIT] = "EVENT_SENSOR_INIT",
                                 [EVENT_DATA_READ] = "EVENT_DATA_READ",
                                 [EVENT_CHECK_BUFFER] = "EVENT_CHECK_BUFFER",
                                 [EVENT_CLASSIFY] = "EVENT_CLASSIFY",
                                 [EVENT_ERROR] = "ERROR"};

static States cur_state = NO_STATE;
SensorReadStatus read_status = TO_READ;

char safe_mode_cause[32];
char degraded_mode_cause[32];


void sm_dispatch(Events event)
{
    switch (cur_state)
    {
    case NO_STATE:
        if (event != EVENT_BOOT)
        {
            UartCmd_PrintGeneral("Unexpected event during NO_STATE: ");
            UartCmd_PrintGeneral(EventsStr[event]);
            Error_Handler();
            break;
        }
        cur_state = BOOT;
        break;

    case BOOT:
        if (event == EVENT_BOOT_SUCCESS)
        {
            cur_state = SENSOR_INIT;
        }

        else
        {
            UartCmd_PrintGeneral("Unexpected event during BOOT: ");
            UartCmd_PrintGeneral(EventsStr[event]);
            Error_Handler();
        }

        break;

    case SENSOR_INIT:
        if (event == EVENT_SENSOR_INIT)
        {
            if (Attempt_Sensors_Init())
            {
                cur_state = DATA_READ;
                break;
            }
            else
            {
                cur_state = SAFE_MODE;
                snprintf(safe_mode_cause, sizeof(safe_mode_cause), "SENSOR_INIT_TIMEOUT");
            }
        }

        else
        {
            UartCmd_PrintGeneral("Unexpected event during SENSOR_INIT: ");
            UartCmd_PrintGeneral(EventsStr[event]);
            Error_Handler();
        }
        break;

    case DATA_READ:

        if (event == EVENT_DATA_READ)
        {
            uint32_t start = HAL_GetTick();
            read_status = TO_READ;

            if (LSM6DSV16X_DataReady())
            {
                // retry reads for up to 300ms = 5 missed samples (arbitrary threshold)
                // robust threshold should be determined by fastest motion rate of change
                while (HAL_GetTick() - start < 300)
                {
                    read_status = LSM6DSV16X_ReadData();
                    if (read_status == READ_SUCCESS)
                    {
                        Motion_Sample_Load();
                        MotionBuffer_AddSample(_Motion_Sample);
                        return;
                    }
                    if (read_status == READ_FAIL)
                    {
                        continue;
                    }
                }

                // surpassed threshold, drop frame and restart with empty buffer 
                MotionBuffer_Reset();
                cur_state = DEGRADED;
                snprintf(degraded_mode_cause, sizeof(degraded_mode_cause), "DROPPED FRAME");
            }

            else
            {
                // check status registers to see which sensor is failing to produce
                cur_state = SAFE_MODE;
                snprintf(safe_mode_cause, sizeof(safe_mode_cause), "SENSOR DATA READY FAIL");
            }
        }

        if (event == EVENT_CHECK_BUFFER)
        {
            if (!MotionBuffer_ShouldClassify())
            {
                break;
            }

            _BufferReadyToClassify = READY;
            cur_state = CLASSIFY;
        }
        break;

    case CLASSIFY:

        if (event == EVENT_CLASSIFY)
        {
            Motion_Sample *ordered_window = MotionBuffer_OrderedWindow();

            _features = MotionFeatures_Extract(ordered_window);

            int32_t class_id = MotionModel_Predict(_features);
            const char *class_name = MotionModel_ClassName(class_id);
            UartCmd_PrintPrediction(class_name);
            MotionBuffer_MarkClassified();
            _BufferReadyToClassify = NOT_READY;
            cur_state = DATA_READ;
        }

        break;

    case DEGRADED:
        UartCmd_PrintGeneral("DEGRADED\n\r");
        break;

    case SAFE_MODE:
        UartCmd_PrintGeneral("SAFE MODE\n\r");
        break;

    default:
        break;
    }
}

bool in_safe_mode()
{
    if (cur_state == SAFE_MODE)
        return true;
    return false;
}

bool in_degraded_mode()
{
    if (cur_state == DEGRADED)
        return true;
    return false;
}
