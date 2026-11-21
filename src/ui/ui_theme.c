#include "ui/ui_theme.h"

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

const gce_theme_t *gce_theme_get(int index) {
    if (index < 0) index = 0;
    if (index >= GCE_THEME_COUNT) index = GCE_THEME_COUNT - 1;
    return &THEMES[index];
}

const char *gce_theme_name(int index) {
    return gce_theme_get(index)->name;
}
