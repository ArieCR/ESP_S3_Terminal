#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "display.h"
#include "shell.h"

void app_main(void)
{
    display_init();
    lcd_console_writeln("ESP32-S3 Display Online");
    lcd_console_writeln("Starting WiFi + Shell...");
    start_shell_server();
}
