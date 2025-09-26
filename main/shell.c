#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/param.h>
#include <sys/unistd.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "display.h"

static const char *TAG = "shell";

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef WIFI_SSID
#define WIFI_SSID     CONFIG_SHELL_WIFI_SSID
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD CONFIG_SHELL_WIFI_PASSWORD
#endif

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        lcd_console_writeln("WiFi disconnected, retrying...");
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        char ip[16];
        inet_ntop(AF_INET, &event->ip_info.ip, ip, sizeof(ip));
        char buf[64];
        snprintf(buf, sizeof(buf), "WiFi OK: %s", ip);
        lcd_console_writeln(buf);
    }
}

static void wifi_init_sta(void)
{
    lcd_console_writeln("Init NVS");
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wifi_config = { 0 };
    strncpy((char*)wifi_config.sta.ssid, WIFI_SSID, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, WIFI_PASSWORD, sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    lcd_console_writeln("Connecting WiFi...");
}

static void tcp_shell_task(void *pv)
{
    int port = CONFIG_SHELL_TCP_PORT;
    int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listen_fd < 0) {
        lcd_console_writeln("Socket create failed");
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(port),
    };
    if (bind(listen_fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        lcd_console_writeln("Bind failed");
        close(listen_fd);
        vTaskDelete(NULL);
        return;
    }
    listen(listen_fd, 1);

    char msg[96];
    snprintf(msg, sizeof(msg), "Shell server on port %d", port);
    lcd_console_writeln(msg);
    lcd_console_writeln("Commands: CLEAR, POS x y, ECHO text; or send lines");

    while (1) {
        struct sockaddr_in6 src_addr; // Large enough for both IPv4 or IPv6
        socklen_t addr_len = sizeof(src_addr);
        int sock = accept(listen_fd, (struct sockaddr *)&src_addr, &addr_len);
        if (sock < 0) continue;

        lcd_console_writeln("Client connected");
        const char *banner = "ESP32-S3 Shell. Type HELP. Live mode ON.\r\n";
        send(sock, banner, strlen(banner), 0);
        // Low-latency typing
        int one = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        char rx[256];
        bool live_mode = true;
        char cmd[256];
        size_t cmdlen = 0;
        while (1) {
            int n = recv(sock, rx, sizeof(rx), 0);
            if (n <= 0) break;
            for (int i = 0; i < n; ++i) {
                unsigned char ch = (unsigned char)rx[i];
                if (ch == '\r' || ch == '\n') {
                    // Evaluate command buffer if any
                    cmd[cmdlen] = '\0';
                    char *line = cmd;
                    while (*line == ' ' || *line == '\t') line++;
                    if (*line) {
                        if (strcasecmp(line, "CLEAR") == 0 || strcasecmp(line, "CLS") == 0) {
                            lcd_console_clear();
                            const char *ok = "OK\r\n";
                            send(sock, ok, strlen(ok), 0);
                        } else if (strncasecmp(line, "POS ", 4) == 0) {
                            int c, r;
                            if (sscanf(line + 4, "%d %d", &c, &r) == 2) {
                                lcd_console_set_cursor(c, r);
                                const char *ok = "OK\r\n";
                                send(sock, ok, strlen(ok), 0);
                            } else {
                                const char *err = "ERR usage: POS <col> <row>\r\n";
                                send(sock, err, strlen(err), 0);
                            }
                        } else if (strncasecmp(line, "ECHO ", 5) == 0) {
                            lcd_console_writeln(line + 5);
                            send(sock, line + 5, strlen(line + 5), 0);
                            send(sock, "\r\n", 2, 0);
                        } else if (strcasecmp(line, "HOME") == 0) {
                            lcd_console_set_cursor(0, 0);
                            const char *ok = "OK\r\n";
                            send(sock, ok, strlen(ok), 0);
                        } else if (strncasecmp(line, "SCALE ", 6) == 0) {
                            const char *arg = line + 6;
                            float s = strtof(arg, NULL);
                            if (s <= 0) {
                                const char *err = "ERR usage: SCALE 1|1.5|2\r\n";
                                send(sock, err, strlen(err), 0);
                            } else {
                                lcd_console_set_scale(s);
                                const char *ok = "OK\r\n";
                                send(sock, ok, strlen(ok), 0);
                            }
                        } else if (strncasecmp(line, "LIVE ", 5) == 0) {
                            const char *arg = line + 5;
                            while (*arg == ' ' || *arg == '\t') arg++;
                            if (strncasecmp(arg, "ON", 2) == 0) live_mode = true;
                            else if (strncasecmp(arg, "OFF", 3) == 0) live_mode = false;
                            const char *ok = live_mode ? "OK LIVE ON\r\n" : "OK LIVE OFF\r\n";
                            send(sock, ok, strlen(ok), 0);
                    } else if (strncasecmp(line, "ROT ", 4) == 0) {
                        int angle = atoi(line + 4);
                        if (angle == 0) {
                            display_set_mirror(false, false);
                            const char *ok = "OK ROT 0\r\n";
                            send(sock, ok, strlen(ok), 0);
                            display_flush();
                        } else if (angle == 180) {
                            display_set_mirror(true, true);
                            const char *ok = "OK ROT 180\r\n";
                            send(sock, ok, strlen(ok), 0);
                            display_flush();
                        } else {
                            const char *err = "ERR usage: ROT 0|180\r\n";
                            send(sock, err, strlen(err), 0);
                        }
                    } else if (strncasecmp(line, "MIRROR", 6) == 0) {
                            // MIRROR OFF | H | V | HV
                            const char *arg = line + 6;
                            while (*arg == ' ' || *arg == '\t') arg++;
                            bool h=false, v=false;
                            if (strncasecmp(arg, "OFF", 3) == 0 || *arg == '\0') {
                                h = v = false;
                            } else if (arg[0] == 'H' || arg[0] == 'h') {
                                h = true; v = false;
                            } else if (arg[0] == 'V' || arg[0] == 'v') {
                                h = false; v = true;
                            } else if ((arg[0]=='H'||arg[0]=='h') && (arg[1]=='V'||arg[1]=='v')) {
                                h = v = true;
                            } else if (strncasecmp(arg, "HV", 2) == 0 || strncasecmp(arg, "BOTH", 4) == 0) {
                                h = v = true;
                            } else {
                                const char *err = "ERR usage: MIRROR OFF|H|V|HV\r\n";
                                send(sock, err, strlen(err), 0);
                                goto after_cmd;
                            }
                            display_set_mirror(h, v);
                        char resp[32];
                        snprintf(resp, sizeof(resp), "OK MIRROR %s%s\r\n", h?"H":"", v?"V":"");
                        send(sock, resp, strlen(resp), 0);
                        display_flush();
                    } else if (strncasecmp(line, "OFFSET ", 7) == 0) {
                        int x, y;
                        if (sscanf(line + 7, "%d %d", &x, &y) == 2) {
                            display_set_offsets(x, y);
                            const char *ok = "OK\r\n";
                            send(sock, ok, strlen(ok), 0);
                            display_flush();
                        } else {
                            const char *err = "ERR usage: OFFSET <x> <y>\r\n";
                            send(sock, err, strlen(err), 0);
                        }
                    } else if (strcasecmp(line, "INFO") == 0) {
                        int x, y; bool h, v;
                        display_get_offsets(&x, &y);
                        display_get_mirror(&h, &v);
                        char info[96];
                        snprintf(info, sizeof(info), "LCD %dx%d off:(%d,%d) mirror:%c%c scale:%.2f\r\n",
                                 lcd_console_cols(), lcd_console_rows(), x, y, h?'H':'-', v?'V':'-', lcd_console_get_scale());
                        send(sock, info, strlen(info), 0);
                    } else if (strcasecmp(line, "HELP") == 0 || strcmp(line, "?") == 0) {
                        const char *help =
                            "Commands:\r\n"
                            "  CLEAR / CLS       - clear screen\r\n"
                            "  POS c r           - set cursor (col,row)\r\n"
                            "  ECHO <text>       - print line\r\n"
                            "  HOME              - move cursor to (0,0)\r\n"
                            "  SCALE 1|1.5|2     - set font scale\r\n"
                            "  LIVE ON|OFF       - live per-keystroke display\r\n"
                                "  MIRROR OFF|H|V|HV - mirror text horizontally/vertically\r\n"
                                "  ROT 0|180         - rotate orientation\r\n"
                            "  OFFSET x y        - set column/row start offsets\r\n"
                            "  INFO              - show current settings\r\n"
                            "Type text to display it live.\r\n";
                        send(sock, help, strlen(help), 0);
                        } else {
                            // In live mode, characters already shown; in non-live, print on Enter
                            if (!live_mode) {
                                lcd_console_writeln(line);
                            } else {
                                lcd_console_putc('\n');
                            }
                        }
                    }
after_cmd:
                    cmdlen = 0;
                } else if (ch == 0x08 || ch == 0x7F) {
                    if (cmdlen > 0) cmdlen--;
                    if (live_mode) { lcd_console_backspace(); }
                } else if (ch >= 0x20 && ch < 0x7F) {
                    if (cmdlen < sizeof(cmd) - 1) cmd[cmdlen++] = (char)ch;
                    if (live_mode) { lcd_console_putc((char)ch); }
                } else {
                    // ignore other control chars
                }
            }
        }
        lcd_console_writeln("Client disconnected");
        close(sock);
    }
}

void start_shell_server(void)
{
    wifi_init_sta();
    xTaskCreatePinnedToCore(tcp_shell_task, "tcp_shell", 4096, NULL, 5, NULL, tskNO_AFFINITY);
}
