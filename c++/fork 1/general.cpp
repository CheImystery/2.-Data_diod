#include "general.h"

std::string General::format_size(size_t bytes)
{
    const char* units[] = { "B", "KB", "MB", "GB" };
    int unit_index = 0;
    double size = bytes;
    while (size >= 1024 && unit_index < 3)
    {
        size /= 1024;
        ++unit_index;
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << size << " " << units[unit_index];
    return oss.str();
}

std::string General::draw_progress_bar(double progress)
{
    int filled = static_cast<int>(PROGRESS_BAR_WIDTH * progress);
    std::string bar = "[";
    for (int i = 0; i < PROGRESS_BAR_WIDTH; ++i)
    {
        if (i < filled) bar += "=";
        else if (i == filled) bar += ">";
        else bar += " ";
    }
    bar += "]";
    return bar;
}