#ifndef APP_CMD_CONFIG_H
#define APP_CMD_CONFIG_H
int cmd_config(int argc, char **argv);
int cmd_eeprom(int argc, char **argv);
void config_boot(void);   /* EEPROM driver init + load settings; logs the result */
#endif
