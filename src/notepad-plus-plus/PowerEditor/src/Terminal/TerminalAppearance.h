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
    int size100; // Terminal font size in hundredths of a point, independent of editor zoom.
    COLORREF foreground;
    COLORREF background;
    BYTE quality;
    bool bold;
    bool italic;
    std::wstring fallback;
    std::wstring fallback2;
    bool ligatures = true;
    int lineSpacing100 = 110;
    int columnSpacing100 = 100;
};
}
