# HomelabDesk

ESP8266-powered touchscreen dashboard designed to monitor multiple homelab servers and local AI services in real time. It uses Prometheus and a custom AI telemetry API to collect and display system metrics without requiring a separate computer or browser.

## Features

- Individual monitoring pages for each server
- Centralized server status overview
- CPU temperature and utilization monitoring
- RAM utilization monitoring
- 30-minute CPU utilization history graphs
- GPU utilization and VRAM monitoring
- Ollama model monitoring
- Open WebUI availability monitoring
- Cumulative AI token counter
- Touchscreen navigation
- Automatic page rotation with pause controls
- Automatic Wi-Fi reconnection and offline detection

## Hardware

| Component | Purpose |
|---|---|
| ESP8266 NodeMCU | Main microcontroller |
| ILI9341 TFT touchscreen | Display and user input |
| Perfboard | Permanent circuit assembly |
| Headers and wiring | Component connections |
| USB power supply | Power |

The device was manually soldered and assembled into a standalone desktop monitoring system.

## Software

- C++
- Arduino framework
- Prometheus
- Node Exporter
- Ollama
- Open WebUI
- Custom AI telemetry API

### Libraries

- TFT_eSPI
- ArduinoJson
- WiFiManager
- ESP8266WiFi
- ESP8266HTTPClient

## Architecture

HomelabDesk communicates directly with Prometheus through its HTTP API, retrieving metrics from multiple servers in a single batched PromQL request.

A separate API provides AI-specific metrics, including the loaded Ollama model, GPU utilization, VRAM usage, Open WebUI availability, and recorded token usage.

The ESP8266 processes these responses, maintains a local CPU utilization history, and renders the information across five interactive display pages.

## Configuration

1. Install the ESP8266 board package in Arduino IDE.
2. Install the required libraries.
3. Configure TFT_eSPI for your display and touchscreen wiring.
4. Update `PROM_URL` with your Prometheus endpoint.
5. Update the `hosts` array with your server instances and temperature sensor identifiers.
6. Update `AI_URL` with your AI telemetry endpoint.
7. Adjust the touchscreen calibration values if necessary.
8. Compile and upload the firmware to the NodeMCU.

On first startup, connect to the `Server-Monitor-AP` Wi-Fi network to configure the device.

## Refresh Intervals

| Operation | Interval |
|---|---|
| Metric collection | 60 seconds |
| Automatic page rotation | 15 seconds |
| Failed Prometheus request retry | 10 seconds |
| CPU history retention | 30 minutes |

## Design Considerations

The firmware is designed around the ESP8266's limited processing power and memory. Batched network requests, streamed JSON parsing, reusable rendering functions, and fixed-size history buffers help reduce resource consumption.

Network failures are handled through request timeouts, automatic retries, and visual status indicators.

## Security

The published firmware uses example IP addresses instead of actual network addresses. No passwords, API keys, or personal credentials are included.

The telemetry endpoints are intended to operate within a trusted private network.

## Project Motivation

I built HomelabDesk to monitor my homelab without constantly opening separate monitoring dashboards. The project combines embedded programming, networking, hardware assembly, soldering, API integration, and interface design into a compact, standalone device.

## Author

Max Mocarski
