#include "descriptors.h"
#ifndef ICE_IAP
#include "mode_cfg.h"
#endif
#include <stddef.h>
#ifdef ICE_IAP
/* Experimental local-development identity; obtain an assigned PID for release. */
#define VID_L 0x09
#define VID_H 0x12
#define PID_L 0x17
#define PID_H 0xD4
#else
#define VID_L 0x4B
#define VID_H 0x06
#define PID_L 0x83
#define PID_H 0x02
#endif
const uint8_t device_descriptor[18]={18,1,0,2,0xEF,2,1,64,VID_L,VID_H,PID_L,PID_H,1,2,1,2,0,1};
const uint8_t qualifier_descriptor[10]={10,6,0,2,0xEF,2,1,64,1,0};
/* One vendor-defined 64-byte input and output report, no report IDs. */
const uint8_t hid_report_descriptor[27]={
    0x06,0x00,0xFF,0x09,0x01,0xA1,0x01,0x15,0x00,0x26,0xFF,0x00,
    0x75,0x08,0x95,0x40,0x09,0x01,0x81,0x02,0x95,0x40,0x09,0x01,0x91,0x02,0xC0
};
uint8_t configuration_descriptor[CFG_LENGTH]={
    9,2,CFG_LENGTH,0,
#ifdef ICE_IAP
    3,
#else
    4,
#endif
    1,0,0x80,50,
#ifndef ICE_IAP
    9,4,0,0,4,0xFF,0,0,0,
    7,5,0x81,2,0,2,0, 7,5,0x02,2,0,2,0,
    7,5,0x85,2,0,2,0, 7,5,0x06,2,0,2,0,
#endif
    9,4,HID_IF,0,2,3,0,0,0,
    9,0x21,0x11,1,0,1,0x22,27,0,
    7,5,0x83,3,64,0,4, 7,5,0x03,3,64,0,4,
    8,0x0B,CDC_IF,2,2,2,1,0,
    9,4,CDC_IF,0,1,2,2,1,0,
    5,0x24,0,0x10,1,
    5,0x24,1,0,CDC_IF+1,
    4,0x24,2,2,
    5,0x24,6,CDC_IF,CDC_IF+1,
    7,5,0x87,3,16,0,8,
    9,4,CDC_IF+1,0,2,0x0A,0,0,0,
    7,5,0x84,2,0,2,0, 7,5,0x04,2,0,2,0
};
static const uint8_t lang[]={4,3,9,4};
static const uint8_t manufacturer[]={22,3,'O',0,'p',0,'e',0,'n',0,' ',0,'S',0,'H',0,'A',0,'R',0,'C',0};
#ifdef ICE_IAP
static const uint8_t product[]={20,3,'S',0,'H',0,'A',0,'R',0,'C',0,' ',0,'I',0,'A',0,'P',0};
#else
static const uint8_t product[]={20,3,'S',0,'H',0,'A',0,'R',0,'C',0,' ',0,'A',0,'P',0,'P',0};

/* Analog Devices USBi (programmed): VID 0x0456 / PID 0x7031, bcdDevice 0x0201
 * Single vendor-specific interface with 0 endpoints — exact match for CyUSB.sys. */
static const uint8_t usbi_device_descriptor[18]={
    18,1, 0x00,0x02, 0x00,0x00,0x00, 64,
    0x56,0x04, 0x31,0x70, 0x01,0x02, 1,2,3, 1
};
static const uint8_t usbi_qualifier_descriptor[10]={
    10,6, 0x00,0x02, 0x00,0x00,0x00, 64, 1,0
};
static uint8_t usbi_config_descriptor[18]={
    9,2, 18,0, 1, 1, 0, 0x80, 50,
    9,4, 0, 0, 0, 0xFF, 0, 0, 0
};
static const uint8_t usbi_mfg[]={
    30,3,'A',0,'n',0,'a',0,'l',0,'o',0,'g',0,' ',0,'D',0,'e',0,'v',0,'i',0,'c',0,'e',0,'s',0
};
static const uint8_t usbi_prod[]={10,3,'U',0,'S',0,'B',0,'i',0};
static const uint8_t usbi_ser[] ={10,3,'0',0,'0',0,'0',0,'1',0};
#endif

const uint8_t *descriptor_lookup(uint8_t type,uint8_t index,uint16_t interface,uint16_t *length)
{
    *length=0;
#ifndef ICE_IAP
    if(app_active_mode()==APP_MODE_USBI) {
        switch(type) {
        case 1: if(index) break; *length=sizeof(usbi_device_descriptor); return usbi_device_descriptor;
        case 2: case 7: if(index) break; usbi_config_descriptor[1]=type; *length=sizeof(usbi_config_descriptor); return usbi_config_descriptor;
        case 6: *length=sizeof(usbi_qualifier_descriptor); return usbi_qualifier_descriptor;
        case 3:
            if(index==0) { *length=sizeof(lang); return lang; }
            if(index==1) { *length=sizeof(usbi_mfg); return usbi_mfg; }
            if(index==2) { *length=sizeof(usbi_prod); return usbi_prod; }
            if(index==3) { *length=sizeof(usbi_ser); return usbi_ser; }
            break;
        }
        return NULL;
    }
#endif
    switch(type) {
    case 1: if(index) break; *length=sizeof(device_descriptor); return device_descriptor;
    case 2: case 7: if(index) break; configuration_descriptor[1]=type; *length=CFG_LENGTH; return configuration_descriptor;
    case 6: *length=10; return qualifier_descriptor;
    case 3:
        if(index==0) { *length=sizeof(lang); return lang; }
        if(index==1) { *length=sizeof(manufacturer); return manufacturer; }
        if(index==2) { *length=sizeof(product); return product; }
        break;
    case 0x21:
        if(interface!=HID_IF) break;
        for(unsigned i=9;i<CFG_LENGTH;i+=configuration_descriptor[i]) {
            if(configuration_descriptor[i+1]==0x21) { *length=9; return configuration_descriptor+i; }
        }
        break;
    case 0x22: if(interface==HID_IF) { *length=27; return hid_report_descriptor; } break;
    }
    return NULL;
}
void descriptor_speed(int high_speed,uint8_t type)
{
#ifndef ICE_IAP
    if(app_active_mode()==APP_MODE_USBI) {
        usbi_config_descriptor[1]=type;
        return;
    }
#endif
    configuration_descriptor[1]=type;
    for(unsigned i=9;i<CFG_LENGTH;i+=configuration_descriptor[i]) {
        if(configuration_descriptor[i+1]==5 && configuration_descriptor[i+3]==2) {
            configuration_descriptor[i+4]=high_speed?0:64;
            configuration_descriptor[i+5]=high_speed?2:0;
        }
    }
}
