#pragma once

#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_TOUCH_AXS15231B)
#include "hal/axs15231b_touch.h"
namespace hal { using TouchDevice = Axs15231bTouch; }
#elif defined(FUSIONBEAT_TOUCH_FT6X36)
#include "hal/ft6x36_touch.h"
namespace hal { using TouchDevice = Ft6x36Touch; }
#elif defined(FUSIONBEAT_TOUCH_XPT2046)
#include "hal/xpt2046_touch.h"
namespace hal { using TouchDevice = Xpt2046Touch; }
#elif defined(FUSIONBEAT_TOUCH_GT911)
#include "hal/gt911_touch.h"
namespace hal { using TouchDevice = Gt911Touch; }
#endif
