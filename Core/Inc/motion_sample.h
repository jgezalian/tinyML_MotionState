#ifndef MOTION_SAMPLE_H
#define MOTION_SAMPLE_H
#include <stdbool.h>

typedef struct
{
    double a_x;
    double a_y;
    double a_z;
    double dps_x;
    double dps_y;
    double dps_z;
} Motion_Sample;

typedef enum
{
    A_X,
    A_Y,
    A_Z,
    DPS_X,
    DPS_Y,
    DPS_Z
} Motion_Attributes;

typedef enum {
    NOT_READY,
    READY
} BufferReadyToClassify;

extern BufferReadyToClassify _BufferReadyToClassify;

extern Motion_Sample* _Motion_Sample;

void MotionBuffer_AddSample(Motion_Sample *_Motion_Sample);
void MotionBuffer_Reset();
bool MotionBuffer_ShouldClassify(void);
void MotionBuffer_MarkClassified(void);
Motion_Sample *MotionBuffer_OrderedWindow(void);
void MotionBuffer_LoadBumpsTestWindow(void);
void Motion_Sample_Load();

#endif
