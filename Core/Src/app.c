#include "app.h"
#include "usbd_cdc_if.h"
#include <stddef.h>


Led_t ws2812b_led[AL_NUM_OF_LEDS] = {};
Solenoid_t solenoid = {};
Servo_t servo = {};
Motor_t motor = {};
UartPacketRx_t uartRxBuffer = {0};
UartPacketTx_t uartTxBuffer __attribute__((aligned(4))) = {0};   // aligned: payload_u is accessed as 32-bit; must stay valid until USB TX completes
volatile uint8_t uartRxPending = 0;         // set in USB IRQ, cleared in main loop
FDCAN_TxHeaderTypeDef TxHeader;

void HAL_TIM_PWM_CompleteCallback(TIM_HandleTypeDef *htim){
	if(htim == &AL_TIM_HANDLER && htim->Channel == HAL_TIM_ACTIVE_CHANNEL_1){

		HAL_TIM_PWM_Stop_DMA(htim, AL_TIM_CH);

	}
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim){

	if(htim->Instance == TIM14)
		solenoid_check_peak_timeout(&solenoid, htim);

	if(htim->Instance == TIM7){	//TODO: Change to IO2_TIMER define

		HAL_TIM_Base_Stop_IT(htim);
		HAL_GPIO_WritePin(IO2_GPIO_Port, IO2_Pin, GPIO_PIN_RESET);

	}


}


void ws2812b_set_single_color(uint8_t index, uint8_t red, uint8_t green, uint8_t blue){

	al_setSingleLed(ws2812b_led, index, red, green, blue);
	al_updateColors(ws2812b_led);
}


void USB_CDC_RxHandler(uint8_t* Buf, uint32_t Len)
{

	/* Runs in the USB IRQ (priority 0, above SysTick) -> HAL_GetTick() is frozen here,
	 * so no blocking work: copy the packet and let app() process it.
	 * A packet that arrives while the previous one is still being processed is dropped. */
	if(Len >= sizeof(uartRxBuffer) && uartRxPending == 0)
	{
		memcpy(&uartRxBuffer, Buf, sizeof(uartRxBuffer));
		uartRxPending = 1;
	}
}


void canbus_send_msg(){

	TxHeader.Identifier = uartRxBuffer.payload_u.canBus.Identifier;
	if(uartRxBuffer.payload_u.canBus.IdType == 0)
		TxHeader.IdType = FDCAN_STANDARD_ID;
	else
		TxHeader.IdType = FDCAN_EXTENDED_ID;

	if(uartRxBuffer.payload_u.canBus.TxFrameType == 0)
		TxHeader.TxFrameType = FDCAN_DATA_FRAME;
	else
		TxHeader.TxFrameType = FDCAN_REMOTE_FRAME;

	TxHeader.DataLength = uartRxBuffer.payload_u.canBus.DataLength;

	if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &TxHeader, uartRxBuffer.payload_u.canBus.Data) == HAL_OK) {
	}

}

void rs485_send_msg(){
	//huart2

	Rs485_t rs485 = uartRxBuffer.payload_u.rs485;

	if (rs485.baudrate > 0 && huart2.Init.BaudRate != rs485.baudrate) {
			huart2.Init.BaudRate = rs485.baudrate;
			HAL_UART_Init(&huart2);
	}

	// 2. Construct TX Frame [Slave Address (1 byte) + Data Payload]
		uint8_t txBuffer[17];
		uint8_t len = rs485.data_length;
		if (len > 16) len = 16; // Prevent buffer overrun

		txBuffer[0] = rs485.slave_addr;
		memcpy(&txBuffer[1], rs485.data, len);
		HAL_GPIO_WritePin(RS485_DE_GPIO_Port, RS485_DE_Pin, GPIO_PIN_SET);
		HAL_UART_Transmit(&huart2, txBuffer, len + 1, HAL_MAX_DELAY);
		HAL_GPIO_WritePin(RS485_DE_GPIO_Port, RS485_DE_Pin, GPIO_PIN_RESET);

}


void rs232_send_msg(){
	//huart5
	Rs232_t rs232 = uartRxBuffer.payload_u.rs232;

		if (rs232.baudrate > 0 && huart5.Init.BaudRate != rs232.baudrate) {
			huart5.Init.BaudRate = rs232.baudrate;
			HAL_UART_Init(&huart5);
		}

		uint8_t len = rs232.data_length;
		if (len > 16) len = 16; // Prevent buffer overrun

		HAL_UART_Transmit(&huart5, rs232.data, len, HAL_MAX_DELAY);

}

void io2_pulse_ms(){

	__HAL_TIM_SET_AUTORELOAD(&IO2_TIMER, uartRxBuffer.data[0] -1);
	__HAL_TIM_SET_COUNTER(&IO2_TIMER,0);
	HAL_TIM_Base_Start_IT(&IO2_TIMER);
	HAL_GPIO_WritePin(IO2_GPIO_Port, IO2_Pin, GPIO_PIN_SET);

}

/* ============================================================================
 *  Board -> PC
 * ==========================================================================*/
extern USBD_HandleTypeDef hUsbDeviceFS;

/* uartTxBuffer is read by the USB peripheral until the IN transfer completes,
 * so wait for the previous packet to finish before overwriting it. */
static void usb_tx_wait_idle(uint32_t timeout_ms){

	USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef*)hUsbDeviceFS.pClassData;
	uint32_t start = HAL_GetTick();

	while(hcdc != NULL && hcdc->TxState != 0){
		if(HAL_GetTick() - start > timeout_ms)
			break;							// host not reading (port closed) - give up
	}
}

/* Get the TX buffer ready for a new packet: wait until free, clear, set header */
static void tx_begin(uint8_t response, uint8_t source_command){

	usb_tx_wait_idle(20);
	memset(&uartTxBuffer, 0, sizeof(uartTxBuffer));
	uartTxBuffer.sync           = BOARD_PACKET_SYNC;
	uartTxBuffer.response       = response;
	uartTxBuffer.source_command = source_command;
}

static void send_response(){

	/* XOR of every 32-bit word before the checksum field */
	uint32_t checksum = 0;
	uint32_t word;
	const uint8_t *p = (const uint8_t*)&uartTxBuffer;
	for(uint32_t i = 0; i < offsetof(UartPacketTx_t, checksum); i += 4){
		memcpy(&word, &p[i], 4);
		checksum ^= word;
	}
	uartTxBuffer.checksum = checksum;

	/* Previous IN transfer may still be in flight - retry for up to 10 ms */
	uint32_t start = HAL_GetTick();
	while(CDC_Transmit_FS((uint8_t*)&uartTxBuffer, sizeof(uartTxBuffer)) == USBD_BUSY){
		if(HAL_GetTick() - start > 10)
			break;
	}
}

/* Send the received command straight back, byte for byte, before executing it */
static void send_echo(){

	tx_begin(RSP_ECHO, uartRxBuffer.command);
	memcpy((uint8_t*)&uartTxBuffer + offsetof(UartPacketTx_t, payload_u), &uartRxBuffer, sizeof(uartRxBuffer));
	send_response();
}

/* ============================================================================
 *  I2C
 * ==========================================================================*/
static void i2c_set_speed(uint8_t speed){

	uint32_t timing;
	switch(speed){
	case I2C_SPEED_400K:	timing = I2C_TIMING_400K;	break;
	case I2C_SPEED_1M:		timing = I2C_TIMING_1M;		break;
	default:				timing = I2C_TIMING_100K;	break;
	}

	if(I2C_HANDLE.Init.Timing != timing){
		I2C_HANDLE.Init.Timing = timing;
		HAL_I2C_Init(&I2C_HANDLE);			// keeps analog filter ON, DNF = 0
	}
}

/* Wait for an _IT transfer to finish. Returns HAL-style status. */
static HAL_StatusTypeDef i2c_wait_ready(uint32_t start, uint32_t timeout){

	while(HAL_I2C_GetState(&I2C_HANDLE) != HAL_I2C_STATE_READY){
		if(HAL_GetTick() - start > timeout){
			HAL_I2C_Master_Abort_IT(&I2C_HANDLE, I2C_HANDLE.Devaddress);
			return HAL_TIMEOUT;
		}
	}
	return (HAL_I2C_GetError(&I2C_HANDLE) == HAL_I2C_ERROR_NONE) ? HAL_OK : HAL_ERROR;
}

/* tx bytes, REPEATED START, rx bytes - any tx length (HAL_I2C_Mem_Read only allows 1-2) */
static HAL_StatusTypeDef i2c_write_read(uint16_t addr, uint8_t *tx, uint16_t txLen,
										uint8_t *rx, uint16_t rxLen, uint32_t timeout){

	uint32_t start = HAL_GetTick();
	HAL_StatusTypeDef st;

	if(txLen == 0)
		return HAL_I2C_Master_Receive(&I2C_HANDLE, addr, rx, rxLen, timeout);

	if(rxLen == 0)
		return HAL_I2C_Master_Transmit(&I2C_HANDLE, addr, tx, txLen, timeout);

	st = HAL_I2C_Master_Seq_Transmit_IT(&I2C_HANDLE, addr, tx, txLen, I2C_FIRST_FRAME);
	if(st != HAL_OK) return st;
	st = i2c_wait_ready(start, timeout);
	if(st != HAL_OK) return st;

	st = HAL_I2C_Master_Seq_Receive_IT(&I2C_HANDLE, addr, rx, rxLen, I2C_LAST_FRAME);
	if(st != HAL_OK) return st;
	return i2c_wait_ready(start, timeout);
}

void i2c_transfer(){

	I2c_t req = uartRxBuffer.payload_u.i2c;		// copy out of packed buffer
	uint8_t  tx[2 + I2C_MAX_DATA_LEN];
	uint16_t txLen = 0;
	uint8_t  rxLen = req.read_length;
	uint8_t  wrLen = req.write_length;
	uint32_t timeout = req.timeout_ms ? req.timeout_ms : I2C_DEFAULT_TIMEOUT_MS;
	uint16_t addr = (uint16_t)(req.slave_addr & 0x7F) << 1;	// HAL wants 8-bit form
	HAL_StatusTypeDef st;

	if(wrLen > I2C_MAX_DATA_LEN) wrLen = I2C_MAX_DATA_LEN;
	if(rxLen > I2C_MAX_DATA_LEN) rxLen = I2C_MAX_DATA_LEN;

	/* Build TX: [register address, MSB first] + write data */
	if(req.reg_addr_size == I2C_REG_ADDR_16BIT)
		tx[txLen++] = (uint8_t)(req.reg_addr >> 8);
	if(req.reg_addr_size != I2C_REG_ADDR_NONE)
		tx[txLen++] = (uint8_t)(req.reg_addr & 0xFF);

	tx_begin(RSP_I2C_TRANSFER_RESULT, CMD_I2C_TRANSFER);
	I2cResult_t *res = (I2cResult_t *)((uint8_t *)&uartTxBuffer + offsetof(UartPacketTx_t, payload_u));	// aligned: buffer aligned(4) + 4-byte header

	i2c_set_speed(req.speed);

	switch(req.operation){
	case I2C_OP_WRITE:
		memcpy(&tx[txLen], req.write_data, wrLen);
		txLen += wrLen;
		st = HAL_I2C_Master_Transmit(&I2C_HANDLE, addr, tx, txLen, timeout);
		rxLen = 0;
		break;

	case I2C_OP_READ:			// register (if any) only, then read
		st = i2c_write_read(addr, tx, txLen, res->data, rxLen, timeout);
		break;

	case I2C_OP_WRITE_READ:
		memcpy(&tx[txLen], req.write_data, wrLen);
		txLen += wrLen;
		st = i2c_write_read(addr, tx, txLen, res->data, rxLen, timeout);
		break;

	case I2C_OP_BIT_SET:		// read-modify-write of one byte; reply data = [old, new]
	case I2C_OP_BIT_CLEAR:
	{
		uint8_t mask = (uint8_t)(1u << (req.write_data[0] & 0x07));
		uint8_t value = 0;

		st = i2c_write_read(addr, tx, txLen, &value, 1, timeout);	// [reg] + read current value
		if(st == HAL_OK){
			res->data[0] = value;
			value = (req.operation == I2C_OP_BIT_SET) ? (uint8_t)(value | mask) : (uint8_t)(value & ~mask);
			tx[txLen] = value;											// [reg] + new value
			st = HAL_I2C_Master_Transmit(&I2C_HANDLE, addr, tx, txLen + 1, timeout);
			res->data[1] = value;
		}
		rxLen = 2;
		break;
	}

	default:
		st = HAL_ERROR;
		rxLen = 0;
		break;
	}

	res->operation   = req.operation;
	res->slave_addr  = req.slave_addr;
	res->status      = (uint8_t)st;
	res->error_code  = HAL_I2C_GetError(&I2C_HANDLE);
	res->data_length = (st == HAL_OK) ? rxLen : 0;

	send_response();
}

void i2c_scan(){

	I2c_t req = uartRxBuffer.payload_u.i2c;		// uses .speed only

	tx_begin(RSP_I2C_SCAN_RESULT, CMD_I2C_SCAN);
	I2cScanResult_t *res = &uartTxBuffer.payload_u.i2cScan;

	i2c_set_speed(req.speed);

	for(uint8_t a = 0x08; a <= 0x77; a++){
		if(HAL_I2C_IsDeviceReady(&I2C_HANDLE, (uint16_t)a << 1, 1, I2C_SCAN_TIMEOUT_MS) == HAL_OK){
			res->addr_bitmap[a >> 3] |= (uint8_t)(1u << (a & 7));
			res->found_count++;
		}
	}

	res->status = STATUS_OK;

	send_response();
}


void process_received_data(){

	switch(uartRxBuffer.command){

	case CMD_DC_MOTOR_ROTATE_CCW:
		motor_set_direction(&motor, MOTOR_DIRECTION_CCW);
		motor_set_speed(&motor, uartRxBuffer.data[0]);
		motor_en(&motor, 1);
		break;

	case CMD_DC_MOTOR_ROTATE_CW:
		motor_set_direction(&motor, MOTOR_DIRECTION_CW);
		motor_set_speed(&motor, uartRxBuffer.data[0]);
		motor_en(&motor, 1);
		break;

	case CMD_DC_MOTOR_STOP:
		motor_en(&motor, 0);
		break;

	case CMD_LED_SET_COLOR_SINGLE:
		if(uartRxBuffer.data[1] <= 255 && uartRxBuffer.data[2] <= 255 && uartRxBuffer.data[3] <= 255 && uartRxBuffer.data[4] <= 255)
		{
			al_setSingleLed(ws2812b_led, uartRxBuffer.data[0],uartRxBuffer.data[1], uartRxBuffer.data[2], uartRxBuffer.data[3]);
			al_updateColors(ws2812b_led);
		}
	case CMD_SERVO_SET_PARAMS:
		servo_set_params(&servo, uartRxBuffer.data[0], uartRxBuffer.data[1], uartRxBuffer.data[2]);
		break;

	case CMD_SERVO_GO_TO_POSITION:
		servo_drive(&servo, uartRxBuffer.data[0]);
		break;

	case CMD_SOLENOID_OFF:
		solenoid_off(&solenoid);
		break;

	case CMD_SOLENOID_ON:
		solenoid_on(&solenoid);
		break;

	case CMD_SOLENOID_ON_PEAK_HOLD:
		solenoid_on_peak_hold(&solenoid);
		break;

	case CMD_SOLENOID_SET_HOLD_DUTY:
		solenoid_set_hold_duty(&solenoid, uartRxBuffer.data[0]);
		break;

	case CMD_CANBUS_SEND_MSG:
		canbus_send_msg();
		break;

	case CMD_RS485_SEND_MSG:
		rs485_send_msg();
		break;

	case CMD_RS232_SEND_MSG:
		rs232_send_msg();
		break;

	case CMD_IO2_PULSE_MS:
		io2_pulse_ms();
		break;

	case CMD_I2C_TRANSFER:
		i2c_transfer();
		break;

	case CMD_I2C_SCAN:
		i2c_scan();
		break;

	default:
		break;
	}
}



void app(){

	al_init(ws2812b_led);
	servo_init(&servo, &htim2, TIM_CHANNEL_1,270,500,2500);
	motor_init(&motor, &htim16, TIM_CHANNEL_1);
	solenoid_init(&solenoid, &htim14, TIM_CHANNEL_1, &htim17, 30);

	// CANBUS Init
	TxHeader.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
	TxHeader.BitRateSwitch = FDCAN_BRS_OFF;       // Disable FD Bit Rate Switching
	TxHeader.FDFormat = FDCAN_CLASSIC_CAN;        // Classic CAN Mode
	TxHeader.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
	TxHeader.MessageMarker = 0;

	if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK) {
	    Error_Handler();
	}

	__HAL_TIM_SET_AUTORELOAD(&htim2, 99);
	__HAL_TIM_SET_COMPARE(&htim2, TIM_CHANNEL_4, 65);
	HAL_TIM_PWM_Start(&htim2, TIM_CHANNEL_4);


	while(1){

		if(uartRxPending){
			send_echo();				// 1. echo the command back to the PC
			process_received_data();	// 2. then execute it (may send its own response)
			uartRxPending = 0;
		}

		static uint32_t blink_timer = 0;
		if(HAL_GetTick() - blink_timer > 1000)
		{
		  blink_timer = HAL_GetTick();
		  HAL_GPIO_TogglePin(USER_LED_GPIO_Port, USER_LED_Pin);
		  // Push message to FIFO

//		  HAL_I2C_Master_Transmit(&hi2c2, 0x50, TxData, sizeof(TxData), 100);
//		  HAL_I2C_Master_Receive(&hi2c2, 0x50, TxData, sizeof(TxData), 100);


		}
//		  CDC_Transmit_FS(TxBuffer, TxBufferLen);
//		  HAL_Delay(100);


	}
}
