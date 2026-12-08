/* uicolor: the terminal UI's fixed colours (coolterm's palette plus the meaning colours). */
#ifndef TB_UICOLOR_H
#define TB_UICOLOR_H

#include "term.h"

#define TB_C_DIM ((tb_rgb){70, 60, 100})
#define TB_C_TEXT ((tb_rgb){200, 190, 230})
#define TB_C_ACCENT ((tb_rgb){190, 120, 255})
#define TB_C_REC ((tb_rgb){255, 74, 54})    /* recording, what goes into the file */
#define TB_C_HEARD ((tb_rgb){111, 143, 196}) /* only heard, not recorded */
#define TB_C_LIMITER ((tb_rgb){240, 140, 25})
#define TB_C_CLIP ((tb_rgb){255, 90, 74})
#define TB_C_GREY ((tb_rgb){90, 85, 110}) /* a muted channel */
#define TB_C_FOCUS ((tb_rgb){235, 215, 255}) /* the border of the panel that has focus */
#define TB_C_WHITE ((tb_rgb){255, 255, 255})

#endif
