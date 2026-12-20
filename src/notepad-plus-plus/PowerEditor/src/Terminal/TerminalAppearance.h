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
    int size100; // Terminal font size in hundredths, independent of editor zoom.
    COLORREF foreground;
    COLORREF background;
    BYTE quality;
    bool bold;
    bool italic;
    std::wstring fallback;
    bool ligatures = true;
};
}
