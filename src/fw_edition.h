#ifndef __FW_EDITION_H__
#define __FW_EDITION_H__

#include "../firmware_config.h"

#define FW_IS_JX                 (FW_EDITION != 0)
#define FW_IS_COMMUNITY          (FW_EDITION == 0)

#define FW_EDITION_TAG           (FW_IS_COMMUNITY ? "sq" : "jx")

#define FW_EDITION_NAME          (FW_IS_COMMUNITY ? "社区版" : "江夏版")

#define FW_EDITION_SOURCE        (FW_IS_COMMUNITY ? "板载电池" : "宿舍电量")

#endif
