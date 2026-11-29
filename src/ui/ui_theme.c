#include "ui/ui_theme.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const gce_theme_t THEMES[GCE_THEME_COUNT] = {
    {
        "Purple Focus",
        "#140A1E",
        "#1E102B",
        "#27143A",
        "#8E5CC6",
        "#F3E8FF",
        "#C7A6E8",
        "#7C3AED",
        "#A855F7",
        "#241235",
        "#6D28D9",
        "#8B5CF6",
        "#A78BFA",
        "#C4B5FD"
    },
    {
        "Blue Focus",
        "#071523",
        "#0C2033",
        "#102A42",
        "#4DA3D9",
        "#E6F4FF",
        "#9EC9E8",
        "#2563EB",
        "#38BDF8",
        "#0A1B2C",
        "#1D4ED8",
        "#2563EB",
        "#60A5FA",
        "#93C5FD"
    },
    {
        "Teal Focus",
        "#061A1A",
        "#0B2626",
        "#103232",
        "#3FB8B0",
        "#E6FFFB",
        "#9FDAD4",
        "#0F766E",
        "#2DD4BF",
        "#0A2222",
        "#0F766E",
        "#14B8A6",
        "#2DD4BF",
        "#99F6E4"
    },
    {
        "Green Focus",
        "#08150B",
        "#102116",
        "#17301F",
        "#5FAF6A",
        "#E9FBEA",
        "#A7D7AE",
        "#16A34A",
        "#4ADE80",
        "#0D1C11",
        "#15803D",
        "#22C55E",
        "#4ADE80",
        "#86EFAC"
    },
    {
        "Red Focus",
        "#1A090B",
        "#291013",
        "#36161A",
        "#D96B73",
        "#FFECEE",
        "#F0A7AD",
        "#DC2626",
        "#F87171",
        "#220D10",
        "#B91C1C",
        "#EF4444",
        "#F87171",
        "#FCA5A5"
    },
    {
        "Orange Focus",
        "#1A0F06",
        "#271607",
        "#35200C",
        "#E0A15A",
        "#FFF4E8",
        "#F2C894",
        "#EA580C",
        "#FB923C",
        "#211205",
        "#C2410C",
        "#F97316",
        "#FB923C",
        "#FDBA74"
    },
    {
        "Pink Focus",
        "#1C0816",
        "#2A0E22",
        "#38142E",
        "#D96AAE",
        "#FFEAF7",
        "#F0A9D6",
        "#DB2777",
        "#F472B6",
        "#230A1C",
        "#BE185D",
        "#EC4899",
        "#F472B6",
        "#F9A8D4"
    },
    {
        "Yellow Focus",
        "#191607",
        "#262109",
        "#332D0D",
        "#D8C35A",
        "#FFFBE6",
        "#EFE3A0",
        "#CA8A04",
        "#FACC15",
        "#211D08",
        "#A16207",
        "#EAB308",
        "#FACC15",
        "#FDE68A"
    },
    {
        "Indigo Focus",
        "#080A1A",
        "#101433",
        "#161B45",
        "#6D78D9",
        "#EAEAFF",
        "#AEB7F0",
        "#4338CA",
        "#818CF8",
        "#0D1028",
        "#3730A3",
        "#4F46E5",
        "#6366F1",
        "#A5B4FC"
    },
    {
        "Graphite Focus",
        "#101214",
        "#171A1E",
        "#1F242A",
        "#7A8794",
        "#F1F5F9",
        "#B5C0CC",
        "#475569",
        "#94A3B8",
        "#14171B",
        "#475569",
        "#64748B",
        "#94A3B8",
        "#CBD5E1"
    }
};

static int read_system_theme(gce_theme_t *out) {
    typedef struct { const char *name; gce_theme_t t; } P;
    static const P presets[] = {
        {"Purple",{"Purple Focus","#1a0b2e","#241033","#32143f","#7b2cbf","#e0c3fc","#9d7bba","#c77dff","#a855f7","#241033","#7b2cbf","#a855f7","#c77dff","#e0c3fc"}},
        {"Black", {"Black Focus","#101010","#202020","#2a2a2a","#666666","#f5f5f5","#b8b8b8","#c4c4c4","#a0a0a0","#202020","#666666","#888888","#aaaaaa","#c4c4c4"}},
        {"White", {"White Focus","#ffffff","#e8e8e8","#d4d4d4","#666666","#171717","#5a5a5a","#414141","#666666","#e8e8e8","#888888","#666666","#444444","#222222"}},
        {"Gray",  {"Gray Focus","#101010","#202020","#2a2a2a","#666666","#f5f5f5","#b8b8b8","#a0a0a0","#888888","#202020","#666666","#888888","#a0a0a0","#c4c4c4"}},
        {"Blue",  {"Blue Focus","#161e27","#27323f","#303c4b","#5e82aa","#ebf0f5","#a4b4c6","#55a5ff","#7dbfff","#27323f","#2563eb","#55a5ff","#7dbfff","#a8d4ff"}},
        {"Green", {"Green Focus","#17231a","#28382c","#314435","#61966f","#ebf2ed","#a5bdab","#5bd27a","#84e09a","#28382c","#16a34a","#5bd27a","#84e09a","#aeeebd"}},
        {"Orange",{"Orange Focus","#271e16","#3f3127","#4b3b2f","#aa7e5d","#f5efeb","#c6b2a3","#ff9c52","#ffb47f","#3f3127","#ea580c","#ff9c52","#ffb47f","#ffcca8"}},
        {"Yellow",{"Yellow Focus","#252214","#3b3623","#47412c","#a09053","#f4f2e9","#c1ba9f","#e7c43c","#efd36b","#3b3623","#ca8a04","#e7c43c","#efd36b","#f5e199"}},
        {"Red",   {"Red Focus","#27181a","#3f292c","#4b3235","#aa666e","#f5eced","#c6a7ab","#ff6678","#ff8d9a","#3f292c","#dc2626","#ff6678","#ff8d9a","#ffb3bc"}},
        {"Pink",  {"Pink Focus","#271a20","#3f2c35","#4b353f","#aa6e8a","#f5edf1","#c6abb7","#ff78b7","#ff99ca","#3f2c35","#db2777","#ff78b7","#ff99ca","#ffb9dc"}},
    };
    char sys[1024]; const char *xdg=getenv("XDG_CONFIG_HOME"), *home=getenv("HOME");
    if(xdg&&*xdg) snprintf(sys,sizeof(sys),"%s/GnuChanSettings/system.conf",xdg);
    else if(home&&*home) snprintf(sys,sizeof(sys),"%s/.config/GnuChanSettings/system.conf",home);
    else return 0;
    FILE *f=fopen(sys,"r"); if(!f) return 0; char line[512],name[64]="";
    while(fgets(line,sizeof(line),f)){char *q=line; while(*q==' '||*q=='\t')q++; if(strncmp(q,"ThemeColor",10)!=0) continue; char *eq=strchr(q,'='); if(!eq) continue; char *v=eq+1; while(*v==' '||*v=='\t'||*v=='"'||*v=='\'')v++; size_t n=strcspn(v," \t\r\n\"'#;,"); if(n>0&&n<sizeof(name)){memcpy(name,v,n);name[n]='\0';} break;}
    fclose(f);
    if(!name[0]) return 0;
    for(size_t i=0;i<sizeof(presets)/sizeof(presets[0]);i++){ if(strcmp(presets[i].name,name)==0){ *out=presets[i].t; return 1; } }
    return 0;
}

const gce_theme_t *gce_theme_get(int index) {
    static gce_theme_t sys_theme;
    if (read_system_theme(&sys_theme)) return &sys_theme;
    if (index < 0) index = 0;
    if (index >= GCE_THEME_COUNT) index = GCE_THEME_COUNT - 1;
    return &THEMES[index];
}

const char *gce_theme_name(int index) {
    return gce_theme_get(index)->name;
}
