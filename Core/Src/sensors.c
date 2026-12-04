#include "sensors.h"
#include "main.h"
#include "sm.h"
#include "uart_cmd.h"
#include <stdbool.h>
#include <stdint.h>

// iks4a1 datasheet provides sensor address with SDO set to either hi or lo by default.
// for example, the LSM6DSV16X has default address D7h with SDO default hi.
// In the LSM6DSV16X datasheet, it states:
//  "The slave address (SAD) associated to the LSM6DSV16X is 110101xb."
// With SDO hi, that becomes 1101011.
// this must then be left shifted to provide a r/w bit which the HAL_I2C_R/W functions set
// 1101011 << 1 = 1101 0110 (D6h)
// For read, the address becomes 1101 0111 (D7h)

// STTS22H 0011 1000
// 0111 0000
// 0x70

// LSM6DSV16X 0110 1011
// 1101 0110
// 0xD6

// LPS22DF 0101 1101
// 1011 1010
// 0xBA

// SHT40AD1B has no hi or lo default, DS specifies 89h
// 1000 1001 -- read bit is set to 1
// clear r/w bit 1000 1000
//  0x88

#define STTS22H_ADD 0x70    // temperature
#define LSM6DSV16X_ADD 0xD6 // IMU
#define LPS22DF_ADD 0xBA    // pressure
#define SHT40_AD1B_ADD 0x88 // temperature & humidity

#define SHT40_AD1B_CRC_POLY 0x31

#define LSM6DSV16X_WHO_AM_I 0x70
#define LPS22DF_WHO_AM_I 0xB4

#define LSM6DSV16X_INT1_CTRL 0x0D
#define LSM6DSV16X_INT2_CTRL 0x0E
#define LSM6DSV16X_CTRL1 0x10
#define LSM6DSV16X_CTRL2 0x11
#define LSM6DSV16X_CTRL4 0x13
#define LSM6DSV16X_CTRL6 0x15
#define LSM6DSV16X_CTRL8 0x17
#define LSM6DSV16X_STATUS_REG 0x1E
#define LSM6DSV16X_ODR_TRIG_CFG 0x06

#define LSM6DSV16X_OUTX_L_G 0x22
#define LSM6DSV16X_OUTX_H_G 0x23
#define LSM6DSV16X_OUTY_L_G 0x24
#define LSM6DSV16X_OUTY_H_G 0x25
#define LSM6DSV16X_OUTZ_L_G 0x26
#define LSM6DSV16X_OUTZ_H_G 0x27

#define LSM6DSV16X_OUTX_L_A 0x28
#define LSM6DSV16X_OUTX_H_A 0x29
#define LSM6DSV16X_OUTY_L_A 0x2A
#define LSM6DSV16X_OUTY_H_A 0x2B
#define LSM6DSV16X_OUTZ_L_A 0x2C
#define LSM6DSV16X_OUTZ_H_A 0x2D

#define LPS22DF_CTRL1 0x10
#define LPS22DF_STATUS_REG 0x27
#define LPS22DF_PRESS_OUT_XL 0x28
#define LPS22DF_PRESS_OUT_L 0x29
#define LPS22DF_PRESS_OUT_H 0x2A

// linear accel sensitivity
#define LSM6DSV16X_LA_SO 0.061f
// angular rate sensitivity
#define LSM6DSV16X_G_SO 8.75f

// pressure sensitivity
#define LPS22DF_PSENS 4096

#define TWO_POW_24 16777216

extern I2C_HandleTypeDef hi2c1;
extern UART_HandleTypeDef huart2;

typedef enum
{
    ID_MISMATCH,
    READ_READY_ERR,
    WRITE_ERR,
    STATUS_REG_READ_ERR,
    ACCEL_DATA_READ_ERR,
    GYRO_DATA_READ_ERR,
    PRESS_DATA_READ_ERR,
    NONE
} SensorErrors;

typedef enum
{
    LSM6DSV16X,
    LPS22DF,
    SHT40_AD1B
} Sensors;

struct SensorCodes
{
    Sensors Sensor;
    SensorErrors SensorError;
    HAL_StatusTypeDef DeviceReadyStatus;
    HAL_StatusTypeDef WhoAmI_Read;
};

const char *SensorStatuses[4];
const char *const SensorErrorsStr[] = {[ID_MISMATCH] = "ID_MISMATCH",
                                       [NONE] = "NONE",
                                       [READ_READY_ERR] = "READ_READY_ERR",
                                       [WRITE_ERR] = "WRITE_ERR",
                                       [STATUS_REG_READ_ERR] = "STATUS_REG_READ_ERR",
                                       [ACCEL_DATA_READ_ERR] = "ACCEL_DATA_READ_ERR",
                                       [GYRO_DATA_READ_ERR] = "GYRO_DATA_READ_ERR",
                                       [PRESS_DATA_READ_ERR] = "PRESS_DATA_READ_ERR"};
const char *const SensorsStr[] = {[LSM6DSV16X] = "LSM6DSV16X", [LPS22DF] = "LPS22DF", [SHT40_AD1B] = "SHT40_AD1B"};
const char *const HAL_StatusStr[] = {
    [HAL_OK] = "HAL_OK", [HAL_ERROR] = "HAL_ERROR", [HAL_BUSY] = "HAL_BUSY", [HAL_TIMEOUT] = "HAL_TIMEOUT"};

// SHT40 returns 6 bytes of data, 2 2-byte temp/humidity and 1 crc for each
uint8_t SHT40_AD1B_RX[6] = {0};
uint8_t SHT40_AD1B_CRC1 = 0xFF;
uint8_t SHT40_AD1B_CRC2 = 0xFF;

// initialize with non-existing code
struct SensorCodes LSM6DSV16X_SensorCodes = {LSM6DSV16X, NONE, -1, -1};
struct SensorCodes LPS22DF_SensorCodes = {LPS22DF, NONE, -1, -1};
struct SensorCodes SHT40_AD1B_SensorCodes = {SHT40_AD1B, NONE, -1, -1};

// float LSM6DSV16X_Data[6] = {0, 0, 0, 0, 0, 0};
LSM6DSV16X_Sample _LSM6DSV16X_Sample = {0};
LSM6DSV16X_Sample *_LSM6DSV16X_Sample_Ptr = NULL;

void CALC_SHT40_AD1B_CRC(uint8_t *data, uint8_t *crc, uint8_t num_bytes)
{

    // At start up, algorithm sets CRC to the initial CRC value XOR with the dividend.
    // Once CRC MSB is equal to one, algorithm shifts CRC one bit to the left and XORs it with the generator polynomial.
    // Otherwise, it only shifts CRC one bit to the left.
    // Figure below describes the algorithm used in STM32 MCUs.

    for (int i = 0; i < num_bytes; ++i)
    {
        *crc ^= *(data + i);
        for (int i = 0; i < 8; ++i)
        {
            // leading bit is 1
            if (*crc & 0x80)
            {
                *crc = (*crc << 1) ^ SHT40_AD1B_CRC_POLY;
            }

            else
            {
                *crc <<= 1;
            }
        }
    }
}

void Sensor_StatusToString(struct SensorCodes *sensorCode)
{
    SensorStatuses[0] = SensorsStr[sensorCode->Sensor];
    SensorStatuses[1] = HAL_StatusStr[sensorCode->DeviceReadyStatus];
    SensorStatuses[2] = HAL_StatusStr[sensorCode->WhoAmI_Read];
    SensorStatuses[3] = SensorErrorsStr[sensorCode->SensorError];
}

// check whoami registers
bool Sensors_Init()
{
    LSM6DSV16X_ErrorCode_Reset();
    uint8_t whoami = 0;

    // LSM6DSV16X
    LSM6DSV16X_SensorCodes.DeviceReadyStatus = HAL_I2C_IsDeviceReady(&hi2c1, LSM6DSV16X_ADD, 3, 100);
    LSM6DSV16X_SensorCodes.WhoAmI_Read = HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, 0x0F, 1, &whoami, 1, 100);

    if (whoami != LSM6DSV16X_WHO_AM_I)
    {
        LSM6DSV16X_SensorCodes.SensorError = ID_MISMATCH;
    }

    if (LSM6DSV16X_SensorCodes.DeviceReadyStatus != HAL_OK || LSM6DSV16X_SensorCodes.WhoAmI_Read != HAL_OK ||
        LSM6DSV16X_SensorCodes.SensorError != NONE)
    {
        Sensor_StatusToString(&LSM6DSV16X_SensorCodes);
        UartCmd_PrintSensorStatus(SensorStatuses);
        return false;
    }

    // LPS22DF
    LPS22DF_SensorCodes.DeviceReadyStatus = HAL_I2C_IsDeviceReady(&hi2c1, LPS22DF_ADD, 3, 100);
    LPS22DF_SensorCodes.WhoAmI_Read = HAL_I2C_Mem_Read(&hi2c1, LPS22DF_ADD, 0x0F, 1, &whoami, 1, 100);

    if (whoami != LPS22DF_WHO_AM_I)
    {
        LPS22DF_SensorCodes.SensorError = ID_MISMATCH;
    }

    if (LPS22DF_SensorCodes.DeviceReadyStatus != HAL_OK || LPS22DF_SensorCodes.WhoAmI_Read != HAL_OK ||
        LPS22DF_SensorCodes.SensorError != NONE)
    {
        Sensor_StatusToString(&LPS22DF_SensorCodes);
        UartCmd_PrintSensorStatus(SensorStatuses);
        return false;
    }

    // SHT40_AD1B does not have WHOAMI register, use serial #
    //[2 * 8-bit data; 8-bit CRC; 2 * 8-bit data; 8-bit CRC]
    uint8_t SHT40_AD1B_SRL_CMD = 0x89;
    SHT40_AD1B_SensorCodes.DeviceReadyStatus =
        HAL_I2C_Master_Transmit(&hi2c1, SHT40_AD1B_ADD, &SHT40_AD1B_SRL_CMD, 1, 100);
    HAL_Delay(20);
    SHT40_AD1B_SensorCodes.WhoAmI_Read = HAL_I2C_Master_Receive(&hi2c1, SHT40_AD1B_ADD, SHT40_AD1B_RX, 6, 100);

    CALC_SHT40_AD1B_CRC(&SHT40_AD1B_RX[0], &SHT40_AD1B_CRC1, 2);
    CALC_SHT40_AD1B_CRC(&SHT40_AD1B_RX[3], &SHT40_AD1B_CRC2, 2);

    // compare against reference crc
    if (SHT40_AD1B_CRC1 != SHT40_AD1B_RX[2] || SHT40_AD1B_CRC2 != SHT40_AD1B_RX[5])
    {
        SHT40_AD1B_SensorCodes.SensorError = ID_MISMATCH;
    }

    if (SHT40_AD1B_SensorCodes.DeviceReadyStatus != HAL_OK || SHT40_AD1B_SensorCodes.WhoAmI_Read != HAL_OK ||
        SHT40_AD1B_SensorCodes.SensorError != NONE)
    {
        Sensor_StatusToString(&SHT40_AD1B_SensorCodes);
        UartCmd_PrintSensorStatus(SensorStatuses);
        return false;
    }

    UartCmd_PrintSensorInitOk();
    return true;
}

bool LSM6DSV16X_ODR_Init()
{
    uint8_t tx_byte = 0x00;

    // set accel in power-down
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL1, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // set gyro in power-down
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL2, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // set 12 samples per period
    tx_byte = 0x06;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_ODR_TRIG_CFG, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // set accel to odr-trigger mode
    tx_byte = 0x30;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL1, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // set gyro to odr-trigger mode
    tx_byte = 0x30;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL2, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // odr sensitive to rising edge of pulse
    tx_byte = 0x01;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL4, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // start tim3 pulse
    Start_TIM3_Pulse();

    // set accel ODRsel to 12.5hz
    tx_byte = 0x33;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL1, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    // set gyro ODRsel to 12.5hz
    tx_byte = 0x33;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL2, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    return true;
}

bool LSM6DSV16X_DR_Int()
{
    uint8_t tx_byte = 0x03;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_INT1_CTRL, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return write_err();
    }

    return true;
}

// settings for data reading
bool LSM6DSV16X_Set_Scale()
{
    // accelerometer
    //  set full scale to +-2g
    uint8_t tx_byte = 0x00;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL8, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = READ_READY_ERR;
        return false;
    }

    // gyro
    //  set dps to +-250
    tx_byte = 0x01;
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL6, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = READ_READY_ERR;
        Sensor_StatusToString(&LSM6DSV16X_SensorCodes);
        UartCmd_PrintSensorStatus(SensorStatuses);
        return false;
    }

    UartCmd_PrintSensorReadReady("LSM6DSV16X");

    return true;
}

bool LPS22DF_Read_Ready()
{
    // set ODR = 50hz
    uint8_t tx_byte = 0x2F;

    if (HAL_I2C_Mem_Write(&hi2c1, LPS22DF_ADD, LPS22DF_CTRL1, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        LPS22DF_SensorCodes.SensorError = READ_READY_ERR;
        Sensor_StatusToString(&LPS22DF_SensorCodes);
        UartCmd_PrintSensorStatus(SensorStatuses);
        return false;
    }

    UartCmd_PrintSensorReadReady("LPS22DF");

    return true;
}

bool Attempt_Sensors_Init()
{
    // 3 tries to initialize sensors
    for (int i = 0; i < 3; ++i)
    {
        if (Sensors_Init() && LSM6DSV16X_Set_Scale())
        {
            if (LSM6DSV16X_ODR_Init() && LSM6DSV16X_DR_Int())
            {
                return true;
            }
        }

        // power down sensors and reset tim3 before retry
        if (!LSM6DSV16X_Reset())
        {
            return false;
        }

        IWDG_Refresh();
    }

    return false;
}

bool LSM6DSV16X_Reset()
{
    uint8_t tx_byte = 0x00;

    // stop time first to prevent partial reset on following i2c write fail
    Stop_TIM3_Pulse();

    // set accel in power-down
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL1, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return false;
    }

    // set gyro in power-down
    if (HAL_I2C_Mem_Write(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_CTRL2, 1, &tx_byte, 1, 100) != HAL_OK)
    {
        return false;
    }

    return true;
}

SensorReadStatus LSM6DSV16X_ReadData()
{

    uint8_t AccelDataH;
    uint8_t AccelDataL;
    uint8_t GyroDataH;
    uint8_t GyroDataL;
    uint8_t status = 0;

    LSM6DSV16X_ErrorCode_Reset();

    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_STATUS_REG, 1, &status, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = STATUS_REG_READ_ERR;
        return READ_FAIL;
    }

    // accel
    //  x-axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTX_L_A, 1, &AccelDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTX_H_A, 1, &AccelDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t ax_raw = (int16_t)(((uint16_t)AccelDataH << 8) | AccelDataL);
    float ax_mg = LSM6DSV16X_LA_SO * (float)ax_raw;
    float ax_g = ax_mg / 1000.0f;
    _LSM6DSV16X_Sample.ax_g = ax_g;
    // LSM6DSV16X_Data[0] = ax_g;

    // y-axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTY_L_A, 1, &AccelDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTY_H_A, 1, &AccelDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t ay_raw = (int16_t)(((uint16_t)AccelDataH << 8) | AccelDataL);
    float ay_mg = LSM6DSV16X_LA_SO * (float)ay_raw;
    float ay_g = ay_mg / 1000.0f;
    // LSM6DSV16X_Data[1] = ay_g;
    _LSM6DSV16X_Sample.ay_g = ay_g;

    // z-axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTZ_L_A, 1, &AccelDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTZ_H_A, 1, &AccelDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = ACCEL_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t az_raw = (int16_t)(((uint16_t)AccelDataH << 8) | AccelDataL);
    float az_mg = LSM6DSV16X_LA_SO * (float)az_raw;
    float az_g = az_mg / 1000.0f;
    // LSM6DSV16X_Data[2] = az_g;
    _LSM6DSV16X_Sample.az_g = az_g;

    // gyro
    //  x axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTX_L_G, 1, &GyroDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTX_H_G, 1, &GyroDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t mdps_x_raw = (int16_t)(((uint16_t)GyroDataH << 8) | GyroDataL);
    float mdps_x_float = LSM6DSV16X_G_SO * (float)mdps_x_raw;
    float dps_x = mdps_x_float / 1000.0f;
    // LSM6DSV16X_Data[3] = dps_x;
    _LSM6DSV16X_Sample.dps_x = dps_x;

    // y axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTY_L_G, 1, &GyroDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTY_H_G, 1, &GyroDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t mdps_y_raw = (int16_t)(((uint16_t)GyroDataH << 8) | GyroDataL);
    float mdps_y_float = LSM6DSV16X_G_SO * (float)mdps_y_raw;
    float dps_y = mdps_y_float / 1000.0f;
    // LSM6DSV16X_Data[4] = dps_y;
    _LSM6DSV16X_Sample.dps_y = dps_y;

    // z axis
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTZ_L_G, 1, &GyroDataL, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }
    if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_OUTZ_H_G, 1, &GyroDataH, 1, 100) != HAL_OK)
    {
        LSM6DSV16X_SensorCodes.SensorError = GYRO_DATA_READ_ERR;
        return READ_FAIL;
    }

    // combine data L/H into one 16-bit word and apply sensitivity factor
    int16_t mdps_z_raw = (int16_t)(((uint16_t)GyroDataH << 8) | GyroDataL);
    float mdps_z_float = LSM6DSV16X_G_SO * (float)mdps_z_raw;
    float dps_z = mdps_z_float / 1000.0f;
    // LSM6DSV16X_Data[5] = dps_z;
    _LSM6DSV16X_Sample.dps_z = dps_z;

    _LSM6DSV16X_Sample_Ptr = &_LSM6DSV16X_Sample;
    return READ_SUCCESS;
}

float LPS22DF_ReadData()
{
    uint8_t status = 0;
    uint8_t PressDataH;
    uint8_t PressDataL;
    uint8_t PressDataXL;
    int32_t data = 0;
    float pressure = 0;

    if (HAL_I2C_Mem_Read(&hi2c1, LPS22DF_ADD, LPS22DF_STATUS_REG, 1, &status, 1, 100) != HAL_OK)
    {
        LPS22DF_SensorCodes.SensorError = STATUS_REG_READ_ERR;
    }

    if (status & 0x01)
    {
        if (HAL_I2C_Mem_Read(&hi2c1, LPS22DF_ADD, LPS22DF_PRESS_OUT_XL, 1, &PressDataXL, 1, 100) != HAL_OK)
        {
            LPS22DF_SensorCodes.SensorError = PRESS_DATA_READ_ERR;
        }

        if (HAL_I2C_Mem_Read(&hi2c1, LPS22DF_ADD, LPS22DF_PRESS_OUT_L, 1, &PressDataL, 1, 100) != HAL_OK)
        {
            LPS22DF_SensorCodes.SensorError = PRESS_DATA_READ_ERR;
        }

        if (HAL_I2C_Mem_Read(&hi2c1, LPS22DF_ADD, LPS22DF_PRESS_OUT_H, 1, &PressDataH, 1, 100) != HAL_OK)
        {
            LPS22DF_SensorCodes.SensorError = PRESS_DATA_READ_ERR;
        }

        data = (PressDataH << 16) | (PressDataL << 8) | (PressDataXL);

        if (data & 0x800000)
        {
            data -= TWO_POW_24;
        }

        pressure = (float)data / LPS22DF_PSENS;
    }

    return pressure;
}

bool write_err()
{
    LSM6DSV16X_SensorCodes.SensorError = WRITE_ERR;
    Sensor_StatusToString(&LSM6DSV16X_SensorCodes);
    UartCmd_PrintSensorStatus(SensorStatuses);
    return false;
}

bool LSM6DSV16X_DataReady()
{
    uint8_t status = 0;

    uint32_t start_tick = HAL_GetTick();
    // poll status registers for accel/gyro data ready for 100ms
    while (HAL_GetTick() - start_tick < 100)
    {
        if (HAL_I2C_Mem_Read(&hi2c1, LSM6DSV16X_ADD, LSM6DSV16X_STATUS_REG, 1, &status, 1, 100) != HAL_OK)
        {
            continue;
        }
        if (status & 0x01 && status & 0x02)
        {
            return true;
        }
    }

    return false;
}

void LSM6DSV16X_ErrorCode_Reset()
{
    LSM6DSV16X_SensorCodes.SensorError = NONE;
}
