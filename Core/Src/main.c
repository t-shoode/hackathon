/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "usb_device.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "usbd_cdc_if.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef struct
{
  uint16_t len;
  uint8_t payload[CUSTOM_HID_REPORT_SIZE];
} UsbTxChunk_t;

typedef enum
{
  TIM2_CLOCK_PATH_DIRECT = 0U,
  TIM2_CLOCK_PATH_DIVIDER = 1U
} Tim2ClockPath_t;

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define GATE_TIME_COUNT 3U
#define REF_INPUT_HZ    10000000U
#define TX_QUEUE_DEPTH  32U
#define AUTO_EVAL_PERIOD_MS 200U
#define AUTO_TO_DIVIDER_HYST 2U
#define AUTO_TO_DIRECT_HYST  3U
#define AUTO_DIVIDER_MIN_UPDATES 6U
#define AUTO_DIVIDER_MAX_UPDATES 14U
#define GATE_BUTTON_DEBOUNCE_MS 30U

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */
#define GATE_BUTTON_PORT GPIOB
#define GATE_BUTTON_PIN GPIO_PIN_7
#define GATE_BUTTON_PRESSED GPIO_PIN_RESET

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
TIM_HandleTypeDef htim2;
TIM_HandleTypeDef htim4;
TIM_HandleTypeDef htim5;

/* USER CODE BEGIN PV */
static const uint32_t kGateTimeMs[GATE_TIME_COUNT] = {100U, 1000U, 10000U};
static const char *kGateTimeLabel[GATE_TIME_COUNT] = {"0.1s", "1s", "10s"};

static uint8_t gGateIndex = 1U;
static uint32_t gLastSampleTick = 0U;
static uint32_t gLastReportTick = 0U;
static uint32_t gPrevDutCount = 0U;
static uint32_t gPrevRefCount = 0U;
static uint32_t gRefTimerHz = 0U;
static uint32_t gMeasuredFrequencyHz = 0U;
static uint32_t gMeasurementCount = 0U;
static uint32_t gInvalidWindowCount = 0U;
static uint32_t gUsbBusyCount = 0U;
static uint32_t gTxDropCount = 0U;
static uint32_t gClockSwitchCount = 0U;
static uint32_t gSampleSequence = 0U;
static uint32_t gLastMeasurementTick = 0U;
static uint32_t gLastAutoEvalTick = 0U;
static uint32_t gLastTim4UpdateCount = 0U;
static volatile uint32_t gTim4UpdateCount = 0U;
static uint8_t gMeasurementReady = 1U;
static uint8_t gMeasurementUpdated = 0U;
static uint8_t gStreamEnabled = 1U;
static uint8_t gOneShotArmed = 0U;
static uint8_t gAutoSwitchEnabled = 1U;
static uint8_t gAutoSwitchReady = 0U;
static uint8_t gAutoDividerScore = 0U;
static uint8_t gAutoDirectScore = 0U;
static Tim2ClockPath_t gTim2ClockPath = TIM2_CLOCK_PATH_DIRECT;
static UsbTxChunk_t gTxQueue[TX_QUEUE_DEPTH];
static uint8_t gTxHead = 0U;
static uint8_t gTxTail = 0U;
static uint8_t gTxCount = 0U;
static uint8_t gButtonRawState = 1U;
static uint8_t gButtonStableState = 1U;
static uint32_t gButtonDebounceTick = 0U;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_TIM2_Init(void);
static void MX_TIM4_Init(void);
static void MX_TIM5_Init(void);
/* USER CODE BEGIN PFP */
static HAL_StatusTypeDef TIM2_ConfigExternalClock(void);
static HAL_StatusTypeDef TIM2_ConfigInternalTriggerClock(void);
static HAL_StatusTypeDef TIM2_SetClockPath(Tim2ClockPath_t path);
static void ResetMeasurementWindowState(uint32_t nowMs);
static void UpdateTim2ClockAutoMode(uint32_t nowMs);
static void ApplyGateSelection(uint8_t gateIndex);
static void HandleGateButton(uint32_t nowMs);
static void UpdateGateLedLegend(void);
static void HandlePcCommand(void);
static void RunMeasurementWindow(uint32_t nowMs);
static void ReportMeasurement(uint32_t nowMs);
static void ProcessGuiStreamOutput(void);
static void SendTerminalText(const char *text);
static uint8_t QueueUsbChunk(const uint8_t *data, uint16_t len);
static void PumpUsbTxQueue(void);
static void EmitGuiSample(uint8_t oneShotTag);
static void ToLowerInPlace(char *text);
static void TrimInPlace(char *text);
static void PrintStartupBanner(void);

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static HAL_StatusTypeDef TIM2_ConfigExternalClock(void)
{
  TIM_ClockConfigTypeDef sClockSourceConfig = {0};

  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_ETRMODE2;
  sClockSourceConfig.ClockPolarity = TIM_CLOCKPOLARITY_NONINVERTED;
  sClockSourceConfig.ClockPrescaler = TIM_CLOCKPRESCALER_DIV1;
  sClockSourceConfig.ClockFilter = 0U;

  return HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig);
}

static HAL_StatusTypeDef TIM2_ConfigInternalTriggerClock(void)
{
  TIM_ClockConfigTypeDef sClockSourceConfig = {0};

  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_ITR3;

  return HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig);
}

static void ResetMeasurementWindowState(uint32_t nowMs)
{
  gLastSampleTick = nowMs;
  gPrevDutCount = __HAL_TIM_GET_COUNTER(&htim2);
  gPrevRefCount = __HAL_TIM_GET_COUNTER(&htim5);
}

static HAL_StatusTypeDef TIM2_SetClockPath(Tim2ClockPath_t path)
{
  HAL_StatusTypeDef status = HAL_OK;

  if (gTim2ClockPath == path)
  {
    return HAL_OK;
  }

  if (HAL_TIM_Base_Stop(&htim2) != HAL_OK)
  {
    return HAL_ERROR;
  }

  if (path == TIM2_CLOCK_PATH_DIVIDER)
  {
    status = TIM2_ConfigInternalTriggerClock();
  }
  else
  {
    status = TIM2_ConfigExternalClock();
  }

  if (status != HAL_OK)
  {
    (void)HAL_TIM_Base_Start(&htim2);
    return status;
  }

  __HAL_TIM_SET_COUNTER(&htim2, 0U);
  if (HAL_TIM_Base_Start(&htim2) != HAL_OK)
  {
    return HAL_ERROR;
  }

  gTim2ClockPath = path;
  gClockSwitchCount++;
  ResetMeasurementWindowState(HAL_GetTick());
  gMeasurementUpdated = 0U;

  return HAL_OK;
}

static void UpdateTim2ClockAutoMode(uint32_t nowMs)
{
  uint32_t updateCount = 0U;
  uint32_t deltaUpdates = 0U;

  if ((gMeasurementReady == 0U) || (gAutoSwitchEnabled == 0U) || (gAutoSwitchReady == 0U))
  {
    return;
  }

  if ((uint32_t)(nowMs - gLastAutoEvalTick) < AUTO_EVAL_PERIOD_MS)
  {
    return;
  }

  gLastAutoEvalTick = nowMs;
  updateCount = gTim4UpdateCount;
  deltaUpdates = updateCount - gLastTim4UpdateCount;
  gLastTim4UpdateCount = updateCount;

  if ((deltaUpdates >= AUTO_DIVIDER_MIN_UPDATES) && (deltaUpdates <= AUTO_DIVIDER_MAX_UPDATES))
  {
    if (gAutoDividerScore < 0xFFU)
    {
      gAutoDividerScore++;
    }
    gAutoDirectScore = 0U;

    if ((gTim2ClockPath != TIM2_CLOCK_PATH_DIVIDER) && (gAutoDividerScore >= AUTO_TO_DIVIDER_HYST))
    {
      if (TIM2_SetClockPath(TIM2_CLOCK_PATH_DIVIDER) == HAL_OK)
      {
        SendTerminalText("[AUTO] tim2=divider(tim4)\r\n");
      }
      else
      {
        SendTerminalText("[WARN] auto-switch to divider failed\r\n");
      }

      gAutoDividerScore = 0U;
      gAutoDirectScore = 0U;
    }

    return;
  }

  if (deltaUpdates == 0U)
  {
    if (gAutoDirectScore < 0xFFU)
    {
      gAutoDirectScore++;
    }
    gAutoDividerScore = 0U;

    if ((gTim2ClockPath != TIM2_CLOCK_PATH_DIRECT) && (gAutoDirectScore >= AUTO_TO_DIRECT_HYST))
    {
      if (TIM2_SetClockPath(TIM2_CLOCK_PATH_DIRECT) == HAL_OK)
      {
        SendTerminalText("[AUTO] tim2=direct(pa0)\r\n");
      }
      else
      {
        SendTerminalText("[WARN] auto-switch to direct failed\r\n");
      }

      gAutoDividerScore = 0U;
      gAutoDirectScore = 0U;
    }

    return;
  }

  gAutoDividerScore = 0U;
  gAutoDirectScore = 0U;
}

static void UpdateGateLedLegend(void)
{
  HAL_GPIO_WritePin(GPIOD, GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14, GPIO_PIN_RESET);

  if (gGateIndex == 0U)
  {
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_12, GPIO_PIN_SET);
  }
  else if (gGateIndex == 1U)
  {
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_13, GPIO_PIN_SET);
  }
  else
  {
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_14, GPIO_PIN_SET);
  }
}

static void ApplyGateSelection(uint8_t gateIndex)
{
  if (gateIndex >= GATE_TIME_COUNT)
  {
    return;
  }

  gGateIndex = gateIndex;
  ResetMeasurementWindowState(HAL_GetTick());
  UpdateGateLedLegend();
}

static void HandleGateButton(uint32_t nowMs)
{
  uint8_t rawState = 0U;
  char line[40];

  rawState = (HAL_GPIO_ReadPin(GATE_BUTTON_PORT, GATE_BUTTON_PIN) == GPIO_PIN_SET) ? 1U : 0U;

  if (rawState != gButtonRawState)
  {
    gButtonRawState = rawState;
    gButtonDebounceTick = nowMs;
  }

  if ((uint32_t)(nowMs - gButtonDebounceTick) < GATE_BUTTON_DEBOUNCE_MS)
  {
    return;
  }

  if (rawState == gButtonStableState)
  {
    return;
  }

  gButtonStableState = rawState;

  if (gButtonStableState == (uint8_t)GATE_BUTTON_PRESSED)
  {
    ApplyGateSelection((uint8_t)((gGateIndex + 1U) % GATE_TIME_COUNT));
    (void)snprintf(line, sizeof(line), "[BTN] gate=%s\r\n", kGateTimeLabel[gGateIndex]);
    SendTerminalText(line);
  }
}

static void SendTerminalText(const char *text)
{
  const uint8_t *cursor = NULL;
  size_t remaining = 0U;

  if (text == NULL)
  {
    return;
  }

  cursor = (const uint8_t *)text;
  remaining = strlen(text);

  while (remaining > 0U)
  {
    uint16_t chunkLen = (remaining > CUSTOM_HID_REPORT_SIZE) ? CUSTOM_HID_REPORT_SIZE : (uint16_t)remaining;

    if (QueueUsbChunk(cursor, chunkLen) == 0U)
    {
      break;
    }

    cursor += chunkLen;
    remaining -= chunkLen;
  }

  PumpUsbTxQueue();
}

static uint8_t QueueUsbChunk(const uint8_t *data, uint16_t len)
{
  if ((data == NULL) || (len == 0U) || (len > CUSTOM_HID_REPORT_SIZE))
  {
    return 0U;
  }

  if (gTxCount >= TX_QUEUE_DEPTH)
  {
    gTxDropCount++;
    return 0U;
  }

  gTxQueue[gTxTail].len = len;
  (void)memcpy(gTxQueue[gTxTail].payload, data, len);
  gTxTail = (uint8_t)((gTxTail + 1U) % TX_QUEUE_DEPTH);
  gTxCount++;

  return 1U;
}

static void PumpUsbTxQueue(void)
{
  while (gTxCount > 0U)
  {
    uint8_t status = CDC_Transmit_FS(gTxQueue[gTxHead].payload, gTxQueue[gTxHead].len);

    if (status == (uint8_t)USBD_OK)
    {
      gTxHead = (uint8_t)((gTxHead + 1U) % TX_QUEUE_DEPTH);
      gTxCount--;
      continue;
    }

    if (status == (uint8_t)USBD_BUSY)
    {
      gUsbBusyCount++;
      break;
    }

    /* Drop the oldest packet on hard failure to avoid permanent queue lockup. */
    gTxDropCount++;
    gTxHead = (uint8_t)((gTxHead + 1U) % TX_QUEUE_DEPTH);
    gTxCount--;
  }
}

static void EmitGuiSample(uint8_t oneShotTag)
{
  char line[96];

  (void)snprintf(line,
                 sizeof(line),
                 "@%c,%lu,%lu,%lu,%u\r\n",
                 (oneShotTag != 0U) ? 'T' : 'S',
                 (unsigned long)gSampleSequence++,
                 (unsigned long)gLastMeasurementTick,
                 (unsigned long)gMeasuredFrequencyHz,
                 (unsigned int)gGateIndex);
  SendTerminalText(line);
}

static void ProcessGuiStreamOutput(void)
{
  if (gMeasurementUpdated == 0U)
  {
    return;
  }

  if (gOneShotArmed != 0U)
  {
    EmitGuiSample(1U);
    gOneShotArmed = 0U;
    gMeasurementUpdated = 0U;
    return;
  }

  if (gStreamEnabled != 0U)
  {
    EmitGuiSample(0U);
  }

  gMeasurementUpdated = 0U;
}

static void ToLowerInPlace(char *text)
{
  size_t i = 0U;

  while (text[i] != '\0')
  {
    text[i] = (char)tolower((unsigned char)text[i]);
    i++;
  }
}

static void TrimInPlace(char *text)
{
  size_t start = 0U;
  size_t end = strlen(text);
  size_t i = 0U;

  while ((text[start] != '\0') && isspace((unsigned char)text[start]))
  {
    start++;
  }

  while ((end > start) && isspace((unsigned char)text[end - 1U]))
  {
    end--;
  }

  if (start > 0U)
  {
    for (i = 0U; (start + i) < end; i++)
    {
      text[i] = text[start + i];
    }
    text[i] = '\0';
  }
  else
  {
    text[end] = '\0';
  }
}

static void PrintStartupBanner(void)
{
  char line[140];

  (void)snprintf(line,
                 sizeof(line),
                 "\r\nGate HID ready. g0.1 | g1 | g10 | PB7 short-press cycles gate | stream on/off | trig one | mode auto\r\n");
  SendTerminalText(line);
}

static void HandlePcCommand(void)
{
  char cmd[64];
  char line[160];
  const char *clockMode = NULL;

  if (CDC_ReadLine(cmd, sizeof(cmd)) == 0U)
  {
    return;
  }

  TrimInPlace(cmd);
  ToLowerInPlace(cmd);

  if ((strcmp(cmd, "g0.1") == 0) || (strcmp(cmd, "gate 0.1") == 0) || (strcmp(cmd, "gate=0.1") == 0) ||
      (strcmp(cmd, "gate 0.1s") == 0) || (strcmp(cmd, "gate=0.1s") == 0))
  {
    ApplyGateSelection(0U);
    SendTerminalText("[PC] gate=0.1s\r\n");
  }
  else if ((strcmp(cmd, "g1") == 0) || (strcmp(cmd, "gate 1") == 0) || (strcmp(cmd, "gate=1") == 0) ||
           (strcmp(cmd, "gate 1s") == 0) || (strcmp(cmd, "gate=1s") == 0))
  {
    ApplyGateSelection(1U);
    SendTerminalText("[PC] gate=1s\r\n");
  }
  else if ((strcmp(cmd, "g10") == 0) || (strcmp(cmd, "gate 10") == 0) || (strcmp(cmd, "gate=10") == 0) ||
           (strcmp(cmd, "gate 10s") == 0) || (strcmp(cmd, "gate=10s") == 0))
  {
    ApplyGateSelection(2U);
    SendTerminalText("[PC] gate=10s\r\n");
  }
  else if ((strcmp(cmd, "stream on") == 0) || (strcmp(cmd, "stream 1") == 0) || (strcmp(cmd, "stream=1") == 0))
  {
    gStreamEnabled = 1U;
    SendTerminalText("[PC] stream=on\r\n");
  }
  else if ((strcmp(cmd, "stream off") == 0) || (strcmp(cmd, "stream 0") == 0) || (strcmp(cmd, "stream=0") == 0))
  {
    gStreamEnabled = 0U;
    SendTerminalText("[PC] stream=off\r\n");
  }
  else if ((strcmp(cmd, "trig one") == 0) || (strcmp(cmd, "trigger one") == 0) ||
           (strcmp(cmd, "oneshot") == 0) || (strcmp(cmd, "one-shot") == 0))
  {
    gOneShotArmed = 1U;
    SendTerminalText("[PC] one-shot=armed\r\n");
  }
  else if ((strcmp(cmd, "trig cancel") == 0) || (strcmp(cmd, "trigger cancel") == 0))
  {
    gOneShotArmed = 0U;
    SendTerminalText("[PC] one-shot=cancelled\r\n");
  }
  else if ((strcmp(cmd, "mode auto") == 0) || (strcmp(cmd, "mode=auto") == 0))
  {
    gAutoSwitchEnabled = 1U;
    gAutoDividerScore = 0U;
    gAutoDirectScore = 0U;
    gLastAutoEvalTick = HAL_GetTick();
    gLastTim4UpdateCount = gTim4UpdateCount;
    SendTerminalText("[PC] mode=auto\r\n");
  }
  else if ((strcmp(cmd, "mode direct") == 0) || (strcmp(cmd, "mode=direct") == 0))
  {
    gAutoSwitchEnabled = 0U;
    if (TIM2_SetClockPath(TIM2_CLOCK_PATH_DIRECT) == HAL_OK)
    {
      SendTerminalText("[PC] mode=direct\r\n");
    }
    else
    {
      SendTerminalText("[WARN] mode direct failed\r\n");
    }
  }
  else if ((strcmp(cmd, "mode divider") == 0) || (strcmp(cmd, "mode=divider") == 0))
  {
    gAutoSwitchEnabled = 0U;
    if ((gAutoSwitchReady == 0U) || (TIM2_SetClockPath(TIM2_CLOCK_PATH_DIVIDER) != HAL_OK))
    {
      SendTerminalText("[WARN] mode divider unavailable\r\n");
    }
    else
    {
      SendTerminalText("[PC] mode=divider\r\n");
    }
  }
  else if (strcmp(cmd, "status") == 0)
  {
    clockMode = (gTim2ClockPath == TIM2_CLOCK_PATH_DIVIDER) ? "div" : "dir";
    (void)snprintf(line,
                   sizeof(line),
                   "[S]f=%lu g=%s s=%lu i=%lu b=%lu q=%lu st=%u trig=%u m=%s a=%u sw=%lu\r\n",
                   (unsigned long)gMeasuredFrequencyHz,
                   kGateTimeLabel[gGateIndex],
                   (unsigned long)gMeasurementCount,
                   (unsigned long)gInvalidWindowCount,
                   (unsigned long)gUsbBusyCount,
                   (unsigned long)gTxDropCount,
                   (unsigned int)gStreamEnabled,
                   (unsigned int)gOneShotArmed,
                   clockMode,
                   (unsigned int)gAutoSwitchEnabled,
                   (unsigned long)gClockSwitchCount);
    SendTerminalText(line);
  }
  else if ((strcmp(cmd, "help") == 0) || (strcmp(cmd, "?") == 0))
  {
    SendTerminalText("Commands: g0.1 | g1 | g10 | stream on/off | trig one | mode auto/direct/divider | status | help\r\n");
  }
  else if (cmd[0] != '\0')
  {
    (void)snprintf(line, sizeof(line), "Unknown: %.32s\r\n", cmd);
    SendTerminalText(line);
  }
}

static void RunMeasurementWindow(uint32_t nowMs)
{
  uint32_t gateMs = kGateTimeMs[gGateIndex];
  uint32_t dutCount = 0U;
  uint32_t refCount = 0U;
  uint32_t deltaDut = 0U;
  uint32_t deltaRef = 0U;
  uint64_t numerator = 0ULL;

  if ((uint32_t)(nowMs - gLastSampleTick) < gateMs)
  {
    return;
  }

  dutCount = __HAL_TIM_GET_COUNTER(&htim2);
  refCount = __HAL_TIM_GET_COUNTER(&htim5);

  deltaDut = dutCount - gPrevDutCount;
  deltaRef = refCount - gPrevRefCount;

  gPrevDutCount = dutCount;
  gPrevRefCount = refCount;
  gLastSampleTick = nowMs;

  if ((deltaRef == 0U) || (gRefTimerHz == 0U))
  {
    gInvalidWindowCount++;
    return;
  }

  numerator = ((uint64_t)deltaDut * (uint64_t)gRefTimerHz) + ((uint64_t)deltaRef / 2ULL);
  gMeasuredFrequencyHz = (uint32_t)(numerator / (uint64_t)deltaRef);
  gMeasurementCount++;
  gLastMeasurementTick = nowMs;
  gMeasurementUpdated = 1U;
}

static void ReportMeasurement(uint32_t nowMs)
{
  char line[128];

  if (gStreamEnabled != 0U)
  {
    return;
  }

  if ((uint32_t)(nowMs - gLastReportTick) < 1000U)
  {
    return;
  }

  gLastReportTick = nowMs;

  (void)snprintf(line,
                 sizeof(line),
                 "f=%lu g=%s s=%lu i=%lu b=%lu\r\n",
                 (unsigned long)gMeasuredFrequencyHz,
                 kGateTimeLabel[gGateIndex],
                 (unsigned long)gMeasurementCount,
                 (unsigned long)gInvalidWindowCount,
                 (unsigned long)gUsbBusyCount);
  SendTerminalText(line);
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_TIM2_Init();
  MX_TIM4_Init();
  MX_TIM5_Init();
  MX_USB_DEVICE_Init();
  /* USER CODE BEGIN 2 */
  if (TIM2_ConfigExternalClock() != HAL_OK)
  {
    gMeasurementReady = 0U;
  }

  if (HAL_TIM_Base_Start(&htim2) != HAL_OK)
  {
    gMeasurementReady = 0U;
  }

  if (HAL_TIM_Base_Start_IT(&htim4) == HAL_OK)
  {
    gAutoSwitchReady = 1U;
    gLastTim4UpdateCount = 0U;
    gLastAutoEvalTick = HAL_GetTick();
  }
  else
  {
    gAutoSwitchReady = 0U;
    SendTerminalText("\r\n[WARN] TIM4 divider path unavailable; auto-switch disabled.\r\n");
  }

  if (HAL_TIM_Base_Start(&htim5) != HAL_OK)
  {
    gMeasurementReady = 0U;
  }

  if (gMeasurementReady != 0U)
  {
    gRefTimerHz = REF_INPUT_HZ;
    ApplyGateSelection(1U);
  }
  else
  {
    gRefTimerHz = 0U;
    SendTerminalText("\r\n[WARN] Timer init failed; HID control only.\r\n");
  }

  gButtonRawState = (HAL_GPIO_ReadPin(GATE_BUTTON_PORT, GATE_BUTTON_PIN) == GPIO_PIN_SET) ? 1U : 0U;
  gButtonStableState = gButtonRawState;
  gButtonDebounceTick = HAL_GetTick();

  gLastReportTick = HAL_GetTick();
  PrintStartupBanner();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    uint32_t nowMs = HAL_GetTick();

    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    HandleGateButton(nowMs);
    HandlePcCommand();
    PumpUsbTxQueue();

    if (gMeasurementReady != 0U)
    {
      UpdateTim2ClockAutoMode(nowMs);
      RunMeasurementWindow(nowMs);
      ProcessGuiStreamOutput();
      ReportMeasurement(nowMs);
    }
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 96;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_3) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief TIM2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM2_Init(void)
{

  /* USER CODE BEGIN TIM2_Init 0 */

  /* USER CODE END TIM2_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM2_Init 1 */

  /* USER CODE END TIM2_Init 1 */
  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 0;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 4294967295;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_PWM_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_OC2REF;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_ENABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 2147483647;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM2_Init 2 */

  /* USER CODE END TIM2_Init 2 */

}

/**
  * @brief TIM4 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM4_Init(void)
{

  /* USER CODE BEGIN TIM4_Init 0 */

  /* USER CODE END TIM4_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM4_Init 1 */

  /* USER CODE END TIM4_Init 1 */
  htim4.Instance = TIM4;
  htim4.Init.Prescaler = 0;
  htim4.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim4.Init.Period = 19999;
  htim4.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_TI1;
  sClockSourceConfig.ClockPolarity = TIM_CLOCKPOLARITY_NONINVERTED;
  sClockSourceConfig.ClockPrescaler = TIM_CLOCKPRESCALER_DIV1;
  sClockSourceConfig.ClockFilter = 0;
  if (HAL_TIM_ConfigClockSource(&htim4, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim4, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM4_Init 2 */

  /* USER CODE END TIM4_Init 2 */
  HAL_TIM_MspPostInit(&htim4);

}

/**
  * @brief TIM5 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM5_Init(void)
{

  /* USER CODE BEGIN TIM5_Init 0 */

  /* USER CODE END TIM5_Init 0 */

  TIM_SlaveConfigTypeDef sSlaveConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM5_Init 1 */

  /* USER CODE END TIM5_Init 1 */
  htim5.Instance = TIM5;
  htim5.Init.Prescaler = 0;
  htim5.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim5.Init.Period = 4294967295;
  htim5.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim5.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim5) != HAL_OK)
  {
    Error_Handler();
  }
  sSlaveConfig.SlaveMode = TIM_SLAVEMODE_EXTERNAL1;
  sSlaveConfig.InputTrigger = TIM_TS_TI2FP2;
  sSlaveConfig.TriggerPolarity = TIM_TRIGGERPOLARITY_RISING;
  sSlaveConfig.TriggerFilter = 0;
  if (HAL_TIM_SlaveConfigSynchro(&htim5, &sSlaveConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim5, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM5_Init 2 */

  /* USER CODE END TIM5_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOD, GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15, GPIO_PIN_RESET);

  /*Configure GPIO pin : PA0 */
  GPIO_InitStruct.Pin = GPIO_PIN_0;
  GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pin : PB7 */
  GPIO_InitStruct.Pin = GPIO_PIN_7;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /*Configure GPIO pins : PD12 PD13 PD14 PD15 */
  GPIO_InitStruct.Pin = GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOD, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */
  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM4)
  {
    gTim4UpdateCount++;
  }
}

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
