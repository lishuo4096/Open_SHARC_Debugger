/* One-purpose recovery APP: relinquish USBHS and leave both cores in RAM.
 * It does not erase Flash or change option bytes. Enter via the existing IAP.
 */
#include "debug.h"
int main(void)
{
    SystemAndCoreClockUpdate();
#if defined(Core_V3F)
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO, ENABLE);
    USBHSD->INT_EN=0;
    USBHSD->CONTROL=0;
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, DISABLE);
    NVIC_WakeUp_V5F(0x00020000u);
#endif
    for(;;) __WFI();
}
