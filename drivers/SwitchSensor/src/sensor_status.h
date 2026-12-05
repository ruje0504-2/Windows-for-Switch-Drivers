/* SwitchCenter sensor status shared by the SPI and SIO transports. */
#ifndef SWITCH_SENSOR_STATUS_H
#define SWITCH_SENSOR_STATUS_H

#define IOCTL_SWSENS_GET  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_READ_ACCESS)   /* 0x00226080 */
/* SIO UART only. Read through the existing SwitchSensor device handle. */
#define IOCTL_SWSIO_GET_RX_STATS CTL_CODE(FILE_DEVICE_UNKNOWN,0x821,METHOD_BUFFERED,FILE_READ_ACCESS)
typedef struct { ULONG Version, HandledInterrupts, RxLostBatches; } SWSIO_RX_STATS;
#define IOCTL_SWSIO_GET_TIMING_STATS CTL_CODE(FILE_DEVICE_UNKNOWN,0x822,METHOD_BUFFERED,FILE_READ_ACCESS)
typedef struct {
    ULONG Version, PassiveEnabled, FastRequests, IdleRequests;
    ULONG InputFrames, PassiveWindows, WindowTimeouts, CoarseFills;
} SWSIO_TIMING_STATS;
#define IOCTL_SWSIO_GET_CRC_STATS CTL_CODE(FILE_DEVICE_UNKNOWN,0x823,METHOD_BUFFERED,FILE_READ_ACCESS)
enum { SioCrcLearning, SioCrcEnforced, SioCrcDisabled };
typedef struct {
    ULONG Version, State, FullFrames, Mismatches, Rejected, LearningFrames, MatchRun;
} SWSIO_CRC_STATS; /* coherent per-D0 snapshot, 7 ULONGs */
#define SENS_ALS_VALID    1u
#define SENS_IMU_VALID    2u

typedef struct _SWSENS_STATUS {
    ULONG Version;          /* 1 */
    ULONG Flags;            /* SENS_ALS_VALID, SENS_IMU_VALID */
    ULONG LuxMilli;         /* lux x 1000 */
    ULONG Data0;            /* visible + IR */
    ULONG Data1;            /* IR */
    ULONG Gain;             /* 1, 2, 64, 128 */
    LONG AccelX;            /* mg, chip axes */
    LONG AccelY;
    LONG AccelZ;
    ULONG ImuId;            /* WHO_AM_I */
    ULONG Samples;
} SWSENS_STATUS;

static inline VOID SwSensReturnStatus(WDFREQUEST Request, ULONG Code, WDFSPINLOCK Lock, const SWSENS_STATUS *Snapshot)
{
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Info = 0;

    if (Code == IOCTL_SWSENS_GET) {
        SWSENS_STATUS *Out;
        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Out), (PVOID *)&Out, NULL);
        if (NT_SUCCESS(Status)) {
            WdfSpinLockAcquire(Lock);
            *Out = *Snapshot;
            WdfSpinLockRelease(Lock);
            Out->Version = 1;
            Info = sizeof(*Out);
        }
    }
    WdfRequestCompleteWithInformation(Request, Status, Info);
}
#endif
