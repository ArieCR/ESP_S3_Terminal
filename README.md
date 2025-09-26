# s3_min — ESP32-s3 LCD 1.47" + PC vitals over Wi‑Fi

LCD pinout (inferred from the schematic/board):
- GPIO45: LCD DIN (MOSI)
- GPIO40: LCD CLK (SCLK)
- GPIO42: LCD CS
- GPIO41: LCD DC
- GPIO39: LCD RST
- GPIO48: LCD BL (backlight)
Display assumed controller: ST7789, 172×320

## Interactive Display Shell

This repo now contains an ESP‑IDF project (`s3_min_shell`) that:
- Initializes the ST7789 display via `esp_lcd` using the pins above.
- Connects to Wi‑Fi (station) using credentials from `menuconfig` or `main/secrets.h`.
- Runs a TCP server on port `3333` that accepts lines/commands and renders text on the LCD using a tiny 8×8 font.

### Commands (over TCP)
- `CLEAR` / `CLS` — clear the screen
- `POS c r` — set cursor to column `c`, row `r`
- `ECHO <text>` — write a line and echo back
- Any other line is printed as-is

### Wi‑Fi credentials
Two options:
- Via `menuconfig`: `idf.py menuconfig` → s3_min_shell Configuration → set `Wi‑Fi SSID` / `Wi‑Fi Password`.
- Via file: copy `main/secrets.h.example` to `main/secrets.h` and set `WIFI_SSID` / `WIFI_PASSWORD`.

### Build/Flash/Monitor (ESP‑IDF CLI)
```
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```
Replace the port with your device. Use `Ctrl-]` to exit monitor.

The project uses landscape orientation by default (`320×172`). You can adjust offsets/size in `menuconfig` under `s3_min_shell Configuration` if your panel needs RAM address gaps.

### Python client
Use the provided `client.py` to interact with the shell:
```
./client.py <esp_ip> [-p 3333]
```
Type lines and press Enter to display them. Example single command:
```
./client.py <esp_ip> -c "ECHO Hello from Python"
```
