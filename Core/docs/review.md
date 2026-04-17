# Firmware Deep Code Review (Updated)

## 1) Why this document exists
This document explains the current STM32 frequency-counter firmware and the paired HID host tool after today's implementation work.

Goals:
- Keep the explanation technically correct and implementation-aligned.
- Keep the flow easy to follow during debugging or demo prep.
- Separate what is measured in firmware from what is only displayed in the GUI.

Primary files reviewed:
- [Core/Src/main.c](../Src/main.c)
- [Core/Src/stm32f4xx_hal_msp.c](../Src/stm32f4xx_hal_msp.c)
- [Core/Src/stm32f4xx_it.c](../Src/stm32f4xx_it.c)
- [Core/Inc/stm32f4xx_it.h](../Inc/stm32f4xx_it.h)
- [USB_DEVICE/App/usb_device.c](../../USB_DEVICE/App/usb_device.c)
- [USB_DEVICE/App/usbd_cdc_if.c](../../USB_DEVICE/App/usbd_cdc_if.c)
- [USB_DEVICE/App/usbd_cdc_if.h](../../USB_DEVICE/App/usbd_cdc_if.h)
- [USB_HID_READER/main.py](../../USB_HID_READER/main.py)

---

## 2) System architecture in one page

### 2.1 High-level purpose
The firmware measures DUT frequency using reciprocal counting:

$$
 f_{dut} = \frac{\Delta dut \cdot f_{ref}}{\Delta ref}
$$

Where:
- $\Delta dut$: pulses counted by TIM2 in one gate window
- $\Delta ref$: reference pulses counted by TIM5 in same window
- $f_{ref}$: configured as 10 MHz

### 2.2 Active signal paths now
- Reference input: PA1 -> TIM5 CH2 external clock
- Direct DUT input: PA0 -> TIM2 ETR
- Divider detector path: PB6 -> TIM4 CH1 external clock
- Internal divider routing: TIM4 update TRGO -> TIM2 ITR3 (divider clock mode)
- Gate-cycle button: PB7 input with internal pull-up, active-low press
- Gate LEDs:
  - PD12 = 0.1 s
  - PD13 = 1 s
  - PD14 = 10 s
- USB transport: Custom HID (64-byte IN/OUT reports), not CDC class

### 2.3 Main loop model
Each loop iteration executes these engines:
1. Physical/UI input engine: button debounce + USB command read
2. Transport engine: pump HID TX queue
3. Clock-mode engine: auto direct/divider selection
4. Measurement engine: reciprocal math per gate interval
5. Output engine: stream frames and optional text status

---

## 3) What was implemented today

### 3.1 Firmware changes
- Added robust USB TX queueing to avoid losing burst text due USBD_BUSY.
- Added structured GUI stream records:
  - Continuous sample: @S,seq,tick,freq,gate
  - One-shot sample: @T,seq,tick,freq,gate
- Added commands:
  - stream on/off
  - trig one / trig cancel
  - mode auto / mode direct / mode divider
  - status / help
- Added runtime clock path switching for TIM2:
  - direct from PA0 ETR
  - divider-fed from TIM4 via ITR3
- Added TIM4 activity-based auto-switch hysteresis.
- Tuned auto-switch to support >1 MHz sources on PB6 by removing narrow upper bound.
- Remapped TIM2 ETR pin from PA5 to PA0 in MSP.
- Enabled TIM4 IRQ flow and callback counter for divider activity detection.
- Added PB7 debounced short-press gate cycling (0.1 -> 1 -> 10 -> 0.1).

### 3.2 Host tool changes
- Reworked HID RX parsing to buffer and split on CR/LF correctly across packet boundaries.
- Added safe ASCII decode with trailing zero-padding handling.
- Added live frequency label from parsed @S/@T data.
- Added HID OUT command TX support with both report-id and no-report-id write paths.
- Added quick controls in GUI: Send, Status, Mode Direct, Mode Auto.

---

## 4) Boot sequence walkthrough
Reference: [Core/Src/main.c](../Src/main.c)

```c
MX_GPIO_Init();
MX_TIM2_Init();
MX_TIM4_Init();
MX_TIM5_Init();
MX_USB_DEVICE_Init();

TIM2_ConfigExternalClock();
HAL_TIM_Base_Start(&htim2);
HAL_TIM_Base_Start_IT(&htim4);
HAL_TIM_Base_Start(&htim5);

gRefTimerHz = REF_INPUT_HZ;
ApplyGateSelection(1U);
PrintStartupBanner();
```

Key behavior:
- Starts in direct mode baseline.
- Starts TIM4 interrupt monitor for auto mode decisions.
- Initializes gate defaults and LED state.

---

## 5) Deep review of key custom functions in main.c

## 5.1 TIM2 clock-path functions
References:
- [Core/Src/main.c](../Src/main.c)

```c
static HAL_StatusTypeDef TIM2_ConfigExternalClock(void)
static HAL_StatusTypeDef TIM2_ConfigInternalTriggerClock(void)
static HAL_StatusTypeDef TIM2_SetClockPath(Tim2ClockPath_t path)
```

Behavior:
- External mode uses ETR mode 2 on PA0.
- Divider mode uses TIM2 ITR3.
- Switching path stops TIM2, reconfigures source, resets TIM2 counter, restarts, and resets gate baseline.

Why this matters:
- Prevents mixed-source stale counts during transitions.

## 5.2 Auto-switch logic
References:
- [Core/Src/main.c](../Src/main.c)

```c
if (deltaUpdates >= AUTO_DIVIDER_MIN_UPDATES) { ... switch toward divider ... }
if (deltaUpdates == 0U) { ... switch toward direct ... }
```

Behavior:
- Evaluates every 200 ms.
- Uses score-based hysteresis to avoid flapping.
- Current threshold accepts any stable nonzero TIM4 update activity.

Today-specific note:
- This was widened to make 2 MHz and 3 MHz source scenarios auto-switch correctly.

## 5.3 Gate selection and PB7 button
References:
- [Core/Src/main.c](../Src/main.c)

```c
static void HandleGateButton(uint32_t nowMs)
{
  // debounce + edge detect
  // on press: gate = (gate + 1) % 3
}
```

Behavior:
- PB7 is active-low with internal pull-up.
- 30 ms debounce.
- A short press cycles gate index and updates LEDs immediately.

## 5.4 LED legend
References:
- [Core/Src/main.c](../Src/main.c)

```c
0.1s -> PD12
1s   -> PD13
10s  -> PD14
```

Behavior:
- One-hot indication for selected gate.

## 5.5 USB TX queue and streaming output
References:
- [Core/Src/main.c](../Src/main.c)

```c
QueueUsbChunk(...)
PumpUsbTxQueue(...)
ProcessGuiStreamOutput(...)
EmitGuiSample(...)
```

Behavior:
- Text is chunked to report size and queued.
- Queue is pumped each main-loop cycle.
- Stream and one-shot output are generated only when a new measurement is produced.

## 5.6 Command parser
References:
- [Core/Src/main.c](../Src/main.c)

Supported groups:
- Gate control: g0.1, g1, g10
- Stream: stream on/off
- Trigger: trig one / trig cancel
- Mode: mode auto / mode direct / mode divider
- Diagnostics: status / help

Status format includes:
- frequency, gate, sample counts
- USB busy/drop counters
- stream/trigger states
- mode and auto flags
- clock-switch counter

## 5.7 Measurement window math (step-by-step)
References:
- [RunMeasurementWindow in Core/Src/main.c](../Src/main.c#L636)
- [Delta capture lines](../Src/main.c#L653)
- [Final formula lines](../Src/main.c#L666)

```c
deltaDut = dutCount - gPrevDutCount;
deltaRef = refCount - gPrevRefCount;
numerator = ((uint64_t)deltaDut * (uint64_t)gRefTimerHz) + ((uint64_t)deltaRef / 2ULL);
gMeasuredFrequencyHz = (uint32_t)(numerator / (uint64_t)deltaRef);
```

What exactly is being divided by what:
1. First we calculate how many DUT pulses happened during the window:
- deltaDut = current TIM2 count minus previous TIM2 count.

2. Then we calculate how many reference pulses happened during that same window:
- deltaRef = current TIM5 count minus previous TIM5 count.

3. Then we multiply deltaDut by the known reference frequency (gRefTimerHz = 10,000,000):
- deltaDut * gRefTimerHz.
- This scales DUT pulse count into "Hz * reference-count" units.

4. Then we add deltaRef / 2 before final division:
- + (deltaRef / 2).
- This is integer rounding-to-nearest, not truncation-only.

5. Finally we divide the numerator by deltaRef:
- gMeasuredFrequencyHz = numerator / deltaRef.
- In plain words: divide the scaled DUT term by the measured reference window length.

Compact formula used in code:
$$
 gMeasuredFrequencyHz = \frac{(\Delta dut \cdot f_{ref}) + (\Delta ref / 2)}{\Delta ref}
$$

Concrete example (divider mode with 3 MHz source):
- TIM4 divides by 20000, so TIM2 sees about 150 Hz.
- Assume a 1-second gate produced:
  - deltaDut = 150
  - deltaRef = 10,000,000
  - gRefTimerHz = 10,000,000
- Numerator:
  - (150 * 10,000,000) + (10,000,000 / 2)
  - 1,500,000,000 + 5,000,000
  - 1,505,000,000
- Final divide:
  - 1,505,000,000 / 10,000,000 = 150 (integer result)

Important note:
- There is no hardcoded 50/100/150 Hz output assignment in this path.
- Those values appear naturally from measured counters and divider ratio.

---

## 6) Peripheral and pin configuration review

## 6.1 TIM2 (DUT counter)
- Config in [Core/Src/main.c](../Src/main.c)
- MSP map in [Core/Src/stm32f4xx_hal_msp.c](../Src/stm32f4xx_hal_msp.c)
- ETR on PA0

## 6.2 TIM4 (divider detector and trigger source)
- Config in [Core/Src/main.c](../Src/main.c)
- PB6 mapped as TIM4_CH1 in MSP
- ARR = 19999 (divide by 20000)
- TRGO = update event

## 6.3 TIM5 (reference counter)
- External clock TI2FP2 on PA1

## 6.4 GPIO
- PB7 input pull-up for gate button
- PD12/PD13/PD14 outputs for gate indication
- PA0 set to analog in GPIO init, then AF for TIM2 via MSP

---

## 7) Interrupt and MSP flow

References:
- [Core/Src/stm32f4xx_hal_msp.c](../Src/stm32f4xx_hal_msp.c)
- [Core/Src/stm32f4xx_it.c](../Src/stm32f4xx_it.c)
- [Core/Inc/stm32f4xx_it.h](../Inc/stm32f4xx_it.h)

Implemented path:
- TIM4 NVIC enabled in MSP init
- TIM4_IRQHandler added
- HAL_TIM_PeriodElapsedCallback increments TIM4 update counter

Purpose:
- Auto mode uses observed TIM4 update density to detect divider activity.

---

## 8) USB transport review (Custom HID)

## 8.1 Class and endpoints
References:
- [USB_DEVICE/App/usb_device.c](../../USB_DEVICE/App/usb_device.c)
- [USB_DEVICE/App/usbd_cdc_if.h](../../USB_DEVICE/App/usbd_cdc_if.h)

Current transport:
- USBD_CUSTOM_HID class registration
- 64-byte IN and OUT reports

## 8.2 Compatibility wrappers
References:
- [USB_DEVICE/App/usbd_cdc_if.c](../../USB_DEVICE/App/usbd_cdc_if.c)

Wrappers used by app logic:
- CDC_Transmit_FS: sends zero-padded 64-byte HID report
- CDC_ReadLine: reads one command line from HID OUT payload

Practical meaning:
- Firmware sends ASCII text inside HID reports.
- Host must strip trailing zeros and parse text lines.

---

## 9) Host GUI tool review (USB_HID_READER)

Reference:
- [USB_HID_READER/main.py](../../USB_HID_READER/main.py)

Current behavior:
- Reads 64-byte HID packets nonblocking.
- Buffers data and reconstructs CR/LF lines safely.
- Parses @S/@T frames into typed fields.
- Shows live frequency and gate label.
- Supports transmit commands while reading.

Important improvement made today:
- TX supports both HIDAPI write styles:
  - 65-byte report with report ID 0
  - fallback 64-byte payload write

---

## 10) Wiring and operation guide

## 10.1 Measurement path
- SiT6701DM output -> PA0
- Jumper PA0 -> PB6 when divider detector path should be active

## 10.2 Button path
- PB7 -> button/jumper -> GND (active low)
- Internal pull-up is enabled in firmware
- Optional series resistor 330 Ohm to 1 kOhm is recommended for manual jumper touches

## 10.3 Expected divider outputs
With TIM4 divide-by-20000:
- 1 MHz -> 50 Hz
- 2 MHz -> 100 Hz
- 3 MHz -> 150 Hz

---

## 11) Known tradeoffs and caveats

- Auto-switch now accepts any nonzero TIM4 update rate.
- This improves high-input usability, but noisy PB6 activity can force divider mode unexpectedly.
- USB text output is queue-based, not guaranteed lossless under extreme sustained throughput.
- Full cross-compile validation is environment-dependent (toolchain must be installed locally).

---

## 12) Fast validation checklist

1. Connect and read HID stream.
2. Send status and confirm fields update.
3. Press PB7 to cycle gates and verify PD12/PD13/PD14 behavior.
4. In auto mode with PA0 -> PB6 jumper:
- 1 MHz should settle near 50 Hz
- 2 MHz should settle near 100 Hz
- 3 MHz should settle near 150 Hz
5. Remove PB6 activity and verify return to direct mode.

---

## 13) Suggested next improvements

- Add explicit divider-activity metric to status output for easier remote diagnostics.
- Add configurable auto-switch thresholds over HID command channel.
- Add host GUI indicators for current mode (direct/divider/auto) from status parsing.
- Add optional CSV export of @S/@T frames for measurement logging.
