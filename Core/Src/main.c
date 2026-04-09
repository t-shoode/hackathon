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

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define GATE_TIME_COUNT     3U
#define BUTTON_DEBOUNCE_MS  50U
#define BUTTON_DEBUG_LED_MS 120U
#define REF_INPUT_HZ        10000000U

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
TIM_HandleTypeDef htim2;
TIM_HandleTypeDef htim4;
TIM_HandleTypeDef htim5;

/* USER CODE BEGIN PV */
static const uint32_t kGateTimeMs[GATE_TIME_COUNT] = {100U, 1000U, 10000U};
static const char *kGateTimeLabel[GATE_TIME_COUNT] = {"0.1s", "1s", "10s"};

static volatile uint8_t gButtonPressedEvent = 0U;
static volatile uint8_t gButtonEdgePending = 0U;
static uint8_t gGateIndex = 1U;
static volatile GPIO_PinState gButtonRawState = GPIO_PIN_RESET;
static volatile GPIO_PinState gButtonCandidateState = GPIO_PIN_RESET;
static GPIO_PinState gButtonStableState = GPIO_PIN_RESET;
static GPIO_PinState gButtonReleasedState = GPIO_PIN_RESET;
static volatile uint32_t gButtonEdgeTick = 0U;
static volatile uint32_t gButtonIrqCount = 0U;
static uint8_t gButtonDebugLedOn = 0U;
static uint32_t gButtonDebugLedTick = 0U;
static uint32_t gLastSampleTick = 0U;
static uint32_t gLastReportTick = 0U;
static uint32_t gPrevDutCount = 0U;
static uint32_t gPrevRefCount = 0U;
static uint32_t gRefTimerHz = 0U;
static uint32_t gMeasuredFrequencyHz = 0U;
static uint32_t gMeasurementCount = 0U;
static uint32_t gInvalidWindowCount = 0U;
static uint32_t gUsbBusyCount = 0U;
static uint8_t gMeasurementReady = 1U;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_TIM2_Init(void);
static void MX_TIM4_Init(void);
static void MX_TIM5_Init(void);
/* USER CODE BEGIN PFP */
static HAL_StatusTypeDef TIM2_ConfigExternalClock(void);
static void ApplyGateSelection(uint8_t gateIndex);
static void UpdateGateLedLegend(void);
static void ProcessButtonDebounce(uint32_t nowMs);
static void UpdateButtonDebugLed(uint32_t nowMs);
static void HandleButtonGateChange(void);
static void HandlePcCommand(void);
static void RunMeasurementWindow(uint32_t nowMs);
static void ReportMeasurement(uint32_t nowMs);
static void SendTerminalText(const char *text);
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
  gLastSampleTick = HAL_GetTick();
  gPrevDutCount = __HAL_TIM_GET_COUNTER(&htim2);
  gPrevRefCount = __HAL_TIM_GET_COUNTER(&htim5);
  UpdateGateLedLegend();
}

static void SendTerminalText(const char *text)
{
  if (text == NULL)
  {
    return;
  }

  if (CDC_Transmit_FS((uint8_t *)text, (uint16_t)strlen(text)) == USBD_BUSY)
  {
    gUsbBusyCount++;
  }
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
  char line[160];

  (void)snprintf(line,
                 sizeof(line),
                 "\r\nReciprocal counter ready. ref=%lu Hz, DUT=PA5\r\n",
                 (unsigned long)gRefTimerHz);
  SendTerminalText(line);
  SendTerminalText("USER USB commands: g0.1 | g1 | g10 | gate 0.1 | gate 1 | gate 10 | status | help\r\n");
  SendTerminalText("LED legend: PD12=0.1s PD13=1s PD14=10s.\r\n");
}

static void ProcessButtonDebounce(uint32_t nowMs)
{
  GPIO_PinState sampledState = GPIO_PIN_RESET;

  if (gButtonEdgePending == 0U)
  {
    return;
  }

  if ((uint32_t)(nowMs - gButtonEdgeTick) < BUTTON_DEBOUNCE_MS)
  {
    return;
  }

  sampledState = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_0);
  gButtonRawState = sampledState;

  if (sampledState != gButtonCandidateState)
  {
    gButtonCandidateState = sampledState;
    gButtonEdgeTick = nowMs;
    return;
  }

  gButtonEdgePending = 0U;
  if (sampledState == gButtonStableState)
  {
    return;
  }

  gButtonStableState = sampledState;
  if (gButtonStableState != gButtonReleasedState)
  {
    gButtonPressedEvent = 1U;
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_15, GPIO_PIN_SET);
    gButtonDebugLedOn = 1U;
    gButtonDebugLedTick = nowMs;
  }
}

static void UpdateButtonDebugLed(uint32_t nowMs)
{
  if (gButtonDebugLedOn == 0U)
  {
    return;
  }

  if ((uint32_t)(nowMs - gButtonDebugLedTick) >= BUTTON_DEBUG_LED_MS)
  {
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_15, GPIO_PIN_RESET);
    gButtonDebugLedOn = 0U;
  }
}

static void HandleButtonGateChange(void)
{
  uint8_t nextGate = 0U;

  if (gButtonPressedEvent == 0U)
  {
    return;
  }

  gButtonPressedEvent = 0U;
  nextGate = (uint8_t)(gGateIndex + 1U);
  if (nextGate >= GATE_TIME_COUNT)
  {
    nextGate = 0U;
  }

  ApplyGateSelection(nextGate);
}

static void HandlePcCommand(void)
{
  char cmd[64];
  char line[128];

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
  else if (strcmp(cmd, "status") == 0)
  {
    (void)snprintf(line,
                   sizeof(line),
                   "[STATUS] f=%lu Hz gate=%s samples=%lu invalid=%lu busy=%lu\r\n",
                   (unsigned long)gMeasuredFrequencyHz,
                   kGateTimeLabel[gGateIndex],
                   (unsigned long)gMeasurementCount,
                   (unsigned long)gInvalidWindowCount,
                   (unsigned long)gUsbBusyCount);
    SendTerminalText(line);
  }
  else if ((strcmp(cmd, "help") == 0) || (strcmp(cmd, "?") == 0))
  {
    SendTerminalText("Commands: g0.1 | g1 | g10 | gate 0.1 | gate 1 | gate 10 | status | help\r\n");
  }
  else if (cmd[0] != '\0')
  {
    (void)snprintf(line, sizeof(line), "Unknown command: %s\r\n", cmd);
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
}

static void ReportMeasurement(uint32_t nowMs)
{
  char line[128];

  if ((uint32_t)(nowMs - gLastReportTick) < 1000U)
  {
    return;
  }

  gLastReportTick = nowMs;

  (void)snprintf(line,
                 sizeof(line),
                 "f=%lu Hz gate=%s samples=%lu invalid=%lu busy=%lu\r\n",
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
    SendTerminalText("\r\n[WARN] Measurement timers failed init. USB console only.\r\n");
  }

  gButtonRawState = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_0);
  gButtonCandidateState = gButtonRawState;
  gButtonStableState = gButtonRawState;
  gButtonReleasedState = gButtonRawState;
  gButtonEdgeTick = HAL_GetTick();
  gButtonEdgePending = 0U;
  gButtonPressedEvent = 0U;
  gButtonIrqCount = 0U;
  gButtonDebugLedOn = 0U;
  HAL_GPIO_WritePin(GPIOD, GPIO_PIN_15, GPIO_PIN_RESET);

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
    ProcessButtonDebounce(nowMs);
    UpdateButtonDebugLed(nowMs);
    HandlePcCommand();

    if (gMeasurementReady != 0U)
    {
      HandleButtonGateChange();
      RunMeasurementWindow(nowMs);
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
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM4_Init 1 */

  /* USER CODE END TIM4_Init 1 */
  htim4.Instance = TIM4;
  htim4.Init.Prescaler = 9599;
  htim4.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim4.Init.Period = 199;
  htim4.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim4, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim4, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 100;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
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
  GPIO_InitStruct.Mode = GPIO_MODE_IT_RISING_FALLING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pins : PD12 PD13 PD14 PD15 */
  GPIO_InitStruct.Pin = GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOD, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */
  HAL_NVIC_SetPriority(EXTI0_IRQn, 0, 0);
  HAL_NVIC_EnableIRQ(EXTI0_IRQn);
  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  if (GPIO_Pin != GPIO_PIN_0)
  {
    return;
  }

  gButtonIrqCount++;
  gButtonRawState = HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_0);
  gButtonCandidateState = gButtonRawState;
  gButtonEdgeTick = HAL_GetTick();
  gButtonEdgePending = 1U;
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
