#include "app.h"

#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "cmd_config.h"
#include "cmd_meter.h"
#include "cmd_modbus.h"
#include "cmd_modem.h"
#include "cmd_sms.h"
#include "cmd_mqtt.h"
#include "cmd_sim.h"
#include "cmd_ivrs.h"
#include "ivrs_hal.h"
#include "cmd_esp.h"
#include "cmd_lora.h"
#include "esp_hal.h"
#include "lora_hal.h"
#include "simprof_hal.h"
#include "cmd_motor.h"
#include "config.h"
#include "cli.h"
#include "leds.h"
#include "log.h"
#include "meter_hal.h"
#include "modbus_hal.h"
#include "modem_hal.h"
#include "sms_hal.h"
#include "mqtt_hal.h"
#include "motor_hal.h"
#include "sched.h"
#include "sys.h"
#include "uart_io.h"

/* ---------------- console ---------------- */

static void console_out(const char *s, size_t len)
{
    uint32_t start = HAL_GetTick();
    while (len > 0) {
        size_t room = uio_tx_free(UIO_DEBUG);
        if (room > 0) {
            size_t n = len < room ? len : room;
            (void)uio_write(UIO_DEBUG, s, n);
            s += n;
            len -= n;
        } else if (HAL_GetTick() - start > 500u) {
            (void)uio_write(UIO_DEBUG, s, len);   /* gives up: counted as dropped */
            return;
        } else {
            __WFI();                              /* the TX interrupt frees space */
        }
    }
}

static void console_task(void)
{
    uint8_t c;
    unsigned budget = 64;  /* bound the work per loop pass */
    while (budget-- > 0u && uio_getc(UIO_DEBUG, &c)) {
        cli_feed((char)c);
    }
}

/* ---------------- commands ---------------- */

static int cmd_help(int argc, char **argv)
{
    (void)argc; (void)argv;
    cli_printf("%s %s commands:\r\n", APP_NAME, APP_VERSION);
    cli_print_help();
    return 0;
}

static int cmd_version(int argc, char **argv)
{
    (void)argc; (void)argv;
    cli_printf("%s %s (built %s %s, HAL 0x%08lX)\r\n", APP_NAME, APP_VERSION, __DATE__, __TIME__,
               (unsigned long)HAL_GetHalVersion());
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc; (void)argv;
    char rtc[24];
    uint32_t t = HAL_GetTick();
    cli_printf("version   %s %s\r\n", APP_NAME, APP_VERSION);
    cli_printf("sysclk    %lu Hz\r\n", (unsigned long)HAL_RCC_GetSysClockFreq());
    cli_printf("uptime    %lu.%03lu s\r\n", (unsigned long)(t / 1000u), (unsigned long)(t % 1000u));
    cli_printf("reset     %s\r\n", sys_reset_cause());
    cli_printf("rtc       %s\r\n", sys_rtc_get(rtc, sizeof rtc) ? rtc : "error");
    cli_printf("config    %s, seq %lu%s\r\n", cfg_source_str(cfg_info()->source),
               (unsigned long)cfg_info()->seq, cfg_info()->dirty ? ", unsaved changes" : "");
    cli_printf("loop max  %lu us\r\n", (unsigned long)sched_max_loop_us());
    cli_printf("log drop  %lu lines\r\n", (unsigned long)log_dropped());
    for (int p = 0; p < (int)UIO_COUNT; p++) {
        uio_stats_t s;
        uio_get_stats((uio_port_t)p, &s);
        cli_printf("uart %-5s rx %lu tx %lu drop %lu/%lu err %lu\r\n", uio_name((uio_port_t)p),
                   (unsigned long)s.rx_bytes, (unsigned long)s.tx_bytes, (unsigned long)s.rx_dropped,
                   (unsigned long)s.tx_dropped, (unsigned long)s.errors);
    }
    cli_printf("leds      pwr=%s net=%s fault=%s\r\n", leds_pattern_name(leds_get(LED_ID_PWR)),
               leds_pattern_name(leds_get(LED_ID_NET)), leds_pattern_name(leds_get(LED_ID_FAULT)));
    return 0;
}

static int cmd_tasks(int argc, char **argv)
{
    (void)argc; (void)argv;
    unsigned n;
    const sched_task_t *t = sched_tasks(&n);
    cli_printf("%-10s %8s %10s %8s\r\n", "task", "period", "runs", "max us");
    for (unsigned i = 0; i < n; i++) {
        cli_printf("%-10s %6lums %10lu %8lu\r\n", t[i].name, (unsigned long)t[i].period_ms,
                   (unsigned long)t[i].runs, (unsigned long)t[i].max_us);
    }
    return 0;
}

static int cmd_rtc(int argc, char **argv)
{
    char buf[24];
    if (argc == 1) {
        cli_printf("%s\r\n", sys_rtc_get(buf, sizeof buf) ? buf : "error");
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "set") == 0) {
        if (!sys_rtc_set(argv[2], argv[3])) {
            cli_printf("error: invalid date/time\r\n");
            return -1;
        }
        LOGI("rtc", "set to %s %s", argv[2], argv[3]);
        cli_printf("ok\r\n");
        return 0;
    }
    return -1;
}

static int cmd_led(int argc, char **argv)
{
    if (argc != 3) {
        return -1;
    }
    int id = leds_parse_id(argv[1]);
    int p = leds_parse_pattern(argv[2]);
    if (id < 0 || p < 0) {
        return -1;
    }
    leds_set((led_id_t)id, (led_pattern_t)p);
    cli_printf("ok\r\n");
    return 0;
}

static int cmd_log(int argc, char **argv)
{
    static const char *const names[] = { "err", "wrn", "inf", "dbg" };
    if (argc == 2) {
        for (int i = 0; i < 4; i++) {
            if (strcmp(argv[1], names[i]) == 0) {
                log_set_level((log_level_t)i);
                cli_printf("ok\r\n");
                return 0;
            }
        }
        return -1;
    }
    cli_printf("log level %s\r\n", names[log_get_level()]);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    LOGW("sys", "software reset requested");
    uint32_t t = HAL_GetTick();
    while (uio_tx_pending(UIO_DEBUG) != 0u && HAL_GetTick() - t < 200u) {
    }
    NVIC_SystemReset();
    return 0;
}

static int cmd_wdtest(int argc, char **argv)
{
    (void)argc; (void)argv;
    LOGW("sys", "watchdog test: refresh stopped, IWDG reset expected in about 8 s");
    sys_wdg_stop_test();
    return 0;
}

static const cli_cmd_t commands[] = {
    { "help",    "",                                    "list commands",                 cmd_help },
    { "version", "",                                    "firmware version",              cmd_version },
    { "status",  "",                                    "system status",                 cmd_status },
    { "tasks",   "",                                    "scheduler statistics",          cmd_tasks },
    { "rtc",     "[set YYYY-MM-DD HH:MM:SS]",           "show or set the RTC",           cmd_rtc },
    { "led",     "<pwr|net|fault> <off|on|slow|fast|blip>", "set an LED pattern",        cmd_led },
    { "log",     "[err|wrn|inf|dbg]",                   "show or set the log level",     cmd_log },
    { "reboot",  "",                                    "software reset",                cmd_reboot },
    { "wdtest",  "",                                    "stop the watchdog refresh (test)", cmd_wdtest },
    { "config",  "[show|keys|get K|set K [V]|save|reload|defaults]", "settings (EEPROM)", cmd_config },
    { "eeprom",  "dump ADDR [LEN]|stats|wptest",          "EEPROM tools",                  cmd_eeprom },
    { "meter",   "[cycle]",                             "voltages, currents, analog inputs", cmd_meter },
    { "cal",     "[CH 1|2|gain VALUE | CH reset]",      "calibrate a channel (two-point)", cmd_cal },
    { "lora",    "[nodes|poll|send N TEXT]",           "LoRa radio and nodes",          cmd_lora },
    { "esp",     "[start|stop]",                       "ESP32 Bluetooth LE commissioning", cmd_esp },
    { "ivrs",    "",                                  "voice menu: state, calls, keys",   cmd_ivrs },
    { "sim",     "",                                  "SIM profile: IoT or normal, what it changes", cmd_sim },
    { "mqtt",    "[telemetry]",                        "MQTT status / send telemetry now", cmd_mqtt },
    { "sms",     "[send NUMBER TEXT]",                 "SMS status / send a text", cmd_sms },
    { "modem",   "[start|stop|at AT...]",              "EC200U modem status / control", cmd_modem },
    { "modbus",  "[FC STATION START QTY|VALUE|BITS]",     "Modbus RTU status / master request", cmd_modbus },
    { "motor",   "[start|stop|reset|log [N|clear]]",    "pump motor status and control",  cmd_motor },
};

/* ---------------- tasks ---------------- */

static sched_task_t tasks[] = {
    { .name = "console", .period_ms = 0,   .fn = console_task },
    { .name = "leds",    .period_ms = 50,  .fn = leds_task },
    { .name = "wdg",     .period_ms = 100, .fn = sys_wdg_task },
    { .name = "meter",   .period_ms = 1000, .fn = meter_hal_task },
    { .name = "motor",   .period_ms = 10,  .fn = motor_hal_task },
    { .name = "modbus",  .period_ms = 0,   .fn = modbus_hal_task },
    { .name = "modem",   .period_ms = 0,   .fn = modem_hal_task },
    { .name = "simprof", .period_ms = 500, .fn = simprof_hal_task },
    { .name = "lora",    .period_ms = 0,   .fn = lora_hal_task },
    { .name = "esp",     .period_ms = 0,   .fn = esp_hal_task },
    { .name = "ivrs",    .period_ms = 0,   .fn = ivrs_hal_task },
    { .name = "sms",     .period_ms = 0,   .fn = sms_hal_task },
    { .name = "mqtt",    .period_ms = 0,   .fn = mqtt_hal_task },
};

/* ---------------- entry points ---------------- */

void app_early(void)
{
    sys_capture_reset_cause();
}

void app_init(void)
{
    uio_init();
    leds_init();
    cli_init(commands, sizeof commands / sizeof commands[0], console_out, "> ");
    sched_init(tasks, sizeof tasks / sizeof tasks[0]);
    LOGI("sys", "%s %s boot, reset cause: %s, sysclk %lu Hz", APP_NAME, APP_VERSION,
         sys_reset_cause(), (unsigned long)HAL_RCC_GetSysClockFreq());
    config_boot();
    (void)meter_hal_start();
    motor_hal_init();
    modbus_hal_init();
    modem_hal_init();
    sms_hal_init();
    ivrs_hal_init();
    mqtt_hal_init();
    lora_hal_init();
    esp_hal_init();
    cli_printf("type 'help' for commands\r\n> ");
}

void app_poll(void)
{
    sched_run();

    __WFI();
}
