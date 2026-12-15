#include "ui.h"

#include <inttypes.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

#include "oz_font_cjk.h"
#include "oz_text.h"

#define RGB(r,g,b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xff000000u)
#define BG RGB(252,244,248)
#define PAPER RGB(255,252,254)
#define PINK RGB(245,211,227)
#define BERRY RGB(151,55,96)
#define MINT RGB(215,241,232)
#define LEAF RGB(28,122,88)
#define INK RGB(67,48,66)
#define MUTED RGB(111,91,109)
#define NAME_WIDTH 63
#define RECENT_FILES 4
#define LOG_LINES 8
/* Buffers are byte-sized for UTF-8: one cell is up to three bytes. */
#define NAME_BYTES (NAME_WIDTH * 3 + 1)
#define LOG_BYTES 200

enum Screen { Status, Selection, Scope, Format, Ids, Copying, Finished, About, Help };

/* Buttons carry both languages; button() picks one with t(). */
typedef struct {
    int x, y, w, h;
    UiAction action;
    const char *en, *zh;
} Button;
static const Button previous = {300,620,144,64,UiPrevious,"< Prev","< 上一页"};
static const Button next = {456,620,144,64,UiNext,"Next >","下一页 >"};
static const Button start = {864,504,368,88,UiStart,"Start dump [A]","开始导出 [A]"};
static const Button begin = {864,504,368,88,UiStart,"Start [Plus]","开始 [Plus]"};
static const Button back = {48,620,224,64,UiBack,"Back [B]","返回 [B]"};
static const Button cancel = {1032,574,200,72,UiBack,"Cancel [B]","取消 [B]"};
static const Button done = {944,620,288,64,UiBack,"Homebrew [B]","返回菜单 [B]"};
static const Button about_open = {1016,620,216,64,UiAbout,"About","关于"};
static const Button help_open = {780,620,220,64,UiHelp,"Guide [Y]","说明 [Y]"};
static const Button about_close = {944,620,288,64,UiBack,"Back [B]","返回 [B]"};
static const Button help_close = {944,620,288,64,UiBack,"Back [B]","返回 [B]"};

#define ROW_X 72
#define ROW_Y 196
#define ROW_W 1136
#define ROW_H 48
#define ROW_GAP 58
#define SCOPE_ROWS 4

/* The label and its description are drawn as two columns, so a translated
   label never shifts the description out of alignment. */
static const char *const scope_name[SCOPE_ROWS][2] = {
    { "BASE", "本体" },
    { "UPDATES", "更新" },
    { "DLC", "DLC" },
    { "DLC UPDATES", "DLC 更新" },
};
static const char *const scope_desc[SCOPE_ROWS][2] = {
    { "what the base title installs", "本体所安装的内容" },
    { "every installed update version", "每个已安装的更新版本" },
    { "add-on content, newest version of each", "追加内容，取各标题最新版" },
    { "patches that belong to add-on content", "属于追加内容的补丁" },
};

/* Export format, in the order OzFormat numbers them (main.c). */
#define FORMAT_ROWS 3
static const char *const format_name[FORMAT_ROWS][2] = {
    { "NUP", "NUP" },
    { "TAR", "TAR" },
    { "FOLDER", "文件夹" },
};
static const char *const format_desc[FORMAT_ROWS][2] = {
    { "one .nup: game, updates and DLC in one file", "单个 .nup：本体、更新与 DLC 一个文件" },
    { "one .tar per layer, the NSP Box layout", "每层一个 .tar（NSP Box 布局）" },
    { "extracted files, one directory per layer", "解包成文件夹，每层一个目录" },
};

static struct {
    enum Screen screen, touch_screen;
    bool active, touching;
    UiAction pressed;
    int status, selected, count;
    uint64_t id;
    uint32_t version;
    const char *stage;
    uint64_t started, now, drawn, bytes, previous_bytes, sampled, sampled_bytes;
    double recent_rate;
    unsigned files, previous_files, recent_count, log_count;
    char heading[80], name[128], note[48], destination[128], current[NAME_BYTES];
    char recent[RECENT_FILES][NAME_BYTES];
    char messages[LOG_LINES][LOG_BYTES];
    char facts[2][64];
    int facts_warn;
    char marks[SCOPE_ROWS][16];
    bool scope[SCOPE_ROWS];
    int mark_tone[SCOPE_ROWS];
    int scope_count, scope_selected;
    int format_selected;
    char ids[12][96];
    int id_count;
} view;
static const uint16_t *font;
static uint32_t *canvas;
static unsigned pitch;

static void rect(int x, int y, int w, int h, uint32_t color)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > UI_WIDTH ? UI_WIDTH : x + w;
    int y1 = y + h > UI_HEIGHT ? UI_HEIGHT : y + h;
    for (int j = y0; j < y1; ++j)
        for (int i = x0; i < x1; ++i)
            canvas[j * pitch + i] = color;
}

static void round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    for (int row = 0; row < h; ++row) {
        int dy = row < radius ? radius - row - 1 :
                 row >= h - radius ? row - (h - radius) : 0;
        int inset = 0;
        while ((radius - inset) * (radius - inset) + dy * dy > radius * radius)
            ++inset;
        rect(x + inset, y + row, w - 2 * inset, 1, color);
    }
}

/* Minimal UTF-8 decoder: the UI only needs the code point and the length. */
static int decode(const char *s, uint32_t *cp)
{
    const unsigned char *b = (const unsigned char *)s;
    if (b[0] < 0x80) {
        *cp = b[0];
        return 1;
    }
    if ((b[0] & 0xe0) == 0xc0 && (b[1] & 0xc0) == 0x80) {
        *cp = (uint32_t)(b[0] & 0x1f) << 6 | (b[1] & 0x3f);
        return 2;
    }
    if ((b[0] & 0xf0) == 0xe0 && (b[1] & 0xc0) == 0x80 && (b[2] & 0xc0) == 0x80) {
        *cp = (uint32_t)(b[0] & 0x0f) << 12 | (uint32_t)(b[1] & 0x3f) << 6 | (b[2] & 0x3f);
        return 3;
    }
    *cp = '?';
    return 1;
}

/* Number of glyph cells a string occupies; one cell is 16x16 pixels. */
static int glyphs(const char *string)
{
    int count = 0;
    while (*string) {
        uint32_t cp;
        string += decode(string, &cp);
        ++count;
    }
    return count;
}

static void glyph(int x, int y, int scale, uint32_t cp, uint32_t color)
{
    const uint16_t *rows;
    if (cp >= 32 && cp <= 126)
        rows = font + cp * 16;
    else if ((rows = oz_cjk_rows(cp)) == NULL)
        rows = font + '?' * 16;

    for (int row = 0; row < 16; ++row)
        for (int col = 0; col < 16; ++col)
            if (rows[row] & (0x8000u >> col))
                rect(x + col * scale, y + row * scale, scale, scale, color);
}

/* max_glyphs counts cells, not bytes, so Chinese text fits the same budget. */
static void text(int x, int y, int scale, int max_glyphs, const char *string, uint32_t color)
{
    for (int n = 0; *string && n < max_glyphs; ++n) {
        uint32_t cp;
        string += decode(string, &cp);
        glyph(x + n * 16 * scale, y, scale, cp, color);
    }
}

static void button(const Button *b, uint32_t color)
{
    const char *label = t(b->en, b->zh);
    round_rect(b->x, b->y + 4, b->w, b->h, 20, PINK);
    round_rect(b->x, b->y, b->w, b->h, 20, color);
    text(b->x + (b->w - glyphs(label) * 16) / 2,
         b->y + (b->h - 16) / 2, 1, b->w / 16, label, INK);
}

/*
 * The title's icon, straight from the control data (a 1024x1024 JPEG). Kept
 * decoded in a small RGB buffer: the selected title is the only one drawn, and
 * libjpeg's DCT-domain scaling gives the 128-pixel copy the card wants without
 * ever holding the full-size bitmap.
 */
#define ICON_SIDE 256
static uint8_t icon_rgb[ICON_SIDE * ICON_SIDE * 3];
static int icon_w, icon_h;

struct icon_error {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
};

static void icon_error_exit(j_common_ptr info)
{
    struct icon_error *err = (struct icon_error *)info->err;
    longjmp(err->jump, 1);
}

static void icon_quiet(j_common_ptr info) { (void)info; }

void ui_icon(const void *jpeg, size_t size)
{
    icon_w = icon_h = 0;
    if (!jpeg || size < 16)
        return;

    struct jpeg_decompress_struct cinfo;
    struct icon_error err;
    cinfo.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = icon_error_exit;
    err.pub.output_message = icon_quiet;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&cinfo);
        icon_w = icon_h = 0;
        return;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, (const unsigned char *)jpeg, (unsigned long)size);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    /* DCT scaling: the control icon is 1024x1024 and the card shows it at 240
     * pixels, so 1/4 (256) is the copy to keep — bigger than the old 128px
     * thumbnail, small enough to hold in one buffer. */
    int denom = 1;
    while (denom < 8 && cinfo.image_width / denom > ICON_SIDE)
        denom *= 2;
    cinfo.scale_denom = denom;
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0 || w > ICON_SIDE || h > ICON_SIDE || cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = icon_rgb + (size_t)cinfo.output_scanline * (size_t)w * 3;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    icon_w = w;
    icon_h = h;
}

/* Bilinear scaling: 256 -> 240 is a mild downscale, and a nearest-neighbour
 * sample leaves visible steps on the icon's edges. */
static void icon_draw(int x, int y, int side)
{
    if (icon_w <= 0 || icon_h <= 0 || side <= 0)
        return;
    for (int dy = 0; dy < side; ++dy) {
        int py = y + dy;
        if (py < 0 || py >= UI_HEIGHT)
            continue;
        int fy = ((2 * dy + 1) * icon_h * 256) / (2 * side) - 128;
        int y0 = fy >> 8, wy = fy & 255;
        int y1 = y0 + 1;
        if (y0 < 0) { y0 = 0; wy = 0; y1 = icon_h > 1 ? 1 : 0; }
        if (y1 >= icon_h) { y1 = icon_h - 1; wy = 0; }
        const uint8_t *row0 = icon_rgb + (size_t)y0 * (size_t)icon_w * 3;
        const uint8_t *row1 = icon_rgb + (size_t)y1 * (size_t)icon_w * 3;
        for (int dx = 0; dx < side; ++dx) {
            int px = x + dx;
            if (px < 0 || px >= UI_WIDTH)
                continue;
            int fx = ((2 * dx + 1) * icon_w * 256) / (2 * side) - 128;
            int x0 = fx >> 8, wx = fx & 255;
            int x1 = x0 + 1;
            if (x0 < 0) { x0 = 0; wx = 0; x1 = icon_w > 1 ? 1 : 0; }
            if (x1 >= icon_w) { x1 = icon_w - 1; wx = 0; }
            const uint8_t *a = row0 + (size_t)x0 * 3;
            const uint8_t *b = row0 + (size_t)x1 * 3;
            const uint8_t *c = row1 + (size_t)x0 * 3;
            const uint8_t *d = row1 + (size_t)x1 * 3;
            uint8_t out[3];
            for (int k = 0; k < 3; ++k) {
                int top = a[k] * (256 - wx) + b[k] * wx;
                int bottom = c[k] * (256 - wx) + d[k] * wx;
                out[k] = (uint8_t)((top * (256 - wy) + bottom * wy) >> 16);
            }
            canvas[(size_t)py * pitch + px] = RGB(out[0], out[1], out[2]);
        }
    }
}

static void cake(void){
    round_rect(1082,110,142,12,6,PINK);
    round_rect(1092,62,122,54,12,RGB(238,183,166));
    rect(1092,84,122,10,PAPER);
    round_rect(1086,48,134,28,14,PAPER);
    round_rect(1092,60,18,26,9,PAPER);
    round_rect(1188,60,18,22,9,PAPER);
    round_rect(1142,32,22,24,11,BERRY);
    rect(1152,24,4,12,MUTED);
    round_rect(1118,91,6,9,3,INK);
    round_rect(1178,91,6,9,3,INK);
    rect(1146,101,12,3,INK);
    rect(1100,54,8,3,BERRY);
    rect(1174,59,8,3,BERRY);
    rect(1130,61,3,7,MINT);
}

/*
 * Keeps the tail of a path so the file name and extension stay visible.
 * Works on UTF-8: the cut always lands on a lead byte.
 */
static void display_name(char *out, size_t size, const char *name)
{
    size_t length = strlen(name);
    size_t start = 0;
    if (glyphs(name) > NAME_WIDTH) {
        /* Leave three cells for the leading "...". */
        int budget = NAME_WIDTH - 3;
        start = length;
        for (int kept = 0; kept < budget && start > 0; ++kept) {
            size_t i = start - 1;
            while (i > 0 && ((unsigned char)name[i] & 0xc0) == 0x80)
                --i;
            start = i;
        }
    }

    size_t used = 0;
    if (start) {
        memcpy(out, "...", 3);
        used = 3;
    }
    size_t copy = length - start;
    if (used + copy + 1 > size)
        copy = size - used - 1;
    memcpy(out + used, name + start, copy);
    out[used + copy] = 0;
}

static void metric(int x, const char *label, const char *value, const char *detail)
{
    round_rect(x,246,272,132,20,PAPER);
    text(x+20,264,1,14,label,MUTED);
    int scale = strlen(value) > 7 ? 1 : 2;
    text(x+20,298,scale,14,value,INK);
    text(x+20,348,1,15,detail,MUTED);
}

void ui_set_font(const uint16_t *data)
{
    font = data;
}

void ui_render(uint32_t *pixels, unsigned stride)
{
    canvas = pixels;
    pitch = stride;
    rect(0,0,UI_WIDTH,UI_HEIGHT,BG);
    text(48,44,2,20,"OunceCake",BERRY);
    text(352,52,1,10,APP_VERSION,MUTED);
    text(50,96,1,60,t("a little slice of your title, layer by layer",
                       "把你的游戏，一层一层切出来"),MUTED);
    round_rect(816,50,224,42,18,MINT);
    const char *tag = t("READ -> SD", "只读转存");
    text(816 + (224 - glyphs(tag) * 16) / 2, 63, 1, 14, tag, INK);
    cake();
    char value[80], detail[80];
    if (view.screen == Selection) {
        round_rect(48,152,1184,300,24,PAPER);
        snprintf(value,sizeof(value),t("TITLE %d / %d","标题 %d / %d"),view.selected+1,view.count);
        text(80,184,1,40,value,BERRY);
        /* The name is the first thing a player recognises; the id below is
           the identifier the dump is keyed on. */
        int y = 220;
        int name_glyphs = 68;
        if (icon_w > 0) {
            /* Right of the card: the title's own icon, so a list of title ids
               stops being a list of hex strings. The Prev/Next buttons live in
               the bottom row now, so nothing overlaps the picture. */
            const int side = 240;
            const int ix = 1232 - 24 - side, iy = 182;
            round_rect(ix - 8, iy - 8, side + 16, side + 16, 18, MINT);
            icon_draw(ix, iy, side);
            name_glyphs = 52;
        }
        if (view.name[0]) {
            text(80,y,1,name_glyphs,view.name,INK);
            y += 40;
        }
        snprintf(value,sizeof(value),"%016" PRIx64,view.id);
        text(80,y,2,20,value,INK);
        y += 44;
        snprintf(value,sizeof(value),t("Version %" PRIu32,"版本 %" PRIu32),view.version);
        text(80,y,1,42,value,MUTED);
        text(80,y+28,1,42,view.note,MUTED);
        /* Fixed row: the lines above shift when a title has no name, so a
           relative offset would collide with the hint text on some titles. */
        if (view.facts[0][0]) {
            int fx = 80;
            for (int f = 0; f < 2; ++f) {
                if (!view.facts[f][0])
                    continue;
                int fw = glyphs(view.facts[f]) * 16 + 28;
                round_rect(fx, 398, fw, 28, 12, view.facts_warn ? PINK : MINT);
                text(fx + 14, 404, 1, 44, view.facts[f], INK);
                fx += fw + 14;
            }
        }
        text(80,y+72,1,icon_w>0?52:65,t("Base, updates and add-on content, wherever they live.",
                            "本体、更新与追加内容，不论装在哪里。"),MUTED);
        button(&previous,MINT);
        button(&next,MINT);
        round_rect(48,480,768,116,20,MINT);
        text(72,504,1,44,t("Your previous dumps stay safe.","之前的导出不会被覆盖。"),INK);
        text(72,542,1,44,t("Retries automatically use a new folder.",
                            "重试会自动换一个新目录。"),MUTED);
        button(&start,PINK);
        button(&back,PAPER);
        button(&help_open,PAPER);
        button(&about_open,PAPER);
        text(48,692,1,60,t("Touch a button, or use Up / Down / A / B.",
                             "点按钮，或用 上/下/A/B 键。"),MUTED);
    } else if (view.screen == Scope) {
        round_rect(48,152,1184,300,24,PAPER);
        text(80,176,1,40,t("WHAT TO DUMP","导出范围"),BERRY);
        for(int i=0;i<view.scope_count&&i<SCOPE_ROWS;++i) {
            int y=ROW_Y+i*ROW_GAP;
            bool on=view.scope[i];
            round_rect(ROW_X,y,ROW_W,ROW_H,14,i==view.scope_selected?MINT:BG);
            round_rect(ROW_X+18,y+14,20,20,6,on?BERRY:MUTED);
            if(on) rect(ROW_X+23,y+21,10,6,PAPER);
            text(ROW_X+56,y+16,1,22,t(scope_name[i][0],scope_name[i][1]),INK);
            text(ROW_X+300,y+16,1,54,t(scope_desc[i][0],scope_desc[i][1]),MUTED);
            /* Right-aligned against the arrow: the descriptions run to
               different widths in each language, so a fixed column would
               either collide with them or leave a ragged edge. */
            if(view.marks[i][0]) {
                int mw=glyphs(view.marks[i])*16;
                text(ROW_X+ROW_W-112-mw,y+16,1,6,view.marks[i],
                     view.mark_tone[i]==UI_TONE_WARN?BERRY
                         :view.mark_tone[i]==UI_TONE_OK?LEAF:MUTED);
            }
            text(ROW_X+ROW_W-96,y+16,1,6,i==view.scope_selected?">":"",BERRY);
        }
        round_rect(48,480,768,116,20,MINT);
        snprintf(value,sizeof(value),"%.40s",view.note);
        text(72,500,1,44,value,INK);
        text(72,536,1,44,t("A toggles a row. Plus starts. Touch works.",
                            "A 切换勾选，Plus 开始，也可直接点。"),MUTED);
        button(&begin,PINK);
        button(&back,PAPER);
        text(48,692,1,60,t("Each layer becomes a NUP entry, a .tar, or a folder.",
                             "每层写进 .nup、写成 .tar，或解成文件夹。"),MUTED);
    } else if (view.screen == Format) {
        round_rect(48,152,1184,300,24,PAPER);
        text(80,176,1,40,t("EXPORT FORMAT","导出格式"),BERRY);
        for(int i=0;i<FORMAT_ROWS;++i) {
            int y=ROW_Y+i*ROW_GAP;
            round_rect(ROW_X,y,ROW_W,ROW_H,14,i==view.format_selected?MINT:BG);
            text(ROW_X+56,y+16,1,22,t(format_name[i][0],format_name[i][1]),INK);
            text(ROW_X+300,y+16,1,54,t(format_desc[i][0],format_desc[i][1]),MUTED);
            text(ROW_X+ROW_W-96,y+16,1,6,i==view.format_selected?">":"",BERRY);
        }
        round_rect(48,480,768,116,20,MINT);
        text(72,500,1,44,t("NUP is one file: the game and its DLC.",
                            "NUP 是单个文件：本体与 DLC 一并装在里面。"),INK);
        text(72,536,1,44,t("A picks it. Plus starts the dump.",
                            "A 选择格式，Plus 开始导出。"),MUTED);
        button(&begin,PINK);
        button(&back,PAPER);
        text(48,692,1,60,t("Touch a row, or use Up / Down / A / B.",
                             "点一行，或用 上/下/A/B 键。"),MUTED);
    } else if (view.screen == Ids) {
        round_rect(48,152,1184,300,24,PAPER);
        text(80,176,1,40,t("EXPORT IDS","导出 ID 清单"),BERRY);
        for(int i=0;i<view.id_count&&i<8;++i)
            text(80,226+i*30,1,70,view.ids[i],INK);
        if(view.id_count>8) {
            snprintf(value,sizeof(value),"+%d ...",view.id_count-8);
            text(80,226+8*30,1,20,value,MUTED);
        }
        round_rect(48,480,768,116,20,MINT);
        text(72,500,1,44,t("These are the ids the dump will use.",
                            "这些就是这次导出的最终 ID。"),INK);
        text(72,536,1,44,t("A / Plus starts. B goes back.",
                            "A / Plus 开始，B 返回。"),MUTED);
        button(&start,PINK);
        button(&back,PAPER);
        text(48,692,1,60,t("Check the ids before the dump starts.",
                             "开始前请确认这些 ID。"),MUTED);
    } else if (view.screen == Copying) {
        round_rect(48,152,1184,70,24,PAPER);
        text(72,180,1,70,view.stage,BERRY);
        uint64_t seconds = (view.now-view.started)/1000000000ULL;
        double elapsed = (view.now-view.started)/1000000000.0;
        double mib = (view.previous_bytes+view.bytes)/(1024.0*1024.0);
        snprintf(value,sizeof(value),"%u",view.previous_files+view.files);
        metric(48,t("FILES PACKED","已打包文件"),value,t("little pieces","个小文件"));
        snprintf(value,sizeof(value),"%.1f",mib);
        metric(352,t("MiB PACKED","已打包 MiB"),value,t("uncompressed","未压缩"));
        snprintf(value,sizeof(value),"%.2f",view.recent_rate);
        double average = elapsed > 0 ? mib/elapsed : 0.0;
        /* 15 glyphs fit the card; a 4-digit rate would eat the unit. */
        if (average >= 1000.0)
            snprintf(detail,sizeof(detail),"%s",t("avg 999+ MiB/s","均 999+ MiB/s"));
        else
            snprintf(detail,sizeof(detail),t("avg %.1f MiB/s","均 %.1f MiB/s"),average);
        metric(656,t("NOW MiB/s","当前 MiB/s"),value,detail);
        snprintf(value,sizeof(value),"%02" PRIu64 ":%02" PRIu64 ":%02" PRIu64,
                 seconds/3600,seconds/60%60,seconds%60);
        metric(960,t("ELAPSED","已用时间"),value,t("nice and easy","慢慢急不要来"));
        round_rect(48,406,1184,18,9,PINK);
        unsigned pos = (unsigned)((view.now-view.started)/10000000ULL%2088);
        if (pos>1044) pos=2088-pos;
        round_rect(48+(int)pos,406,140,18,9,BERRY);
        text(48,440,1,74,t("Activity, not percentage - total size is unknown.",
                            "这是活动指示，不是百分比，总量未知。"),MUTED);
        round_rect(48,474,1184,52,16,PAPER);
        text(64,492,1,8,t("File","文件"),BERRY);
        text(160,492,1,66,view.current,MUTED);
        round_rect(48,544,952,116,20,PAPER);
        text(68,554,1,40,t("FRESHLY PACKED","最近打包"),BERRY);
        unsigned visible=view.recent_count<RECENT_FILES?view.recent_count:RECENT_FILES;
        for(unsigned i=0;i<visible;++i)
            text(68,578+(int)i*20,1,56,view.recent[(view.recent_count-1-i)%RECENT_FILES],MUTED);
        button(&cancel,PINK);
        text(1032,654,1,12,t("No resume.","不支持续传。"),MUTED);
        text(48,686,1,74,t("SD-only log: /switch/OunceCake/dump.log",
                            "只写入 SD 的日志：/switch/OunceCake/dump.log"),MUTED);
    } else if (view.screen == About) {
        /* The author name is localized; everything below is a proper noun. */
        static const char *const label[][2] = {
            { "Author", "作者" },
            { "Original app", "原始应用" },
            { "kaiHEN fork", "kaiHEN 版本" },
            { "Homebrew env", "自制环境" },
            { "License", "许可" },
        };
        static const char *const value[] = {
            NULL, /* filled by t() below */
            "OunceCake - misshexa66",
            "OunceCake-kaiHEN - P529",
            "kaiHEN - ouncebrew",
            "GPLv2",
        };
        round_rect(48,152,1184,332,24,PAPER);
        text(80,176,1,40,t("ABOUT","关于"),BERRY);
        for (int i = 0; i < 5; ++i) {
            int y = 228 + i * 48;
            text(80, y, 1, 18, t(label[i][0], label[i][1]), MUTED);
            text(300, y, 1, 54, i == 0 ? "香喷喷的小野野" : value[i], INK);
        }
        round_rect(48,504,1184,84,20,MINT);
        text(72,522,1,64,t("Thanks to the authors of OunceCake and kaiHEN.",
                            "感谢上游 OunceCake 与 kaiHEN 的作者。"),INK);
        text(72,556,1,64,t("This fork only adds on-console layer dumping.",
                            "本 fork 只增加了机内分层导出。"),MUTED);
        button(&about_close,PINK);
        text(48,686,1,60,"gitee.com/yetoo123/OunceCake-kaiHEN-full",MUTED);
    } else if (view.screen == Help) {
        /* Explain the one thing users trip over: a raw dump is a set of TAR
         * slices and NSP Box cannot see it until the PC tool is run. */
        static const char *const guide[][2] = {
            { "Note: base dumps only from a non-self application;",
              "注意：base 只能由非本应用导出；" },
            { "      updates only from the self application.",
              "      update 只能由本应用导出。" },
            { "1. Output: NUP (one file), TAR (.tar per layer) or folder.",
              "1. 导出格式：NUP（单文件）、TAR（每层一个 .tar）或文件夹。" },
            { "    NUP is ready to install; TAR/folder need tools/.",
              "    NUP 可直接用；TAR/文件夹仍需 tools/ 处理。" },
            { "2. On a PC, run the converter in tools/:",
              "2. 在 PC 上运行 tools/ 里的转换工具：" },
            { "    python3 tools/dump_to_nspbox.py <dump folder>",
              "    python3 tools/dump_to_nspbox.py <导出目录>" },
            { "3. Feed the <dump>-nspbox folder to NSP Box 4.0:",
              "3. 把 <导出目录>-nspbox 交给 NSP Box 4.0：" },
            { "    NUP tool > Folder > NUP. Then convert as needed.",
              "    NUP 工具 > 文件夹 > NUP，再按需转换。" },
            { "Base needs exefs/main.npdm. Check manifest.txt:",
              "本体需 exefs/main.npdm。看 manifest.txt：" },
            { "the base line must say ok, not skip.",
              "本体那行必须是 ok，不能是 skip。" },
        };
        round_rect(48,152,1184,452,24,PAPER);
        text(80,176,1,40,t("HOW TO USE","使用说明"),BERRY);
        text(80,212,1,70,t("Dumps are not NUP files. One PC step is required.",
                            "导出结果不是 NUP，必须在 PC 上做一步转换。"),MUTED);
        for (unsigned i = 0; i < sizeof(guide)/sizeof(*guide); ++i)
            text(80,256+(int)i*34,1,72,t(guide[i][0],guide[i][1]),INK);
        round_rect(48,616,1184,40,20,MINT);
        text(64,624,1,70,t("Full steps are in README.md / README.zh-CN.md.",
                            "完整步骤见 README.md / README.zh-CN.md。"),MUTED);
        button(&help_close,PINK);
    } else {
        round_rect(48,152,1184,128,24,view.screen==Finished&&!view.status?MINT:PINK);
        const char *heading=view.screen==Status?view.heading:
            view.status?t("Copy stopped","导出已停止"):
            view.active?t("All packed!","全部打包完成！"):t("See you next slice!","下次再切一块！");
        text(80,180,2,36,heading,INK);
        text(80,238,1,69,view.screen==Status?t("Read-only mounts. All output stays on SD.",
                                                "只读挂载，产物只写在 SD 卡。"):
             view.status?t("Partial files stay safe. Full error details are in dump.log.",
                            "已写出的文件会保留，详细错误见 dump.log。"):
             view.active?t("The dump is on the SD card.",
                            "导出文件就在 SD 卡上。"):t("No dump was started.","没有开始导出。"),MUTED);
        round_rect(48,308,1184,284,24,PAPER);
        text(72,330,1,30,t("RUN NOTES","运行记录"),BERRY);
        unsigned visible=view.log_count<LOG_LINES?view.log_count:LOG_LINES;
        for(unsigned i=0;i<visible;++i)
            text(72,366+(int)i*24,1,69,view.messages[(view.log_count-visible+i)%LOG_LINES],MUTED);
        if(view.active)
            text(48,636,1,54,view.destination,MUTED);
        if(view.screen==Finished) button(&done,PINK);
        text(48,686,1,74,t("SD-only log: /switch/OunceCake/dump.log",
                            "只写入 SD 的日志：/switch/OunceCake/dump.log"),MUTED);
    }
}

static bool contains(const Button *b,int x,int y)
{
    return x>=b->x&&x<b->x+b->w&&y>=b->y&&y<b->y+b->h;
}

static UiAction hit(int x,int y)
{
    if(view.screen==Selection) {
        const Button *buttons[]={&previous,&next,&start,&back,&help_open,&about_open};
        for(unsigned i=0;i<sizeof(buttons)/sizeof(*buttons);++i)
            if(contains(buttons[i],x,y)) return buttons[i]->action;
    } else if(view.screen==Scope) {
        for(int i=0;i<view.scope_count&&i<SCOPE_ROWS;++i) {
            const Button row={ROW_X,ROW_Y+i*ROW_GAP,ROW_W,ROW_H,UiToggle,"",""};
            if(contains(&row,x,y)) {
                view.scope_selected=i;
                return UiToggle;
            }
        }
        if(contains(&begin,x,y)) return UiStart;
        if(contains(&back,x,y)) return UiBack;
    } else if(view.screen==Format) {
        for(int i=0;i<FORMAT_ROWS;++i) {
            const Button row={ROW_X,ROW_Y+i*ROW_GAP,ROW_W,ROW_H,UiToggle,"",""};
            if(contains(&row,x,y)) {
                view.format_selected=i;
                return UiToggle;
            }
        }
        if(contains(&begin,x,y)) return UiStart;
        if(contains(&back,x,y)) return UiBack;
    } else if(view.screen==Ids) {
        if(contains(&start,x,y)) return UiStart;
        if(contains(&back,x,y)) return UiBack;
    } else if(view.screen==Copying&&contains(&cancel,x,y)) return UiBack;
    else if(view.screen==Finished&&contains(&done,x,y)) return UiBack;
    else if(view.screen==About&&contains(&about_close,x,y)) return UiBack;
    else if(view.screen==Help&&contains(&help_close,x,y)) return UiBack;
    return UiNone;
}

UiAction ui_touch(bool down,int x,int y)
{
    if(down) {
        if(!view.touching) {
            view.pressed=hit(x,y);
            view.touch_screen=view.screen;
        } else if(hit(x,y)!=view.pressed) view.pressed=UiNone;
        view.touching=true;
        return UiNone;
    }
    UiAction action=view.touching&&view.screen==view.touch_screen?view.pressed:UiNone;
    view.touching=false;
    view.pressed=UiNone;
    return action;
}

void ui_message(const char *message)
{
    while(*message) {
        const char *end=strchr(message,'\n');
        size_t length=end?(size_t)(end-message):strlen(message);
        if(length) {
            char *line=view.messages[view.log_count++%LOG_LINES];
            /* Log lines may be Chinese now, so cut on a UTF-8 boundary
               instead of dropping non-ASCII bytes into '?'. */
            if(length>LOG_BYTES-1) {
                size_t cut=LOG_BYTES-4;
                while(cut>0&&((unsigned char)message[cut]&0xc0)==0x80) --cut;
                memcpy(line,message,cut);
                memcpy(line+cut,"...",3);
                line[cut+3]=0;
            } else {
                memcpy(line,message,length);
                line[length]=0;
            }
        }
        if(!end) break;
        message=end+1;
    }
}

void ui_header(const char *status)
{
    view.screen=Status;
    snprintf(view.heading,sizeof(view.heading),"%s",status);
}

void ui_card(uint64_t id,uint32_t version,int selected,int count)
{
    view.screen=Selection;
    view.id=id;
    view.version=version;
    view.selected=selected;
    view.count=count;
    view.name[0]=0;
    view.facts[0][0]=view.facts[1][0]=0;
    view.facts_warn=0;
    snprintf(view.note,sizeof(view.note),"%s","INSERTED CARTRIDGE");
}

void ui_title(uint64_t id,uint32_t version,const char *name,const char *note,int selected,int count)
{
    view.screen=Selection;
    view.id=id;
    view.version=version;
    view.selected=selected;
    view.count=count;
    snprintf(view.name,sizeof(view.name),"%s",name?name:"");
    snprintf(view.note,sizeof(view.note),"%s",note?note:"");
    /* Cleared here so a title without an answer does not inherit the previous
       one's verdict; ui_facts() fills them right after. */
    view.facts[0][0]=view.facts[1][0]=0;
    view.facts_warn=0;
}

void ui_facts(const char *verdict,int warn)
{
    snprintf(view.facts[0],sizeof(view.facts[0]),"%s",verdict?verdict:"");
    view.facts[1][0]=0;
    view.facts_warn=warn;
}

void ui_scope(const char *note,const bool *enabled,int count,
              const char *const *marks,const int *tone)
{
    view.screen=Scope;
    snprintf(view.note,sizeof(view.note),"%s",note?note:"");
    if(count<0) count=0;
    if(count>SCOPE_ROWS) count=SCOPE_ROWS;
    view.scope_count=count;
    for(int i=0;i<SCOPE_ROWS;++i) {
        view.scope[i]=enabled&&i<count?enabled[i]:false;
        snprintf(view.marks[i],sizeof(view.marks[i]),"%s",
                 marks&&i<count&&marks[i]?marks[i]:"");
        view.mark_tone[i]=tone&&i<count?tone[i]:UI_TONE_MUTED;
    }
    if(view.scope_selected>=count) view.scope_selected=0;
}

void ui_scope_select(int row)
{
    if(view.scope_count<=0) return;
    if(row<0) row=0;
    if(row>=view.scope_count) row=view.scope_count-1;
    view.scope_selected=row;
}

int ui_scope_selected(void)
{
    return view.scope_selected;
}

void ui_format(int selected)
{
    view.screen=Format;
    if(selected<0) selected=0;
    if(selected>=FORMAT_ROWS) selected=FORMAT_ROWS-1;
    view.format_selected=selected;
}

void ui_format_select(int row)
{
    if(row<0) row=0;
    if(row>=FORMAT_ROWS) row=FORMAT_ROWS-1;
    view.format_selected=row;
}

int ui_format_selected(void)
{
    return view.format_selected;
}

void ui_ids(const char *const *lines, int count)
{
    view.screen=Ids;
    if(count<0) count=0;
    if(count>12) count=12;
    view.id_count=count;
    for(int i=0;i<count;++i)
        snprintf(view.ids[i],sizeof(view.ids[i]),"%s",lines&&lines[i]?lines[i]:"");
}

void ui_about(void)
{
    view.screen=About;
}

void ui_help(void)
{
    view.screen=Help;
}

void ui_begin(const char *stage,const char *destination,uint64_t now_ns)
{
    if(!view.active) {
        view.started=now_ns;
        view.sampled=now_ns;
    }
    view.previous_bytes+=view.bytes;
    view.previous_files+=view.files;
    view.bytes=0;
    view.files=0;
    view.now=view.drawn=now_ns;
    view.stage=stage;
    view.active=true;
    view.screen=Copying;
    view.current[0]=0;
    snprintf(view.destination,sizeof(view.destination),"%s",destination);
}

bool ui_progress(uint64_t bytes,unsigned files,const char *filename,uint64_t now_ns)
{
    bool completed=files>view.files;
    bool redraw=now_ns-view.drawn>=500000000ULL;
    if(completed||redraw) display_name(view.current,sizeof(view.current),filename);
    if(completed) {
        strcpy(view.recent[view.recent_count%RECENT_FILES],view.current);
        view.recent_count++;
    }
    view.bytes=bytes;
    view.files=files;
    view.now=now_ns;
    if(!redraw) return false;
    if(now_ns-view.sampled>=1000000000ULL) {
        uint64_t total=view.previous_bytes+bytes;
        view.recent_rate=((total-view.sampled_bytes)/(1024.0*1024.0))/
                         ((now_ns-view.sampled)/1000000000.0);
        view.sampled=now_ns;
        view.sampled_bytes=total;
    }
    view.drawn=now_ns;
    return true;
}

void ui_finish(int status)
{
    view.screen=Finished;
    view.status=status;
}
