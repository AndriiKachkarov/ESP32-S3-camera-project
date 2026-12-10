# Power supply

## Board

Target board: **ESP32-S3 N16R8 CAM Development Board** (ESP32-S3, 16 MB flash, 8 MB PSRAM).

The board is powered through the `5V` and `GND` pins. The camera and Wi-Fi can cause short current peaks, so the converter and wiring must be able to supply at least 1 A continuously. A converter rated for 1.5 A or more gives useful margin.

## Four Ni-MH cells

Four rechargeable Ni-MH cells in series are approximately:

- 4.8 V nominal (`4 x 1.2 V`);
- about 5.6-5.8 V immediately after charging;
- about 4.0 V when substantially discharged.

Because the battery voltage can be both below and above 5 V, use a **5 V buck-boost (step-up/step-down) converter**. Set or select a regulated 5.0 V output.

Recommended examples:

- Pololu S9V11F5: 2-16 V input (3 V startup), fixed 5 V output, up to 1.5 A near the output voltage;
- Pololu S7V8F5: 2.7-11.8 V input, fixed 5 V output, approximately 0.5-1 A depending on conditions;
- Pololu S7V8A: 2.7-11.8 V input, adjustable 2.5-8 V output, approximately 0.5-1 A depending on conditions;
- TPS63070/XL63070 5 V buck-boost module: choose a version explicitly specified for 5 V output and adequate continuous current;
- TPS63060/XL63060 buck-boost module: usable, but many modules are limited to about 0.5 A when boosting from below 5 V, so it has less margin for the camera board.

The S9V11F5 is the preferred compact option from this list. A higher-current S13V15F5 or S13V20F5 is also suitable when available.

## Wiring

```text
4-cell battery pack +  -> converter VIN+
4-cell battery pack -  -> converter VIN-/GND

converter VOUT+         -> ESP32-S3 CAM 5V
converter VOUT-         -> ESP32-S3 CAM GND
```

For an adjustable module:

1. Connect the battery pack to the converter input.
2. Measure the converter output with a multimeter, without connecting the ESP32 board.
3. Adjust the output to 5.0 V.
4. Check polarity, then connect `VOUT+` to `5V` and `VOUT-` to `GND`.

Do not connect the battery pack directly to `3V3`. Do not connect a 9 V battery directly to `5V`. Do not power the board from USB and the battery converter at the same time unless the power paths are specifically designed for power sharing.

## 4R7 Mini 560

The `4R7 Mini 560` marked as a **step-down/buck** converter is not suitable for this battery pack when the cells discharge below 5 V. A buck converter can only reduce voltage; it cannot maintain 5 V from a 4.0-4.8 V input. Use a buck-boost converter instead.

Always verify the exact module's input range and current rating from its datasheet or product listing. The marking `V1252-1255` alone is not enough to identify the input range.
