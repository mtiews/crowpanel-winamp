/* Media keys of USB speakers (HID consumer control), internal to usb_audio */
#pragma once

#include "esp_err.h"
#include "usb_audio.h"

/** Install the HID driver; USB host must be installed. */
esp_err_t usb_keys_init(int core, int priority);
