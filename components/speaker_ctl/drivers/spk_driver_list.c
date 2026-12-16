/*
 * spk_driver_list: the drivers the registry chooses from, in matching order
 * (more specific first). See docs/SPEAKER_PROTOCOL.md, "Adding a model".
 */

#include "../spk_driver.h"

extern const spk_driver_t spk_drv_soundcore;
extern const spk_driver_t spk_drv_soundcore_boom;
extern const spk_driver_t spk_drv_soundcore_earbuds;
extern const spk_driver_t spk_drv_soundcore_sum;

const spk_driver_t *const spk_drivers[] = {
    &spk_drv_soundcore,
    &spk_drv_soundcore_boom,       /* before the earbuds: its exact probe rule is tried first */
    &spk_drv_soundcore_earbuds,
    &spk_drv_soundcore_sum,
};

const size_t spk_drivers_n = sizeof(spk_drivers) / sizeof(spk_drivers[0]);
