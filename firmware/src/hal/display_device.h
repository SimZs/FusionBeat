#pragma once

#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_DISPLAY_AXS15231B)
#include "hal/axs15231b_display.h"
namespace hal { using DisplayDevice = Axs15231bDisplay; }
#elif defined(FUSIONBEAT_DISPLAY_NV3041A)
#include "hal/nv3041a_display.h"
namespace hal { using DisplayDevice = Nv3041aDisplay; }
#elif defined(FUSIONBEAT_DISPLAY_SSD1322)
#include "hal/ssd1322_display.h"
namespace hal { using DisplayDevice = Ssd1322Display; }


#else
#include "hal/spi_tft_display.h"
namespace hal { using DisplayDevice = SpiTftDisplay; }
#endif

