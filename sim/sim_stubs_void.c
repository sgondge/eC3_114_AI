/* Driver and UI functions with no behaviour in the simulation. Deliberately declared without
 * prototypes: the callers pass their real arguments, which are ignored. Host builds only. */
#define V(n) void n() {}
V(ADC_Configuration) V(AFIO_GPxConfig) V(BFTM_ClearFlag) V(BFTM_EnaCmd) V(BFTM_IntConfig) V(BFTM_SetCompare) V(BFTM_SetCounter)
V(CKCU_PeripClockConfig) V(CRC_Configuration) V(GPIO_DirectionConfig) V(GPIO_DriveConfig) V(GPIO_InputConfig) V(GPIO_PullResistorConfig)
V(GPIO_WriteOutBits) V(I2C0_Configuration) V(I2C0_err_detect) V(I2C1_Configuration) V(I2C1_err_detect) V(LEDC_Configuration)
V(LEDC_allRedLEDs) V(LEDC_redLED) V(LEDC_rgbLED) V(LEDC_setSingleRedLED) V(LEDC_turnOffAllRedLEDs) V(PWRCU_DeInit) V(RETARGET_Configuration)
V(RTC_ClockSourceConfig) V(RTC_Cmd) V(RTC_IntConfig) V(RTC_LSECmd) V(RTC_SetCompare) V(RTC_SetPrescaler) V(RTC_WakeupConfig)
V(TKL_Configuration) V(TKL_LowPowerExit) V(TKL_TimerHandler) V(TM_ClearFlag) V(TM_Cmd) V(TM_IntConfig) V(TM_TimeBaseInit)
V(TouchFunction_FactoryLPanLedPoll) V(TouchFunction_FactoryRPanLedPoll) V(TouchFunction_ResetFactoryLPanHold) V(TouchFunction_ResetFactoryRPanHold)
V(Touch_Key_Main_Function) V(USART_ClearFlag) V(USART_Init) V(USART_TXRXTLConfig) V(USART_TxRxCmd) V(WDT_Restart) V(Key_Scan)
V(clearSevenSegDisplay) V(displayFirmwareVersion) V(displayLast4DigitsOfSerial) V(handleHdisplay) V(handlePaygoLED) V(handleSyncLED)
V(runBlockingAnimation) V(runLoadingAnimationNonBlocking) V(updateLEDs) V(writeATECToSevenSeg) V(writeBatLevel) V(writeBoostLevel)
V(writeLineToSevenSeg) V(writeSevenSegInt) V(writeTimeToSevenSeg) V(i2cSlaveSend2) V(i2c_1_SlaveSend2) V(Buzzer_LongBeep)
