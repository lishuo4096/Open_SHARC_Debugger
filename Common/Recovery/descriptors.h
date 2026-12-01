#ifndef COMPOSITE_DESCRIPTORS_H
#define COMPOSITE_DESCRIPTORS_H
#include <stdint.h>
#ifdef ICE_IAP
#define HID_IF 0
#define CDC_IF 1
#define CFG_LENGTH 107
#else
#define HID_IF 1
#define CDC_IF 2
#define CFG_LENGTH 144
#endif
extern const uint8_t device_descriptor[18],qualifier_descriptor[10],hid_report_descriptor[27];
extern uint8_t configuration_descriptor[CFG_LENGTH];
const uint8_t *descriptor_lookup(uint8_t type,uint8_t index,uint16_t interface,uint16_t *length);
void descriptor_speed(int high_speed,uint8_t type);
#endif
