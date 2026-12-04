#ifndef SENSORS_H
#define SENSORS_H

#include <stdbool.h>
#include <stdint.h>

extern struct SensorCodes sensorCode;

typedef enum {
    TO_READ,
    READ_SUCCESS,
    READ_FAIL
} SensorReadStatus;

typedef struct
{
    uint32_t timestamp;
    float ax_g;
    float ay_g;
    float az_g;
    float dps_x;
    float dps_y;
    float dps_z;
} LSM6DSV16X_Sample;

extern LSM6DSV16X_Sample *_LSM6DSV16X_Sample_Ptr;

bool Sensors_Init();
bool LSM6DSV16X_ODR_Init();
bool LSM6DSV16X_DR_Int();
bool Attempt_Sensors_Init();
bool LSM6DSV16X_Set_Scale();
bool LSM6DSV16X_Reset();
bool LPS22DF_Read_Ready();
uint8_t SHT40_CRC(uint8_t *data);
void CALC_SHT40_AD1B_CRC(uint8_t *data, uint8_t *crc, uint8_t num_bytes);
void Sensor_StatusToString(struct SensorCodes *sensorCode);
SensorReadStatus LSM6DSV16X_ReadData();
float LPS22DF_ReadData();
bool LSM6DSV16X_DataReady();
bool write_err();
void LSM6DSV16X_ErrorCode_Reset();

#endif
