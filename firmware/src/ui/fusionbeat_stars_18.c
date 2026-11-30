/*******************************************************************************
 * Source: LVGL's scripts/generators/built_in_font/DejaVuSans.ttf.
 * Rasterized with lv_font_conv 1.5.3. See DEJAVU-LICENSE.txt.
 * FusionBeatStars.ttf scales only the inner contour of U+2606 to 65%
 * around (918, 655) in font units, rounding each coordinate to the nearest integer.
 * Size: 18 px
 * Bpp: 4
 * Opts: --font FusionBeatStars.ttf -r 0x2605-0x2606 --size 18 --bpp 4 --format lvgl --no-compress --no-kerning --lv-include lvgl.h -o fusionbeat_stars_18.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl.h"
#endif

#ifndef FUSIONBEAT_STARS_18
#define FUSIONBEAT_STARS_18 1
#endif

#if FUSIONBEAT_STARS_18

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+2605 "★" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x13, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x69, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xce, 0x0, 0x0, 0x0, 0x0, 0x0, 0x1, 0xff,
    0x30, 0x0, 0x0, 0x0, 0x0, 0x6, 0xff, 0x80,
    0x0, 0x0, 0x3e, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xe5, 0x1, 0xaf, 0xff, 0xff, 0xff, 0xfc, 0x10,
    0x0, 0x6, 0xff, 0xff, 0xff, 0x80, 0x0, 0x0,
    0x0, 0xbf, 0xff, 0xfd, 0x0, 0x0, 0x0, 0x0,
    0xff, 0xff, 0xff, 0x20, 0x0, 0x0, 0x5, 0xff,
    0x64, 0xef, 0x80, 0x0, 0x0, 0xb, 0xd2, 0x0,
    0x1b, 0xd0, 0x0, 0x0, 0x8, 0x0, 0x0, 0x0,
    0x72, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0,

    /* U+2606 "☆" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x13, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x69, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xce, 0x0, 0x0, 0x0, 0x0, 0x0, 0x1, 0xff,
    0x30, 0x0, 0x0, 0x0, 0x0, 0x6, 0xca, 0x80,
    0x0, 0x0, 0x3e, 0xff, 0xff, 0x74, 0xff, 0xff,
    0xe5, 0x1, 0xae, 0x41, 0x0, 0x13, 0xdc, 0x10,
    0x0, 0x6, 0xf6, 0x0, 0x5f, 0x80, 0x0, 0x0,
    0x0, 0xb7, 0x11, 0x5d, 0x0, 0x0, 0x0, 0x0,
    0xf6, 0xee, 0x5f, 0x20, 0x0, 0x0, 0x5, 0xff,
    0x64, 0xef, 0x80, 0x0, 0x0, 0xb, 0xd2, 0x0,
    0x1b, 0xd0, 0x0, 0x0, 0x8, 0x0, 0x0, 0x0,
    0x72, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 258, .box_w = 14, .box_h = 15, .ofs_x = 1, .ofs_y = -1},
    {.bitmap_index = 105, .adv_w = 258, .box_w = 14, .box_h = 15, .ofs_x = 1, .ofs_y = -1}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/



/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 9733, .range_length = 2, .glyph_id_start = 1,
        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY
    }
};



/*--------------------
 *  ALL CUSTOM DATA
 *--------------------*/

#if LVGL_VERSION_MAJOR == 8
/*Store all the custom data of the font*/
static  lv_font_fmt_txt_glyph_cache_t cache;
#endif

#if LVGL_VERSION_MAJOR >= 8
static const lv_font_fmt_txt_dsc_t font_dsc = {
#else
static lv_font_fmt_txt_dsc_t font_dsc = {
#endif
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = NULL,
    .kern_scale = 0,
    .cmap_num = 1,
    .bpp = 4,
    .kern_classes = 0,
    .bitmap_format = 0,
#if LVGL_VERSION_MAJOR == 8
    .cache = &cache
#endif
};



/*-----------------
 *  PUBLIC FONT
 *----------------*/

/*Initialize a public general font descriptor*/
#if LVGL_VERSION_MAJOR >= 8
const lv_font_t fusionbeat_stars_18 = {
#else
lv_font_t fusionbeat_stars_18 = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 15,          /*The maximum line height required by the font*/
    .base_line = 1,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -1,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if FUSIONBEAT_STARS_18*/

