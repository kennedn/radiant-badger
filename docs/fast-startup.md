# Fast startup

Branch: `experiment/fast-startup`. Uses the Pico SDK in `../pico-sdk` and Pimoroni libraries in `../pimoroni-pico-kennedn`. No external SDK files are modified.

## Startup and input

Power is latched and the LED is driven high before other initialisation, following the early GPIO setup in commit `a79681e`. A temporary timer preserves held-button illumination while the library resets PWM and initialises the display. After startup, button-down turns the LED off and release illuminates it; Wi-Fi and HTTP activity blinking remains between interactions.

Wi-Fi starts on every boot using the SDK's single-core threadsafe-background architecture. Firmware loading is synchronous; association and IP acquisition run asynchronously. GPIO edge capture preserves UP/DOWN clicks during firmware loading. The complete initial click sequence selects the destination column before the first render. Initial A/B/C presses only wake the device; later presses work normally.

Navigation and editing do not wait for Wi-Fi. Reads requested offline follow the latest screen and wait until editing finishes. Up to eight submitted actions queue in order, preserving selected values; queue overflow reports QUEUE FULL. Exhausted connection attempts report NO WIFI and cancel unsent work. Queues do not survive sleep or reset.

A refresh is scheduled once connected. The status bar shows centred RADIANT BADGER while disconnected, hiding the column heading/icon but retaining Wi-Fi and battery indicators. Connected renders show the clock. Explicit status/error messages take priority. Existing metric placeholders are unchanged.

Periodic RTC wakes retain the 15-minute cycle: connect, synchronise time through NTP with RTC fallback, fetch visible metrics, render once, rearm and sleep. Button wakes restore RTC time; a missing/invalid clock is synchronised asynchronously once connected. Sleep does not start another metrics fetch.

The status bar reads power information through CYW43 GPIOs, so the first render must follow radio initialisation. It must also follow initial arrow handling. Neither association nor metrics are prerequisites for that first render.

## Build configuration

Keep the existing credentials and SDK paths in the build cache. The active network options are:

| Option | Default | Purpose |
| --- | --- | --- |
| `WIFI_CHANNEL` | `0` | AP channel hint; zero scans normally |
| `WIFI_BSSID` | empty | Optional AP MAC address |
| `WIFI_STATIC_IP` | empty | Device IPv4 address; supplying it compiles out DHCP |
| `IP_ADDRESS` | empty | Legacy alias for the device address; conflicting aliases are rejected |
| `WIFI_NETMASK` | `255.255.255.0` | Static address netmask |
| `WIFI_GATEWAY` | empty | Required gateway with static addressing |
| `WIFI_DNS_SERVER` | empty | Required for static addressing when DNS is enabled |
| `API_IP` | empty | Pre-resolved API address, avoiding HTTP DNS lookup |
| `NTP_SERVER` | `pool.ntp.org` | NTP endpoint; numeric addresses bypass DNS |
| `WIFI_DISABLE_DNS` | `OFF` | Compile out DNS; requires numeric `API_IP` and `NTP_SERVER` |
| `WIFI_NO_POWERSAVE` | `ON` | Disable radio power saving while awake |
| `WIFI_JOIN_TIMEOUT_MS` | `10000` | Per-attempt connection timeout, including IP acquisition |
| `DEBUG_PRINT` | `0` | Enable logs on configured serial outputs |

Channel hints use the driver's extended join path, including a broadcast BSSID when no specific AP is configured. A failed or timed-out hint falls back to unrestricted scanning. There are three attempts total; wrong credentials stop retries. Pending connections are no longer restarted unconditionally every three seconds.

The local build uses device `192.168.1.203`, channel 11, the supplied BSSID, API IP `192.168.1.201`, and gateway/DNS `192.168.1.1`. DNS stays enabled for `pool.ntp.org`. `API_SERVER` still supplies the HTTP Host header. Static addresses must be reserved or excluded from the router's allocation range.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDEBUG_PRINT=1
cmake --build build -j8
```

Firmware: `build/src/badger.uf2`. Serial output currently uses hardware UART; USB stdio is disabled in `src/CMakeLists.txt`.

The PIO clock-divider override was removed after divider 1 caused a crash shortly after boot. The driver uses the SDK default divider of 2. Firmware timing delays, authentication and regulatory setup retain their SDK defaults.

## Validation

```sh
python3 tools/test_startup_runtime.py
```

Host checks require Python and g++. They cover offline navigation/editing, queued action order and values, deferred reads, wake multi-click capture, wake-only buttons, first-render ordering, RTC wake flow, status-bar selection and LED feedback. These checks simulate hardware dependencies; they do not replace badge testing.

Builds have been checked with DHCP/DNS, static IPv4 with DNS, and static IPv4 without DNS. Configuration validation rejects invalid addresses, channels, BSSIDs and conflicting address aliases.

Startup logs report arch ready, station ready, join submitted, controls ready and IPv4 ready in milliseconds since boot. IPv4 readiness is observed from the input loop and can be logged later than the actual link event. No quantitative startup improvement has been established on hardware. Compare repeated cold wakes under the same AP/signal conditions, including unavailable AP, changed channel, queued actions, RTC wake and charging behaviour.
