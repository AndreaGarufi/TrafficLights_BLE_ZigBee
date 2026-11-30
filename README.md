# TrafficLights_BLE_ZigBee

Four Arduino Nano ESP32 boards simulate a set of traffic lights. BLE sets each board's role and initial color, and ZigBee (802.15.4) coordinates the start of the light cycle.

## ZigBee packets

```mermaid
flowchart TB
    subgraph master["Master"]
        M["Board 1"]
    end
    subgraph slaves["Slaves"]
        S1["Board 2"]
        S2["Board 3"]
        S3["Board 4"]
    end
    M -->|HELLO and START| Z["ZigBee broadcast"]
    S1 -->|HELLO| Z
    S2 -->|HELLO| Z
    S3 -->|HELLO| Z
```

All boards send `HELLO` (`0`) periodically to keep track of active peers. Once all four boards are active, the master sends `START` (`1` followed by the remaining delay in milliseconds).

## Flash the boards

Use ZigBee channel `15` and `PAN_ID = 0x6769` on all four boards. Before each upload, set `MY_ID` and the name passed to `BLEDevice::init()` in [src/main.cpp](src/main.cpp). The table shows an example assignment.

| Board | `MY_ID` | BLE name | Role to set over BLE |
| --- | --- | --- | --- |
| White | `0x1716` | `TF-white` | `master` |
| Black | `0x1717` | `TF-black` | `slave` |
| Blue | `0x1718` | `TF-blue` | `slave` |
| Orange | `0x1719` | `TF-orange` | `slave` |

Connect one board at a time over USB and run this command from the project root for each row.

```sh
pio run -e arduino_nano_esp32 -t upload
```

After flashing, use a BLE client to write `green` or `red` to the `ColorOffset_UUID` characteristic on each board. Give lights that should run together the same initial color. Then write `master` to the `MASTER_UUID` characteristic on the chosen master. The other three boards start in `slave` mode by default. Repeat the BLE configuration after a reset.
