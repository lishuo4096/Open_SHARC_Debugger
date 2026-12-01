#include <stdint.h>
typedef enum { FLASH_COMPLETE=4,FLASH_ERROR_PG=2 } FLASH_Status;
#define FLASH_CFGR0_BASE 0x0807FFF0u
void FLASH_Unlock(void);
void FLASH_Lock(void);
FLASH_Status FLASH_ErasePage(uint32_t a);
FLASH_Status FLASH_ProgramWord(uint32_t a,uint32_t v);
typedef struct { uint32_t CTLR; } Tick;
extern Tick tick0,tick1;
#define SysTick0 (&tick0)
#define SysTick1 (&tick1)
#define Software_IRQn 14
void NVIC_SystemReset(void);
void NVIC_EnableIRQ(int n);
void NVIC_SetPendingIRQ(int n);
