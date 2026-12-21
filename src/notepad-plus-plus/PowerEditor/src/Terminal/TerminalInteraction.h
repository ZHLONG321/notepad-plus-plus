// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include "TerminalScreen.h"

namespace terminal
{
struct ViewEvents;

class TerminalInteraction
{
public:
    TerminalInteraction(HWND window, TerminalScreen& screen, bool copyOnSelect, bool middlePaste,
        const ViewEvents& events);
    ~TerminalInteraction();
    void layout(int cellWidth, int cellHeight, int left, int top, HFONT font, bool dark);
    void output(); // screen contents/size changed, synchronize scroll/selection
    bool translate(MSG& msg); // handle focused search or terminal input before host accelerators
    bool message(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);
    int firstRow() const; // absolute top displayed row
    bool selected(int row, int col) const; // selection or current search highlight
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
}
