/*
 * RepTrap board definition (Openthing 2, ESP32-S3-WROOM-1).
 * Pin mapping verified against pcb/rep-trap-pcb.kicad_pcb.
 */
#pragma once

#include "driver/gpio.h"

#define BOARD_TOF_COUNT 4

/* I2C bus shared by the four VL53L4CD (2.2k pull-ups on the PCB) */
#define BOARD_I2C_PORT 0
#define BOARD_I2C_SDA GPIO_NUM_38
#define BOARD_I2C_SCL GPIO_NUM_48
#define BOARD_I2C_HZ 400000

/* VL53L4CD 1..4: XSHUT (10k pull-up), GPIO1/INT (open drain, active low, 10k pull-up) */
#define BOARD_TOF_XSHUT_PINS {GPIO_NUM_47, GPIO_NUM_17, GPIO_NUM_5, GPIO_NUM_8}
#define BOARD_TOF_INT_PINS {GPIO_NUM_21, GPIO_NUM_18, GPIO_NUM_6, GPIO_NUM_7}
/* 7-bit I2C addresses assigned at start-up (default address is 0x29) */
#define BOARD_TOF_ADDRS {0x14, 0x1E, 0x28, 0x32}
/* Per-sensor offset in percent of the inter-measurement period, so that the free running
 * sensors drift past each other instead of pulsing in sync (mutual interference).
 * At 100 ms: 100 / 103 / 107 / 109 ms. */
#define BOARD_TOF_IM_OFFSET_PCT {0, 3, 7, 9}
/* Geometry for the live view: sensors 1..4 in one straight row, 40 mm apart (x = 89.4 / 129.4 /
 * 169.4 / 209.4 mm on the PCB, next to TP_XSHUT_1..4), each with an 18 degree field of view. */
#define BOARD_TOF_PITCH_MM 40
#define BOARD_TOF_FOV_DEG_X10 180

/* Camera remote via ILD213T opto coupler to 3.5 mm jack J3, active high */
#define BOARD_PIN_SHUTTER GPIO_NUM_11
#define BOARD_PIN_FOCUS GPIO_NUM_10

/* RGB LED, common anode on 3V3 -> active low */
#define BOARD_PIN_LED_R GPIO_NUM_14
#define BOARD_PIN_LED_G GPIO_NUM_13
#define BOARD_PIN_LED_B GPIO_NUM_12

/* USB VBUS via 4.7k/10k divider (high = USB connected) */
#define BOARD_PIN_VBUS GPIO_NUM_9

/* BOOT button SW1 to GND (strapping pin, only used at runtime) */
#define BOARD_PIN_BUTTON GPIO_NUM_0
