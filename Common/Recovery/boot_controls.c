#include "boot_controls.h"
#include "ch32h417_conf.h"
#include "debug.h"
#if ICE_DEVKIT_KEYS && defined(Core_V3F)
/* PF14 = QFN68 pin 65 (BOOT_N); PF2 = pin 41 (SOFT_RESET_N).
 * Both are VIO18 pads: buttons connect only to GND, never to 3V3.
 * This is a software reset input, not an asynchronous hardware NRST. */
static int loader_forced;
void EXTI7_0_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void EXTI7_0_IRQHandler(void)
{
    if(EXTI_GetITStatus(EXTI_Line2) != RESET) {
        EXTI_ClearITPendingBit(EXTI_Line2);
        if(GPIO_ReadInputDataBit(GPIOF, GPIO_Pin_2) == Bit_RESET)
            NVIC_SystemReset();
    }
}
void boot_controls_init(void)
{
    GPIO_InitTypeDef g = {0};
    EXTI_InitTypeDef e = {0};
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOF | RCC_HB2Periph_AFIO, ENABLE);
    g.GPIO_Pin = GPIO_Pin_14 | GPIO_Pin_2;
    g.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(GPIOF, &g);
    Delay_Ms(10);
    loader_forced = GPIO_ReadInputDataBit(GPIOF, GPIO_Pin_14) == Bit_RESET;
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOF, GPIO_PinSource2);
    e.EXTI_Line = EXTI_Line2; e.EXTI_Mode = EXTI_Mode_Interrupt;
    e.EXTI_Trigger = EXTI_Trigger_Falling; e.EXTI_LineCmd = ENABLE;
    EXTI_ClearITPendingBit(EXTI_Line2); EXTI_Init(&e);
    NVIC_SetAllocateIRQ(EXTI7_0_IRQn, Core_ID_V3F);
    NVIC_EnableIRQ(EXTI7_0_IRQn);
    /* Held through startup: wait for release, avoiding a reset loop. */
    while(GPIO_ReadInputDataBit(GPIOF, GPIO_Pin_2) == Bit_RESET) {}
}
int boot_controls_loader_forced(void)
{
    if(GPIO_ReadInputDataBit(GPIOF, GPIO_Pin_14) == Bit_RESET) loader_forced = 1;
    return loader_forced;
}
void boot_controls_handoff(void)
{
    NVIC_DisableIRQ(EXTI7_0_IRQn);
    EXTI_ClearITPendingBit(EXTI_Line2);
}
#else
void boot_controls_init(void) {}
int boot_controls_loader_forced(void) { return 0; }
void boot_controls_handoff(void) {}
#endif
