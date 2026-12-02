#ifndef WS2812_LED_H
#define WS2812_LED_H

#include <stdint.h>

void ws2812_init(void);
void ws2812_poll(void);
void ws2812_notify_activity(void);
void ws2812_notify_error(void);
void ws2812_set_scan_busy(int busy);
void ws2812_set_mode(uint8_t mode);
void ws2812_set_burn(uint8_t active);

#endif /* WS2812_LED_H */
