// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include "TerminalScreen.h"

namespace terminal
{
struct ViewEvents;

struct TerminalPreedit
{
    int row = 0; // live screen row
    int column = 0;
    int caretColumn = 0;
    std::vector<VTermScreenCell> cells; // indexed by column relative to column above
};

class TerminalInteraction
{
public:
    TerminalInteraction(HWND window, TerminalScreen& screen, bool copyOnSelect, bool middlePaste,
        const ViewEvents& events);
    ~TerminalInteraction();
    static void copyToClipboard(HWND window, const std::wstring& text);
    void layout(int cellWidth, int cellHeight, int left, int top, HFONT font, bool dark);
    void output(); // screen contents/size changed, synchronize scroll/selection
    bool translate(MSG& msg); // handle focused search or terminal input before host accelerators
    bool message(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);
    int firstRow() const; // absolute top displayed row
    bool selected(int row, int col) const; // selection or current search highlight
    bool searchHit(int row, int col) const;
    bool linkHovered(int row, int col) const;
    const TerminalPreedit* preedit() const;
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
}
