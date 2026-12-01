#ifndef SHARC_BOOT_CONTROLS_H
#define SHARC_BOOT_CONTROLS_H
/* Enabled only for the new WEU6 development board, never the old analyzer. */
#ifndef ICE_DEVKIT_KEYS
#define ICE_DEVKIT_KEYS 0
#endif
void boot_controls_init(void);
int boot_controls_loader_forced(void);
void boot_controls_handoff(void);
#endif
