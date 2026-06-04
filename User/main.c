#include "HAL_I2C.h"
#include "BQ.h"
#include "IWDG.h"
#include "GPIO.h"
#include "Timer.h"
#include "FlashTimer.h"
#include "BAT_FSM.h"
#include "HV_FSM.h"
#include "USART.h"
#include "config.h"
#include "TableFlash.h"

// --- CRC-16 Modbus (§á§â§à§Ô§â§Ñ§Þ§Þ§ß§í§Û §â§Ñ§ã§é§×§ä) ---
uint16_t Calculate_CRC16(uint8_t *buffer, uint16_t length)
{
    uint16_t crc = 0xFFFF;
    for (uint16_t i = 0; i < length; i++) {
        crc ^= buffer[i];
        for (uint8_t j = 0; j < 8; j++) {
            if (crc & 0x0001) {
                crc = (crc >> 1) ^ 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

// ¡û 1) §ã§ß§Ñ§é§Ñ§Ý§Ñ §æ§å§ß§Ü§è§Ú§ñ §Ù§Ñ§Õ§Ö§â§Ø§Ü§Ú
static void Delay_Us_safe(uint32_t us)
{
    volatile uint32_t n = us * 8;
    while (n--) {
        __asm volatile ("nop");
    }
}

// ¡û 2) §á§à§ä§à§Þ §æ§å§ß§Ü§è§Ú§ñ §à§ä§á§â§Ñ§Ó§Ü§Ú (§à§ß§Ñ §Ó§í§Ù§í§Ó§Ñ§Ö§ä Delay_Us_safe)

// §ê§Ý§×§ä §Ü§à§Õ §ã§à§Ò§í§ä§Ú§ñ value §Ó §â§Ö§Ô§Ú§ã§ä§â 0; §Ó§à§Ù§Ó§â§Ñ§ë§Ñ§Ö§ä 1 §Ö§ã§Ý§Ú §â§à§å§ä§Ö§â §á§à§Õ§ä§Ó§Ö§â§Õ§Ú§Ý (§ï§ç§à+CRC), §Ú§ß§Ñ§é§Ö 0
uint8_t Modbus_Send_Event(uint16_t value)
{
    uint8_t msg[8];
    uint8_t rx_buf[8];
    uint8_t rx_cnt = 0;
    uint32_t guard;
    uint32_t timeout;

    msg[0] = 0xA1;
    msg[1] = 0x06;
    msg[2] = 0x00;
    msg[3] = 0x00;
    msg[4] = (uint8_t)(value >> 8);     // §ã§ä§Ñ§â§ê§Ú§Û §Ò§Ñ§Û§ä §Ù§ß§Ñ§é§Ö§ß§Ú§ñ
    msg[5] = (uint8_t)(value & 0xFF);   // §Þ§Ý§Ñ§Õ§ê§Ú§Û §Ò§Ñ§Û§ä §Ù§ß§Ñ§é§Ö§ß§Ú§ñ
    uint16_t crc = Calculate_CRC16(msg, 6);
    msg[6] = (uint8_t)(crc & 0xFF);
    msg[7] = (uint8_t)(crc >> 8);

    // --- §±§¦§²§¦§¥§¡§¹§¡ ---
    GPIO_WriteBit(GPIOD, GPIO_Pin_4, Bit_SET);
    Delay_Us_safe(20);
    for (uint8_t i = 0; i < 8; i++) {
        USART_SendData(USART1, msg[i]);
        guard = 100000;
        while (USART_GetFlagStatus(USART1, USART_FLAG_TXE) == RESET && guard--) ;
    }
    guard = 100000;
    while (USART_GetFlagStatus(USART1, USART_FLAG_TC) == RESET && guard--) ;
    Delay_Us_safe(200);
    GPIO_WriteBit(GPIOD, GPIO_Pin_4, Bit_RESET);
    Delay_Us_safe(100);

    // --- §à§é§Ú§ã§ä§Ü§Ñ §á§â§Ú§×§Þ§ß§Ú§Ü§Ñ ---
    (void)USART1->STATR;
    (void)USART1->DATAR;

    // --- §±§²§ª§§§® §ï§ç§Ñ ---
    timeout = 300000;
    while (rx_cnt < 8 && timeout--) {
        if (USART_GetFlagStatus(USART1, USART_FLAG_RXNE) != RESET) {
            rx_buf[rx_cnt++] = (uint8_t)USART_ReceiveData(USART1);
        }
        Delay_Us_safe(1);
    }

    // --- §±§²§°§£§¦§²§¬§¡: §ï§ç§à §ä§à§Ô§à §Ø§Ö §Ü§Ñ§Õ§â§Ñ ---
    if (rx_cnt == 8) {
        uint16_t rx_crc = Calculate_CRC16(rx_buf, 6);
        if (rx_buf[0] == 0xA1 && rx_buf[1] == 0x06 &&
            rx_buf[5] == msg[5] &&                       // §ä§à§ä §Ø§Ö §Ü§à§Õ §Ó§Ö§â§ß§å§Ý§ã§ñ
            rx_buf[6] == (uint8_t)(rx_crc & 0xFF) &&
            rx_buf[7] == (uint8_t)(rx_crc >> 8)) {
#ifdef DEBUG_ON
            printf("Modbus ACK for code %d\r\n", value);
#endif
            return 1;
        }
    }
    return 0;
}
int main(void)
{
    // ... §Ó§Ñ§ê§Ú §á§Ö§â§Ö§Þ§Ö§ß§ß§í§Ö §Ò§Ö§Ù §Ú§Ù§Þ§Ö§ß§Ö§ß§Ú§Û ...
    int FlashStateHV = 2;
    int FlashStateBAT = 2;
    int currentCode = 0;
    int stepCode = 0;
    uint8_t power_event_acked = 1;   // 0 = §ä§Ö§Ü§å§ë§Ö§Ö §ã§à§Ò§í§ä§Ú§Ö §á§Ú§ä§Ñ§ß§Ú§ñ §Ö§ë§× §ß§Ö §á§à§Õ§ä§Ó§Ö§â§Ø§Õ§Ö§ß§à §â§à§å§ä§Ö§â§à§Þ
    uint8_t last_power_state  = 1;   // 1 = §á§Ú§ä§Ñ§ß§Ú§Ö §Ö§ã§ä§î (§ß§à§â§Þ§Ñ), 0 = §á§â§à§á§Ñ§Ý§à; §ã§ä§Ñ§â§ä§å§Ö§Þ §ã "§ß§à§â§Þ§Ñ"
    
    // §±§Ö§â§Ö§Þ§Ö§ß§ß§Ñ§ñ §Õ§Ý§ñ §Ù§Ñ§Õ§Ö§â§Ø§Ü§Ú §Ó§Ü§Ý§ð§é§Ö§ß§Ú§ñ §Ù§Ñ§ë§Ú§ä§í
    uint32_t startup_protection_delay = 0;

    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);
    SystemCoreClockUpdate();
    SDI_Printf_Enable();
    Systick_Init();
    Timer_init();
    FlashTimer_init();
    
    // 1. §ª§ß§Ú§è§Ú§Ñ§Ý§Ú§Ù§Ú§â§å§Ö§Þ GPIO (§Ó§ß§å§ä§â§Ú §Õ§à§Ý§Ø§Ö§ß §Ò§í§ä§î BAT_ON §ß§Ñ PC0)
    GPIO_periph_init(); 
    
    // §±§â§Ú§ß§å§Õ§Ú§ä§Ö§Ý§î§ß§à §á§à§Õ§ä§Ó§Ö§â§Ø§Õ§Ñ§Ö§Þ §Ó§Ü§Ý§ð§é§Ö§ß§Ú§Ö §Ò§Ñ§ä§Ñ§â§Ö§Ú §á§Ö§â§Ö§Õ §ã§ä§Ñ§â§ä§à§Þ BQ
    GPIO_WriteBit(GPIOC, GPIO_Pin_0, Bit_SET); 

    USARTx_CFG();
#ifdef DEBUG_ON
    USARTx_CFG();
    printf("System Start...\r\n");
    printf("SystemClk:%d\r\n",SystemCoreClock);
    printf("ChipID:%08x\r\n", DBGMCU_GetCHIPID());
#endif

    // 2. §ª§ß§Ú§è§Ú§Ñ§Ý§Ú§Ù§Ú§â§å§Ö§Þ BQ (§ä§Ö§á§Ö§â§î, §Ü§à§Ô§Õ§Ñ §á§Ú§ä§Ñ§ß§Ú§Ö §ã§ä§Ñ§Ò§Ú§Ý§Ú§Ù§Ú§â§à§Ó§Ñ§Ý§à§ã§î)
    BQ_Init();
    
    IWDG_Feed_Init(IWDG_Prescaler_128, 4000);

    while(1)
    {
        if(Timer_tick())
        {
#ifdef DEBUG_ON
           //BQ_printAll();
#endif
            // 3. §­§°§¤§ª§¬§¡ §©§¡§»§ª§´§½: 
            // §±§Ö§â§Ó§í§Ö 5 §ä§Ú§Ü§à§Ó (§à§Ü§à§Ý§à 5 §ã§Ö§Ü) §ä§à§Ý§î§Ü§à §Õ§Ö§â§Ø§Ú§Þ §Ò§Ñ§ä§Ñ§â§Ö§ð §Ó§Ü§Ý§ð§é§Ö§ß§ß§à§Û,
            // §é§ä§à§Ò§í BQ §å§ã§á§Ö§Ý§Ñ §à§Ò§ß§à§Ó§Ú§ä§î §¡§¸§± §Ú §ß§Ö §Ò§í§Ý§à §Ý§à§Ø§ß§à§Ô§à §ã§â§Ñ§Ò§Ñ§ä§í§Ó§Ñ§ß§Ú§ñ.
            if (startup_protection_delay < 5) {
                startup_protection_delay++;
                GPIO_WriteBit(GPIOC, GPIO_Pin_0, Bit_SET); // §¥§Ö§â§Ø§Ú§Þ PC0 §Ó 1
            } else {
                BAT_FSM_tick(); // §¡§Ü§ä§Ú§Ó§Ú§â§å§Ö§Þ §Þ§à§ß§Ú§ä§à§â§Ú§ß§Ô §â§Ñ§Ù§â§ñ§Õ§Ñ
            }

            HV_FSM_tick();
            // --- §³§°§¢§½§´§ª§Á §±§° §£§¯§¦§º§¯§¦§®§µ §±§ª§´§¡§¯§ª§À ---
            BQ_ReceiveData(ADCVBUS_PSYS);                    // ¡û §à§Ò§ß§à§Ó§Ý§ñ§Ö§Þ §Õ§Ñ§ß§ß§í§Ö §ã BQ §á§Ö§â§Ö§Õ §é§ä§Ö§ß§Ú§Ö§Þ
            uint16_t raw_vbus = REG_getVal(ADCVBUS_PSYS);
            uint32_t vbus_mv  = (uint32_t)((raw_vbus / 4) * 1.2673);
            uint8_t  power_now = (vbus_mv < 4000) ? 0 : 1;
#ifdef DEBUG_ON
            printf("VBUS raw=%04X mv=%u power_now=%d\r\n", raw_vbus, vbus_mv, power_now);
#endif

            if (power_now != last_power_state) {
                // §ã§à§ã§ä§à§ñ§ß§Ú§Ö §ã§Þ§Ö§ß§Ú§Ý§à§ã§î -> §ß§à§Ó§à§Ö §ã§à§Ò§í§ä§Ú§Ö, §ä§â§Ö§Ò§å§Ö§Þ §á§à§Õ§ä§Ó§Ö§â§Ø§Õ§Ö§ß§Ú§ñ §Ù§Ñ§ß§à§Ó§à
                power_event_acked = 0;
                last_power_state = power_now;
            }

if (!power_event_acked) {
                uint16_t code = (power_now == 0) ? 1 : 2;
#ifdef DEBUG_ON
                printf("Sending event code %d (power_now=%d)\r\n", code, power_now);
#endif
                if (Modbus_Send_Event(code) == 1) {
                    power_event_acked = 1;
                }
            }
#ifdef DEBUG_ON
            else {
                printf("Power OK, idle (acked)\r\n");
            }
#endif

#ifdef DEBUG_ON
            printf("\r\n");
#endif
            IWDG_Feed();
            FlashStateHV = HV_FLASH_state();
            FlashStateBAT = BAT_FLASH_state();
            currentCode = 0;
        }

            if(TIM_GetFlagStatus(TIM1, TIM_FLAG_Update) != RESET)
                {
                    TIM_ClearITPendingBit(TIM1, TIM_IT_Update);
                    switch(FlashStateBAT){
                    case(0):
                            if(!FlashStateHV)
                                stepCode = 0;
                            else {
                                stepCode = 1;
                            }
                    break;
                    case(1):
                            if(!FlashStateHV)
                                stepCode = 2;
                            else {
                                stepCode = 3;
                             }
                    break;
                    case(2):
                            if(!FlashStateHV)
                                stepCode = 4;
                            else {
                                 stepCode = 5;
                            }
                    break;
                    }


                    if (blinkCodes[stepCode][currentCode])
                    {
                        GPIO_LED_ON();
                    }
                    else
                    {
                        GPIO_LED_OFF();
                    }
                    currentCode +=1;
                    if (currentCode >= 10) currentCode = 0;
                }


    }

}

