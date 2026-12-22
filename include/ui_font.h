/* PSXGPT - custom 6x8 mixed-case 4bpp bitmap font uploaded to PS1 VRAM.
 *
 * Texture page at VRAM (320, 0), CLUT at VRAM (320, 64).
 * Uses SPRT_8 with RGB modulation (128,128,128 = crisp white) so any text
 * color is free. Call ui_font_finish_ot() once per frame on the text OT slot
 * right before present() so a single DR_TPAGE covers all glyphs.
 */

#ifndef PSXGPT_UI_FONT_H
#define PSXGPT_UI_FONT_H

#include <stdint.h>

#define UI_FONT_ADV_X 6
#define UI_FONT_ADV_Y 9

void ui_font_init(void);

uint8_t *ui_font_draw(uint32_t *ot_slot, uint8_t *prim, uint8_t *prim_end,
                      int x, int y, uint8_t r, uint8_t g, uint8_t b,
                      const char *text);

uint8_t *ui_font_finish_ot(uint32_t *ot_slot, uint8_t *prim, uint8_t *prim_end);

#endif
