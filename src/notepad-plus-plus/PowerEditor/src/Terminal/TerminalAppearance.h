// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <string>

namespace terminal
{
struct TerminalAppearance
{
    bool dark;
    std::wstring font;
    int size100; // Points including this view's zoom, in hundredths.
    COLORREF foreground;
    COLORREF background;
    BYTE quality;
    bool bold;
    bool italic;
};
}
