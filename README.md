# ESP32 USB CDC ↔ ESP-NOW Transparent Bridge
A simple, bidirectional, transparent serial bridge between **USB CDC** and the **ESP-NOW** wireless protocol using ESP32-S3.

Data received from the USB serial port is forwarded wirelessly via ESP-NOW to a peer device.  
Data received via ESP-NOW is sent back to the USB host.

This repository includes a `.devcontainer` configuration     (tested on Ubuntu 24.04)

## Original Purpose
This project was originally created to work with the [Flix](https://github.com/okalachev/flix) quadcopter and web-based control panel [MAVLink-Web Serial Dashboard](https://github.com/Krokodilushka/mavlink-web-serial-dashboard).

## Requirements
- ESP-IDF (v4.4 or newer)
- First ESP32-S3 as USB device
- Second ESP32 (any variant) as the peer receiver/transmitter

## Getting Started

### 1. Clone the repository

```bash
git clone https://github.com/Krokodilushka/esp32-usb-espnow-bridge.git
```

### 2. Configuration
Before building, configure the following parameters in main.c:
1. **ESP-NOW peer MAC address (Flix quadcopter)**
2. Wi-Fi channel (optional)
3. Optional queue sizes (optional)

### 3. Build and Flash (ESP-IDF)
```bash
idf.py set-target esp32s3
idf.py -p <port (e.g. /dev/ttyACM0)> build flash monitor
```

My development board (bought on AliExpress ESP32-S3) has two USB ports, and they behave as follows:
Right USB port → used for flashing firmware.
Left USB port → used for USB CDC data communication (transparent bridge).
**After flashing via the right port, connect the left (native USB) port for normal operation**.

**The Flix quadcopter must be configured with the MAC address of this bridge device**.  
You can find the device's MAC address in the logs. It looks like this:

```bash
I (761) wifi:mode : sta (80:b5:4e:c5:be:c5)
```