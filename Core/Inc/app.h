#ifndef INC_APP_H_
#define INC_APP_H_

#include "main.h"
#include "Addressable_leds.h"
#include "solenoid.h"
#include "servo.h"
#include "motor.h"
#include "string.h"
#include "fdcan.h"
#include "usart.h"
#include "i2c.h"

#define IO2_TIMER	htim7


void app();
void ws2812b_set_single_color(uint8_t index, uint8_t red, uint8_t green, uint8_t blue);
void USB_CDC_RxHandler(uint8_t*, uint32_t);
void process_received_data();
void canbus_send_msg();
void rs485_send_msg();
void rs232_send_msg();
void io2_pulse_ms();
void i2c_transfer();
void i2c_scan();


typedef enum{

    CMD_DC_MOTOR_SET_SPEED,
    CMD_DC_MOTOR_ROTATE_CW,
    CMD_DC_MOTOR_ROTATE_CCW,
    CMD_DC_MOTOR_STOP,
    CMD_SERVO_SET_PARAMS,
    CMD_SERVO_GO_TO_POSITION,
    CMD_LED_SET_COLOR_SINGLE,
    CMD_LED_SET_COLOR_ALL,
    CMD_LED_SET_INDEX,
    CMD_SOLENOID_ON,
	CMD_SOLENOID_ON_PEAK_HOLD,
    CMD_SOLENOID_OFF,
    CMD_SOLENOID_SET_HOLD_DUTY,
    CMD_CANBUS_SEND_MSG,
    CMD_RS485_SEND_MSG,
    CMD_RS232_SEND_MSG,
	CMD_IO2_PULSE_MS,
	CMD_I2C_TRANSFER,           // generic write / read / write->read
	CMD_I2C_SCAN                // probe 0x08..0x77, report which addresses ACK


} UartCommands_e;

typedef struct{
    uint32_t baudrate;
    uint8_t slave_addr;
    uint8_t data_length;
    uint8_t data[16];

}Rs485_t;

typedef struct{
    uint32_t baudrate;
    uint8_t data_length;
    uint8_t data[16];

}Rs232_t;

typedef struct{

    uint32_t Identifier;
    uint32_t IdType;
    uint32_t TxFrameType;
    uint32_t DataLength;
    uint8_t Data[8];

}Canbus_t;

/* ============================================================================
 *  I2C  (mirror of Generic_Board_GUI/serialDefines.h - keep in sync)
 * ==========================================================================*/
#define I2C_HANDLE              hi2c2
#define I2C_MAX_DATA_LEN        16
#define I2C_DEFAULT_TIMEOUT_MS  100
#define I2C_SCAN_TIMEOUT_MS     2

/* TIMINGR values for I2CCLK = 64 MHz (PCLK1), analog filter on, DNF = 0.
 * 100k is the CubeMX value. 400k / 1M are hand-calculated - verify with a scope
 * or CubeMX. 1 MHz (Fm+) also needs strong pull-ups (~1k or lower). */
#define I2C_TIMING_100K         0x10B17DB5
#define I2C_TIMING_400K         0x10C3192D
#define I2C_TIMING_1M           0x00A21121

typedef enum{
    I2C_OP_WRITE,               // START addr+W, [reg], data..., STOP
    I2C_OP_READ,                // [reg write + RESTART] addr+R, data..., STOP
    I2C_OP_WRITE_READ,          // [reg] + data, REPEATED START, read read_length bytes
    I2C_OP_BIT_SET,             // read 1 byte, set bit write_data[0] (0-7), write it back
    I2C_OP_BIT_CLEAR            // read 1 byte, clear bit write_data[0] (0-7), write it back
} I2cOperation_e;

typedef enum{
    I2C_REG_ADDR_NONE   = 0,
    I2C_REG_ADDR_8BIT   = 1,
    I2C_REG_ADDR_16BIT  = 2     // sent MSB first
} I2cRegAddrSize_e;

typedef enum{
    I2C_SPEED_100K,
    I2C_SPEED_400K,
    I2C_SPEED_1M
} I2cSpeed_e;

/* PC -> board payload. Naturally aligned, no padding. sizeof == 26 */
typedef struct{
    uint8_t     operation;                  // I2cOperation_e
    uint8_t     slave_addr;                 // 7-bit address
    uint8_t     reg_addr_size;              // I2cRegAddrSize_e
    uint8_t     speed;                      // I2cSpeed_e
    uint16_t    reg_addr;
    uint16_t    timeout_ms;                 // 0 -> I2C_DEFAULT_TIMEOUT_MS
    uint8_t     write_length;
    uint8_t     read_length;
    uint8_t     write_data[I2C_MAX_DATA_LEN];

}I2c_t;

typedef struct __attribute__((packed)){

    UartCommands_e  command;
    union{
        Canbus_t    canBus;
        Rs485_t     rs485;
        Rs232_t     rs232;
        I2c_t       i2c;
    }payload_u;

    uint16_t        data[4];
    uint32_t        checksum;

}   UartPacketRx_t;

/* ============================================================================
 *  Board -> PC responses   (GUI side: UartPacketRx_t)
 * ==========================================================================*/
#define BOARD_PACKET_SYNC       0xAA        // first byte of every board -> PC packet

typedef enum{
    RSP_ACK,
    RSP_I2C_TRANSFER_RESULT,
    RSP_I2C_SCAN_RESULT,
    RSP_ECHO                                // payload_u.echo = the command packet exactly as received
} UartResponses_e;

/* Same numbering as HAL_StatusTypeDef */
typedef enum{
    STATUS_OK       = 0,
    STATUS_ERROR    = 1,
    STATUS_BUSY     = 2,
    STATUS_TIMEOUT  = 3
} BoardStatus_e;

/* sizeof == 24 */
typedef struct{
    uint8_t     operation;
    uint8_t     slave_addr;
    uint8_t     status;                     // BoardStatus_e
    uint8_t     data_length;
    uint32_t    error_code;                 // HAL_I2C_GetError()
    uint8_t     data[I2C_MAX_DATA_LEN];

}I2cResult_t;

/* sizeof == 20 */
typedef struct{
    uint8_t     status;
    uint8_t     found_count;
    uint8_t     reserved[2];
    uint8_t     addr_bitmap[16];            // bit n set -> address n ACKed

}I2cScanResult_t;

/* Header is 4 bytes so payload_u is 4-byte aligned (Cortex-M0+). sizeof == 52 */
typedef struct __attribute__((packed)){

    uint8_t         sync;                   // BOARD_PACKET_SYNC
    uint8_t         response;               // UartResponses_e
    uint8_t         source_command;         // UartCommands_e this answers
    uint8_t         reserved;
    union{
        I2cResult_t     i2cResult;
        I2cScanResult_t i2cScan;
        UartPacketRx_t  echo;               // 41 bytes -> union padded to 44
    }payload_u;
    uint32_t        checksum;               // XOR of all 32-bit words before it

}   UartPacketTx_t;

/* Must match the GUI byte for byte. If the UartPacketRx_t check fails, the
 * enum 'command' is not 1 byte (-fshort-enums missing). */
_Static_assert(sizeof(I2c_t)            == 26, "I2c_t size mismatch with GUI");
_Static_assert(sizeof(I2cResult_t)      == 24, "I2cResult_t size mismatch with GUI");
_Static_assert(sizeof(I2cScanResult_t)  == 20, "I2cScanResult_t size mismatch with GUI");
_Static_assert(sizeof(UartPacketRx_t)   == 41, "UartPacketRx_t size mismatch with GUI");
_Static_assert(sizeof(UartPacketTx_t)   == 52, "UartPacketTx_t size mismatch with GUI");


#endif /* INC_APP_H_ */
