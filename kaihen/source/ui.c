#include "ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define RGB(r,g,b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xff000000u)
#define BG RGB(252,244,248)
#define PAPER RGB(255,252,254)
#define PINK RGB(245,211,227)
#define BERRY RGB(151,55,96)
#define MINT RGB(215,241,232)
#define INK RGB(67,48,66)
#define MUTED RGB(111,91,109)
#define NAME_WIDTH 63
#define RECENT_FILES 4
#define LOG_LINES 8

enum Screen { Status, Selection, Scope, Copying, Finished };
typedef struct { int x, y, w, h; UiAction action; const char *label; } Button;
static const Button previous = {864,252,144,64,UiPrevious,"< Prev"};
static const Button next = {1032,252,144,64,UiNext,"Next >"};
static const Button start = {864,504,368,88,UiStart,"Start dump [A]"};
static const Button begin = {864,504,368,88,UiStart,"Start [Plus]"};
static const Button back = {48,620,224,64,UiBack,"Back [B]"};
static const Button cancel = {1032,574,200,72,UiBack,"Cancel [B]"};
static const Button done = {944,620,288,64,UiBack,"Homebrew [B]"};

#define ROW_X 72
#define ROW_Y 196
#define ROW_W 1136
#define ROW_H 48
#define ROW_GAP 58
#define SCOPE_ROWS 4

static const char *const scope_labels[SCOPE_ROWS] = {
    "BASE       what the base title installs",
    "UPDATES    every installed update version",
    "DLC        add-on content, newest version of each",
    "DLC UPDATES patches that belong to add-on content",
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
    char heading[80], note[48], destination[128], current[NAME_WIDTH + 1];
    char recent[RECENT_FILES][NAME_WIDTH + 1];
    char messages[LOG_LINES][70];
    bool scope[SCOPE_ROWS];
    int scope_count, scope_selected;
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

static void text(int x, int y, int scale, int max_chars, const char *string, uint32_t color)
{
    for (int n = 0; string[n] && n < max_chars; ++n) {
        unsigned char c = (unsigned char)string[n];
        if (c < 32 || c > 126)
            c = '?';
        for (int row = 0; row < 16; ++row)
            for (int col = 0; col < 16; ++col)
                if (font[c * 16 + row] & (0x8000u >> col))
                    rect(x + (n * 16 + col) * scale, y + row * scale,
                         scale, scale, color);
    }
}

static void button(const Button *b, uint32_t color)
{
    round_rect(b->x, b->y + 4, b->w, b->h, 20, PINK);
    round_rect(b->x, b->y, b->w, b->h, 20, color);
    text(b->x + (b->w - (int)strlen(b->label) * 16) / 2,
         b->y + (b->h - 16) / 2, 1, b->w / 16, b->label, INK);
}

static void cake(void)
{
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

static void display_name(char out[NAME_WIDTH + 1], const char *name)
{
    size_t length = strlen(name);
    size_t start_at = length > NAME_WIDTH ? length - (NAME_WIDTH - 3) : 0;
    size_t used = 0;
    if (start_at) {
        memcpy(out, "...", 3);
        used = 3;
    }
    for (size_t i = start_at; i < length; ++i) {
        unsigned char c = (unsigned char)name[i];
        out[used++] = c >= 32 && c <= 126 ? (char)c : '?';
    }
    out[used] = 0;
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
    text(50,96,1,60,"a little slice of your title, layer by layer",MUTED);
    round_rect(816,50,224,42,18,MINT);
    text(848,63,1,10,"READ -> SD",INK);
    cake();
    char value[80], detail[80];
    if (view.screen == Selection) {
        round_rect(48,152,1184,300,24,PAPER);
        snprintf(value,sizeof(value),"TITLE %d / %d",view.selected+1,view.count);
        text(80,188,1,40,value,BERRY);
        text(80,236,1,42,view.note,MUTED);
        snprintf(value,sizeof(value),"%016" PRIx64,view.id);
        text(80,270,2,20,value,INK);
        snprintf(value,sizeof(value),"Version %" PRIu32,view.version);
        text(80,330,1,42,value,MUTED);
        text(80,396,1,65,"Base, updates and add-on content, wherever they live.",MUTED);
        button(&previous,MINT);
        button(&next,MINT);
        round_rect(48,480,768,116,20,MINT);
        text(72,504,1,44,"Your previous dumps stay safe.",INK);
        text(72,542,1,44,"Retries automatically use a new folder.",MUTED);
        button(&start,PINK);
        button(&back,PAPER);
        text(320,644,1,50,"Touch a button, or use Up / Down / A / B.",MUTED);
    } else if (view.screen == Scope) {
        round_rect(48,152,1184,300,24,PAPER);
        text(80,176,1,40,"WHAT TO DUMP",BERRY);
        for(int i=0;i<view.scope_count&&i<SCOPE_ROWS;++i) {
            int y=ROW_Y+i*ROW_GAP;
            bool on=view.scope[i];
            round_rect(ROW_X,y,ROW_W,ROW_H,14,i==view.scope_selected?MINT:BG);
            round_rect(ROW_X+18,y+14,20,20,6,on?BERRY:MUTED);
            if(on) rect(ROW_X+23,y+21,10,6,PAPER);
            text(ROW_X+56,y+16,1,60,scope_labels[i],INK);
            text(ROW_X+ROW_W-96,y+16,1,6,i==view.scope_selected?">":"",BERRY);
        }
        round_rect(48,480,768,116,20,MINT);
        snprintf(value,sizeof(value),"%.40s",view.note);
        text(72,500,1,44,value,INK);
        text(72,536,1,44,"A toggles a row. Plus starts. Touch works.",MUTED);
        button(&begin,PINK);
        button(&back,PAPER);
        text(320,644,1,50,"Each part is packed into 2 GiB TAR files.",MUTED);
    } else if (view.screen == Copying) {
        round_rect(48,152,1184,70,24,PAPER);
        text(72,180,1,70,view.stage,BERRY);
        uint64_t seconds = (view.now-view.started)/1000000000ULL;
        double elapsed = (view.now-view.started)/1000000000.0;
        double mib = (view.previous_bytes+view.bytes)/(1024.0*1024.0);
        snprintf(value,sizeof(value),"%u",view.previous_files+view.files);
        metric(48,"FILES PACKED",value,"little pieces");
        snprintf(value,sizeof(value),"%.1f",mib);
        metric(352,"MiB PACKED",value,"uncompressed");
        snprintf(value,sizeof(value),"%.2f",view.recent_rate);
        double average = elapsed > 0 ? mib/elapsed : 0.0;
        /* 15 glyphs fit the card; a 4-digit rate would eat the unit. */
        if (average >= 1000.0)
            snprintf(detail,sizeof(detail),"avg 999+ MiB/s");
        else
            snprintf(detail,sizeof(detail),"avg %.1f MiB/s",average);
        metric(656,"NOW MiB/s",value,detail);
        snprintf(value,sizeof(value),"%02" PRIu64 ":%02" PRIu64 ":%02" PRIu64,
                 seconds/3600,seconds/60%60,seconds%60);
        metric(960,"ELAPSED",value,"nice and easy");
        round_rect(48,406,1184,18,9,PINK);
        unsigned pos = (unsigned)((view.now-view.started)/10000000ULL%2088);
        if (pos>1044) pos=2088-pos;
        round_rect(48+(int)pos,406,140,18,9,BERRY);
        text(48,440,1,74,"Activity, not percentage - total size is unknown.",MUTED);
        round_rect(48,474,1184,52,16,PAPER);
        text(64,492,1,8,"File",BERRY);
        text(160,492,1,66,view.current,MUTED);
        round_rect(48,544,952,116,20,PAPER);
        text(68,554,1,40,"FRESHLY PACKED",BERRY);
        unsigned visible=view.recent_count<RECENT_FILES?view.recent_count:RECENT_FILES;
        for(unsigned i=0;i<visible;++i)
            text(68,578+(int)i*20,1,56,view.recent[(view.recent_count-1-i)%RECENT_FILES],MUTED);
        button(&cancel,PINK);
        text(1032,654,1,12,"No resume.",MUTED);
        text(48,686,1,74,"SD-only log: /switch/OunceCake/dump.log",MUTED);
    } else {
        round_rect(48,152,1184,128,24,view.screen==Finished&&!view.status?MINT:PINK);
        const char *heading=view.screen==Status?view.heading:
            view.status?"Copy stopped":view.active?"All packed!":"See you next slice!";
        text(80,180,2,34,heading,INK);
        text(80,238,1,69,view.screen==Status?"Read-only mounts. All output stays on SD.":
             view.status?"Partial files stay safe. Full error details are in dump.log.":
             view.active?"Join the TAR parts and extract them on your PC.":"No dump was started.",MUTED);
        round_rect(48,308,1184,284,24,PAPER);
        text(72,330,1,30,"RUN NOTES",BERRY);
        unsigned visible=view.log_count<LOG_LINES?view.log_count:LOG_LINES;
        for(unsigned i=0;i<visible;++i)
            text(72,366+(int)i*24,1,69,view.messages[(view.log_count-visible+i)%LOG_LINES],MUTED);
        if(view.active)
            text(48,636,1,54,view.destination,MUTED);
        if(view.screen==Finished) button(&done,PINK);
        text(48,686,1,74,"SD-only log: /switch/OunceCake/dump.log",MUTED);
    }
}

static bool contains(const Button *b,int x,int y)
{
    return x>=b->x&&x<b->x+b->w&&y>=b->y&&y<b->y+b->h;
}

static UiAction hit(int x,int y)
{
    if(view.screen==Selection) {
        const Button *buttons[]={&previous,&next,&start,&back};
        for(unsigned i=0;i<sizeof(buttons)/sizeof(*buttons);++i)
            if(contains(buttons[i],x,y)) return buttons[i]->action;
    } else if(view.screen==Scope) {
        for(int i=0;i<view.scope_count&&i<SCOPE_ROWS;++i) {
            const Button row={ROW_X,ROW_Y+i*ROW_GAP,ROW_W,ROW_H,UiToggle,""};
            if(contains(&row,x,y)) {
                view.scope_selected=i;
                return UiToggle;
            }
        }
        if(contains(&begin,x,y)) return UiStart;
        if(contains(&back,x,y)) return UiBack;
    } else if(view.screen==Copying&&contains(&cancel,x,y)) return UiBack;
    else if(view.screen==Finished&&contains(&done,x,y)) return UiBack;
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
            size_t used=length<69?length:69;
            for(size_t i=0;i<used;++i) {
                unsigned char c=(unsigned char)message[i];
                line[i]=c>=32&&c<=126?(char)c:'?';
            }
            if(length>69) memcpy(line+66,"...",3);
            line[used]=0;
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
    snprintf(view.note,sizeof(view.note),"%s","INSERTED CARTRIDGE");
}

void ui_title(uint64_t id,uint32_t version,const char *note,int selected,int count)
{
    view.screen=Selection;
    view.id=id;
    view.version=version;
    view.selected=selected;
    view.count=count;
    snprintf(view.note,sizeof(view.note),"%s",note?note:"");
}

void ui_scope(const char *note,const bool *enabled,int count)
{
    view.screen=Scope;
    snprintf(view.note,sizeof(view.note),"%s",note?note:"");
    if(count<0) count=0;
    if(count>SCOPE_ROWS) count=SCOPE_ROWS;
    view.scope_count=count;
    for(int i=0;i<SCOPE_ROWS;++i) view.scope[i]=enabled&&i<count?enabled[i]:false;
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
    if(completed||redraw) display_name(view.current,filename);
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
