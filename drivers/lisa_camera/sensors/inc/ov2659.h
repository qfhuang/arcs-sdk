/*
 * OV2659 camera sensor driver.
 */
#ifndef __OV2659_H__
#define __OV2659_H__

#include "sensor.h"

/**
 * @brief Detect sensor pid.
 *
 * @param slv_addr SCCB address
 * @param id Detection result
 * @return
 *     0:       Can't detect this sensor
 *     Nonzero: This sensor has been detected
 */
int ov2659_detect(int slv_addr, sensor_id_t *id);

/**
 * @brief Initialize sensor function pointers.
 *
 * @param sensor pointer of sensor
 * @return
 *      Always 0
 */
int ov2659_init(sensor_t *sensor);

#endif // __OV2659_H__
