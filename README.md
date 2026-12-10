# ESP32-S3 N16R8 CAM MJPEG streamer

PlatformIO/Arduino firmware for the **ESP32-S3 N16R8 CAM Development Board** from the linked product listing, using its dedicated FPC camera connector and an OV3660 DVP module.

The firmware connects to an existing 2.4 GHz Wi-Fi router and serves high-resolution photos on demand:

- `/` - browser photo capture page;
- `/capture` - one JPEG frame per request;
- `/stream` - legacy multipart MJPEG endpoint, not used by the page;
- `/status` - JSON diagnostics.

## Hardware

Board: ESP32-S3 N16R8 CAM, 16 MB flash, 8 MB PSRAM. Camera: OV3660. The pin mapping below comes from the board pinout image in the product listing:

| Camera signal | ESP32-S3 GPIO |
| --- | ---: |
| SIOD | 4 |
| SIOC | 5 |
| VSYNC | 6 |
| HREF | 7 |
| XCLK | 15 |
| Y2 / D0 | 11 |
| Y3 / D1 | 9 |
| Y4 / D2 | 8 |
| Y5 / D3 | 10 |
| Y6 / D4 | 12 |
| Y7 / D5 | 18 |
| Y8 / D6 | 17 |
| Y9 / D7 | 16 |
| PCLK | 13 |

The camera power-down and reset signals are not exposed on the board pinout, so the firmware configures both as unused (`-1`).

For battery operation with four Ni-MH cells, use a regulated 5 V buck-boost converter between the battery pack and the board's `5V`/`GND` pins. See [POWER_SUPPLY.md](POWER_SUPPLY.md) for compatible converter examples, wiring, and safety notes.

The onboard RGB LED is controlled through GPIO48. A momentary button can be connected between GPIO1 and GND. The internal pull-up keeps the input high until the button is pressed. The button captures a photo and sends it to connected WebSocket clients.

Use the camera cable in the correct orientation. Power the board from a stable USB supply; camera capture and Wi-Fi can expose weak power sources quickly.

## Configure and build

1. Edit `include/secrets.h` and set `WIFI_SSID` and `WIFI_PASSWORD` for the local 2.4 GHz router. The file is ignored by Git.
2. Build with PlatformIO:

   ```sh
   pio run
   ```

3. Connect either USB-C port and upload:

   ```sh
   pio run -t upload
   pio device monitor -b 115200
   ```

If automatic upload does not work, hold `BOOT`, press and release `RST`, release `BOOT`, then retry the upload. After upload, press `RST` once with `BOOT` released for normal boot.

The two USB-C connectors are labelled `USB-UART` and `USB-ESP` on the board. Prefer `USB-UART` when using an external USB-UART adapter or when the native USB port is not recognized by the host.

## React web console

The browser console is in `web/`. It connects to the device WebSocket, renders button-triggered JPEGs, supports manual capture, and sends LED color sequences.

The Firebase Hosting deployment is available at https://test-little-helper.web.app.

```sh
cd web
npm install
npm run dev -- --host 0.0.0.0
```

Open the displayed Vite URL, enter the ESP32 address (currently `192.168.0.109`), and press `З’єднатись`. The browser needs to be on the same local network as the board.

For direct local-device control, use the Vite URL over HTTP. The Firebase URL is HTTPS, while this firmware currently exposes an unencrypted `ws://` WebSocket; browsers may block that connection as mixed content. A production connection from Firebase requires a secure `wss://` endpoint or a local HTTPS/tunnel setup for the ESP32.

## Use the camera

Connect your phone or computer to the same Wi-Fi network as the ESP32. The firmware advertises the stable mDNS address `esp32cam.local` and also prints the DHCP address assigned by the router:

```text
Connected. Open: http://192.168.1.123
mDNS: http://esp32cam.local
```

Open `http://esp32cam.local/` in a browser and press `Take photo` for each new image. If mDNS is unavailable on your device, use the printed IP address. The page uses `/capture`, which intentionally returns one still image per request. The default capture size is XGA (1024x768) to reduce transfer size and power use. For command-line checks:

```sh
curl http://192.168.1.123/status
curl http://192.168.1.123/capture --output capture.jpg
```

## API

The web app should open a WebSocket connection to `ws://esp32cam.local/ws` (or use the device IP if mDNS is unavailable). The ESP32 sends each button-triggered photo as one binary WebSocket message containing the raw JPEG bytes. The web app can render the message directly as a Blob and then process it as needed. No polling and no upload URL on the ESP32 are required.

Example browser-side receiver:

```js
const socket = new WebSocket('ws://esp32cam.local/ws');
socket.binaryType = 'blob';
socket.onmessage = (event) => {
   if (event.data instanceof Blob) {
      const imageUrl = URL.createObjectURL(event.data);
      document.querySelector('#photo').src = imageUrl;
   }
};
```

Start a two-second RGB animation with a JSON array:

```sh
curl -X POST http://192.168.1.123/led \
   -H 'Content-Type: application/json' \
   -d '[{"r":255,"g":0,"b":0},{"r":0,"g":255,"b":0},{"r":0,"g":0,"b":255}]'
```

The first color is shown immediately and the firmware advances through the array every 2 seconds. Use an empty array to turn the LED off:

```sh
curl -X POST http://192.168.1.123/led \
   -H 'Content-Type: application/json' \
   -d '[]'
```

The physical button resets the LED animation first, captures a photo, and broadcasts it to all connected WebSocket clients. If no web app is connected, the photo is captured but there is no recipient. The `/capture` endpoint remains available for a direct HTTP JPEG request; it does not broadcast over WebSocket.

Available routes are `/`, `/capture`, `/stream`, `/led`, `/ws`, and `/status`.

To save a photo into the project on macOS:

```sh
chmod +x tools/capture.sh
./tools/capture.sh
```

Photos are saved in `captures/`. To use another camera IP:

```sh
CAMERA_HOST=192.168.0.103 ./tools/capture.sh
```

The page does not keep a stream connection open. The legacy `/stream` endpoint still exists for testing but is not used by the page. The ESP32 and phone must be on the same LAN; do not expose port 80 to the public internet without adding authentication and transport security.

## Expected first test

Check `/capture` first. If it returns a valid JPEG, open `/` and press `Take photo`. The default target is XGA (1024x768) with high JPEG quality (`jpeg_quality=4`). If the board resets or a capture fails, first try a stronger 5 V supply, then increase `jpeg_quality` in `src/main.cpp` from `4` to `8` or reduce the frame size to `FRAMESIZE_SVGA`.
