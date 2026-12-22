// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "TerminalInteraction.h"
#include "TerminalView.h"
#include "TerminalLinks.h"

#include <imm.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <utility>
#include <stdexcept>

// Boost applies this fixed match-attempt limit with bidirectional iterators.
#define BOOST_REGEX_MAX_STATE_COUNT 250000
#include <boost/regex.hpp>

#pragma comment(lib, "imm32.lib")

extern "C" int vterm_unicode_width(uint32_t codepoint);

namespace terminal
{
namespace
{
struct Position
{
    int row;
    int col;
};

bool operator<(Position lhs, Position rhs)
{
    return lhs.row < rhs.row || (lhs.row == rhs.row && lhs.col < rhs.col);
}

struct Selection
{
    Position start;
    Position end;
    bool rectangular = false;

    bool contains(Position cell) const
    {
        if (rectangular)
            return cell.row >= start.row && cell.row <= end.row && cell.col >= start.col && cell.col < end.col;
        return !(cell < start) && cell < end;
    }
};

VTermModifier modifiers(bool ctrl, bool alt, bool shift)
{
    return static_cast<VTermModifier>((ctrl ? VTERM_MOD_CTRL : 0) |
        (alt ? VTERM_MOD_ALT : 0) | (shift ? VTERM_MOD_SHIFT : 0));
}

bool down(int key)
{
    return GetKeyState(key) < 0;
}

bool altGr()
{
    return down(VK_CONTROL) && down(VK_RMENU);
}

VTermKey terminalKey(UINT key, bool extended)
{
    if (key >= VK_F1 && key <= VK_F24)
        return static_cast<VTermKey>(VTERM_KEY_FUNCTION(static_cast<int>(key - VK_F1 + 1)));
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
        return static_cast<VTermKey>(VTERM_KEY_KP_0 + key - VK_NUMPAD0);
    switch (key)
    {
    case VK_RETURN: return extended ? VTERM_KEY_KP_ENTER : VTERM_KEY_ENTER;
    case VK_TAB: return VTERM_KEY_TAB;
    case VK_BACK: return VTERM_KEY_BACKSPACE;
    case VK_ESCAPE: return VTERM_KEY_ESCAPE;
    case VK_UP: return VTERM_KEY_UP;
    case VK_DOWN: return VTERM_KEY_DOWN;
    case VK_LEFT: return VTERM_KEY_LEFT;
    case VK_RIGHT: return VTERM_KEY_RIGHT;
    case VK_INSERT: return VTERM_KEY_INS;
    case VK_DELETE: return VTERM_KEY_DEL;
    case VK_HOME: return VTERM_KEY_HOME;
    case VK_END: return VTERM_KEY_END;
    case VK_PRIOR: return VTERM_KEY_PAGEUP;
    case VK_NEXT: return VTERM_KEY_PAGEDOWN;
    case VK_MULTIPLY: return VTERM_KEY_KP_MULT;
    case VK_ADD: return VTERM_KEY_KP_PLUS;
    case VK_SEPARATOR: return VTERM_KEY_KP_COMMA;
    case VK_SUBTRACT: return VTERM_KEY_KP_MINUS;
    case VK_DECIMAL: return VTERM_KEY_KP_PERIOD;
    case VK_DIVIDE: return VTERM_KEY_KP_DIVIDE;
    default: return VTERM_KEY_NONE;
    }
}

class Clipboard
{
public:
    explicit Clipboard(HWND window) : _open(OpenClipboard(window) != FALSE) {}
    ~Clipboard() { if (_open) CloseClipboard(); }
    explicit operator bool() const { return _open; }
private:
    bool _open;
};

void copyText(HWND window, const std::wstring& text)
{
    if (text.empty())
        return;
    Clipboard clipboard(window);
    if (!clipboard)
        return;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (!memory)
        return;
    if (auto* target = static_cast<wchar_t*>(GlobalLock(memory)))
    {
        text.copy(target, text.size());
        target[text.size()] = L'\0';
        GlobalUnlock(memory);
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory))
            return;
    }
    GlobalFree(memory);
}

std::string clipboardText(HWND window)
{
    Clipboard clipboard(window);
    if (!clipboard)
        return {};
    const auto memory = GetClipboardData(CF_UNICODETEXT);
    if (!memory)
        return {};
    const auto* source = static_cast<const wchar_t*>(GlobalLock(memory));
    if (!source)
        return {};
    const std::wstring_view bounded(source, GlobalSize(memory) / sizeof(wchar_t));
    const auto end = bounded.find(L'\0');
    const int length = end != bounded.npos && end <= INT_MAX ? static_cast<int>(end) : 0;
    const int size = length ? WideCharToMultiByte(CP_UTF8, 0, source, length, nullptr, 0, nullptr, nullptr) : 0;
    std::string result(size, '\0');
    if (size)
        WideCharToMultiByte(CP_UTF8, 0, source, length, result.data(), size, nullptr, nullptr);
    GlobalUnlock(memory);
    return result;
}

class ImeContext
{
public:
    explicit ImeContext(HWND window) : _window(window), _context(ImmGetContext(window)) {}
    ~ImeContext() { if (_context) ImmReleaseContext(_window, _context); }
    ImeContext(const ImeContext&) = delete;
    ImeContext& operator=(const ImeContext&) = delete;
    HIMC get() const { return _context; }

private:
    HWND _window;
    HIMC _context;
};

template <typename Buffer>
std::optional<Buffer> imeBuffer(HIMC context, DWORD kind)
{
    constexpr auto unitSize = static_cast<LONG>(sizeof(typename Buffer::value_type));
    const LONG bytes = ImmGetCompositionStringW(context, kind, nullptr, 0);
    if (bytes < 0 || bytes % unitSize != 0)
        return std::nullopt;
    Buffer buffer;
    buffer.resize(static_cast<size_t>(bytes / unitSize));
    if (bytes > 0)
    {
        const LONG received = ImmGetCompositionStringW(context, kind, buffer.data(), static_cast<DWORD>(bytes));
        if (received < 0 || received > bytes || received % unitSize != 0)
            return std::nullopt;
        buffer.resize(static_cast<size_t>(received / unitSize));
    }
    return buffer;
}

uint32_t imeCodepoint(std::wstring_view text, size_t& offset)
{
    const uint32_t first = text[offset++];
    if (first < 0xd800 || first > 0xdfff)
        return first;
    if (first < 0xdc00 && offset < text.size())
    {
        const uint32_t second = text[offset];
        if (second >= 0xdc00 && second <= 0xdfff)
        {
            ++offset;
            return 0x10000 + ((first - 0xd800) << 10) + second - 0xdc00;
        }
    }
    return 0xfffd;
}

constexpr int searchEditId = 100;
constexpr UINT_PTR searchTimer = 3;
constexpr UINT searchDebounce = 55;
constexpr UINT searchRefresh = 15;
enum SearchControl { queryEdit, matchCaseButton, regexButton, previousButton, nextButton, closeButton, searchCount };

class RegexPosition
{
public:
    using iterator_category = std::bidirectional_iterator_tag;
    using value_type = wchar_t;
    using difference_type = std::ptrdiff_t;
    using pointer = const wchar_t*;
    using reference = const wchar_t&;

    explicit RegexPosition(pointer text = nullptr) : current(text) {}
    reference operator*() const { return *current; }
    bool operator==(RegexPosition other) const { return current == other.current; }
    bool operator!=(RegexPosition other) const { return !(*this == other); }
    RegexPosition& operator++() { ++current; return *this; }
    RegexPosition& operator--() { --current; return *this; }
    RegexPosition operator++(int) { auto old = *this; ++*this; return old; }
    RegexPosition operator--(int) { auto old = *this; --*this; return old; }

    pointer current;
};

using RegexIterator = boost::regex_iterator<RegexPosition>;

struct SearchLine
{
    std::wstring text;
    std::vector<Position> cells;
    std::vector<int> columns;
    RegexIterator regex;
    int nextRow = 0;
    int literalOffset = 0;
    bool matching = false;

    void reset(int row)
    {
        regex = {};
        text.clear();
        cells.clear();
        nextRow = row;
        literalOffset = 0;
        matching = false;
    }
};

struct SearchRequest
{
    Position start;
    bool backwards;
    bool inclusive;
};
}

struct TerminalInteraction::Impl
{
    HWND window;
    TerminalScreen& screen;
    const bool copyOnSelect;
    const bool middlePaste;
    const ViewEvents& events;
    TerminalLinks links;
    int width = 1, height = 1, left = 0, top = 0;
    int viewRow = 0, wheel = 0;
    long long discarded;
    bool alternate, follow = true;
    bool dark = false, miss = false, settingQuery = false;
    bool composing = false;
    DWORD openCandidates = 0;
    std::vector<VTermScreenCell> imeCells;
    size_t imeCaret = 0;
    TerminalPreedit preedit;
    wchar_t highSurrogate = 0;
    std::optional<Selection> selection, match;
    Position anchor{};
    POINT lastClick{};
    DWORD clickTick = 0;
    int clicks = 0, reportedButtons = 0;
    bool selecting = false, selectionChanged = false, rectangle = false;
    bool localRightDown = false, trackingMouse = false, linkHover = false, linkPress = false;
    std::array<HWND, searchCount> search{};
    bool matchCase = false, useRegex = false;
    bool queryChanged = false, searchOutput = false, searchScheduled = false, invalidQuery = false;
    bool indexedAlternate = false;
    int searchRow = 0, indexedHistory = 0, indexedColumns = 0, indexedRows = 0;
    long long indexedDiscarded = 0;
    std::wstring query;
    std::optional<boost::wregex> expression;
    SearchLine searchLine;
    std::vector<Selection> searchMatches;
    std::optional<SearchRequest> searchRequest;
    HBRUSH searchBackground = nullptr, missingBackground = nullptr;
    HFONT font = nullptr;

    Impl(HWND owner, TerminalScreen& terminal, bool autoCopy, bool middle, const ViewEvents& callbacks) :
        window(owner), screen(terminal), copyOnSelect(autoCopy), middlePaste(middle), events(callbacks),
        links(terminal, callbacks), discarded(terminal.discarded()), alternate(terminal.alternate())
    {
        updateScroll();
    }

    ~Impl()
    {
        if (searchScheduled)
            KillTimer(window, searchTimer);
        for (const auto control : search)
            if (control && IsWindow(control))
                DestroyWindow(control);
        if (searchBackground)
            DeleteObject(searchBackground);
        if (missingBackground)
            DeleteObject(missingBackground);
    }

    int firstRow() const
    {
        return follow ? screen.history() : std::clamp(viewRow, 0, screen.history());
    }

    int totalRows() const { return screen.history() + screen.rows(); }

    void repaint() const { InvalidateRect(window, nullptr, FALSE); }

    void updateScroll()
    {
        SCROLLINFO scroll{};
        scroll.cbSize = sizeof(scroll);
        scroll.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
        scroll.nMax = (std::max)(0, totalRows() - 1);
        scroll.nPage = static_cast<UINT>(screen.rows());
        scroll.nPos = firstRow();
        SetScrollInfo(window, SB_VERT, &scroll, TRUE);
    }

    void scrollTo(int row)
    {
        const int old = firstRow();
        viewRow = std::clamp(row, 0, screen.history());
        follow = viewRow == screen.history();
        if (old != viewRow)
        {
            clearLinkHover();
            updateScroll();
            placeIme();
            repaint();
        }
    }

    void beforeInput()
    {
        scrollTo(screen.history());
        if (selection || match)
        {
            selection.reset();
            match.reset();
            repaint();
        }
    }

    bool scrollBar(WPARAM wp)
    {
        int target = firstRow();
        switch (LOWORD(wp))
        {
        case SB_LINEUP: --target; break;
        case SB_LINEDOWN: ++target; break;
        case SB_PAGEUP: target -= screen.rows(); break;
        case SB_PAGEDOWN: target += screen.rows(); break;
        case SB_TOP: target = 0; break;
        case SB_BOTTOM: target = screen.history(); break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:
        {
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_TRACKPOS;
            if (GetScrollInfo(window, SB_VERT, &info))
                target = info.nTrackPos;
            break;
        }
        default: return false;
        }
        scrollTo(target);
        return true;
    }

    Position glyph(POINT point, bool boundary) const
    {
        const int visibleRow = std::clamp((static_cast<int>(point.y) - top) / height, 0, screen.rows() - 1);
        const int row = firstRow() + visibleRow;
        int col = (point.x - left + (boundary ? width / 2 : 0)) / width;
        col = std::clamp(col, 0, boundary ? screen.cols() : (std::max)(0, screen.cols() - 1));
        if (col > 0 && col < screen.cols() && screen.cell(row, col).width == 0)
        {
            if (boundary && point.x - left >= col * width)
                ++col;
            else
                --col;
        }
        return {row, col};
    }

    int glyphEnd(Position cell) const
    {
        const int cellWidth = (std::max)(1, static_cast<int>(screen.cell(cell.row, cell.col).width));
        return (std::min)(screen.cols(), cell.col + cellWidth);
    }

    bool wordSeparator(Position point) const
    {
        const auto codepoint = screen.cell(point.row, point.col).chars[0];
        constexpr std::wstring_view separators = L" ()[]{}',\"\u0060";
        return !codepoint || (codepoint <= 0xffff && separators.find(static_cast<wchar_t>(codepoint)) != separators.npos);
    }

    Selection word(Position point) const
    {
        if (wordSeparator(point))
            return {point, {point.row, glyphEnd(point)}};
        auto begin = point;
        int end = glyphEnd(point);
        while (begin.col > 0)
        {
            int col = begin.col - 1;
            if (col > 0 && screen.cell(point.row, col).width == 0)
                --col;
            if (wordSeparator({point.row, col}))
                break;
            begin.col = col;
        }
        while (end < screen.cols() && !wordSeparator({point.row, end}))
            end = glyphEnd({point.row, end});
        return {begin, {point.row, end}};
    }

    int logicalStart(int row) const
    {
        while (row > 0 && screen.wrapped(row))
            --row;
        return row;
    }

    int logicalEnd(int row) const
    {
        while (row + 1 < totalRows() && screen.wrapped(row + 1))
            ++row;
        return row;
    }

    const Selection* activeSelection() const
    {
        return selection ? &*selection : match ? &*match : nullptr;
    }

    std::wstring selectedText() const
    {
        const auto* range = activeSelection();
        if (!range)
            return {};
        std::wstring result;
        for (int row = range->start.row; row <= range->end.row && row < totalRows(); ++row)
        {
            const int low = range->rectangular || row == range->start.row ? range->start.col : 0;
            const int high = range->rectangular || row == range->end.row ? range->end.col : screen.cols();
            if (row == range->end.row && high == 0 && !range->rectangular)
                break;
            if (row != range->start.row && (range->rectangular || !screen.wrapped(row)))
                result += L"\r\n";
            std::vector<int> columns;
            const auto line = screen.text(row, &columns);
            for (size_t i = 0; i < line.size() && i < columns.size(); ++i)
            {
                if (columns[i] >= high)
                    break;
                if (columns[i] >= low)
                    result += line[i];
            }
        }
        return result;
    }

    void paste()
    {
        auto bytes = clipboardText(window);
        if (bytes.empty())
            return;
        beforeInput();
        screen.paste(bytes);
    }

    void startSelection(POINT point, bool extend)
    {
        SetCapture(window);
        selecting = true;
        selectionChanged = false;
        const auto current = glyph(point, true);
        const auto cell = glyph(point, false);
        const DWORD now = GetTickCount();
        const bool withinClickRange = std::abs(point.x - lastClick.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
            std::abs(point.y - lastClick.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        clicks = withinClickRange && now - clickTick <= GetDoubleClickTime() ? clicks % 3 + 1 : 1;
        lastClick = point;
        clickTick = now;
        rectangle = down(VK_MENU) && !altGr();
        if (extend && selection)
        {
            anchor = selection->start;
            moveSelection(point);
        }
        else if (!rectangle && clicks == 2)
        {
            selection = word(cell);
            anchor = selection->start;
            selectionChanged = true;
        }
        else if (!rectangle && clicks == 3)
        {
            selection = Selection{{logicalStart(cell.row), 0}, {logicalEnd(cell.row), screen.cols()}};
            anchor = selection->start;
            selectionChanged = true;
        }
        else
        {
            anchor = current;
            selection.reset();
        }
        match.reset();
        repaint();
    }

    void moveSelection(POINT point)
    {
        RECT bounds{};
        GetClientRect(window, &bounds);
        const auto visibleBottom = (std::min)(static_cast<long long>(bounds.bottom),
            top + static_cast<long long>(screen.rows()) * height);
        if (point.y < top)
            scrollTo(firstRow() - 1);
        else if (point.y >= visibleBottom)
            scrollTo(firstRow() + 1);
        const auto current = glyph(point, true);
        if (rectangle)
        {
            const int startCol = (std::min)(anchor.col, current.col);
            const int endCol = (std::max)(anchor.col, current.col);
            if (startCol < endCol)
                selection = Selection{{(std::min)(anchor.row, current.row), startCol},
                    {(std::max)(anchor.row, current.row), endCol}, true};
            else
                selection.reset();
        }
        else if (current < anchor)
            selection = Selection{current, anchor};
        else if (anchor < current)
            selection = Selection{anchor, current};
        else
            selection.reset();
        selectionChanged = true;
        repaint();
    }

    void finishSelection()
    {
        if (!selecting)
            return;
        selecting = false;
        if (!reportedButtons && GetCapture() == window)
            ReleaseCapture();
        if (copyOnSelect && selectionChanged && selection && IsWindowVisible(window))
            copyText(window, selectedText());
    }


    void contextMenu(POINT point)
    {
        const auto owner = GetWindowLongPtrW(window, GWLP_USERDATA);
        if (!owner)
            return;
        const auto shortcut = events.tabShortcut;
        const auto tabLabel = [&](std::wstring text, TabCommand action)
        {
            if (shortcut)
            {
                const auto keys = shortcut(action);
                if (!keys.empty())
                {
                    text += L'\t';
                    text += keys;
                }
            }
            return text;
        };
        const auto newLabel = tabLabel(L"&New Tab", TabCommand::New);
        const auto closeLabel = tabLabel(L"C&lose Tab", TabCommand::Close);

        const auto menu = CreatePopupMenu();
        if (!menu)
            return;
        enum : UINT { findText = 1, newTab, closeTab, copy, pasteText, selectAll, pageUp, pageDown, lineUp, lineDown };
        const UINT tabFlags = MF_STRING | (events.tabCommand ? MF_ENABLED : MF_GRAYED);
        const bool scrollable = !screen.alternate();
        const UINT scrollFlags = MF_STRING | (scrollable ? MF_ENABLED : MF_GRAYED);
        AppendMenuW(menu, MF_STRING, findText, L"&Find\tCtrl+F");
        AppendMenuW(menu, tabFlags, newTab, newLabel.c_str());
        AppendMenuW(menu, tabFlags, closeTab, closeLabel.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (activeSelection() ? MF_ENABLED : MF_GRAYED), copy, L"&Copy\tCtrl+Shift+C");
        AppendMenuW(menu, MF_STRING, pasteText, L"&Paste\tCtrl+Shift+V");
        AppendMenuW(menu, MF_STRING, selectAll, L"Select &All");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, scrollFlags, pageUp, scrollable ? L"P&age Up\tShift+PgUp" : L"P&age Up");
        AppendMenuW(menu, scrollFlags, pageDown, scrollable ? L"Page &Down\tShift+PgDn" : L"Page &Down");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, scrollFlags, lineUp, L"Line &Up");
        AppendMenuW(menu, scrollFlags, lineDown, L"Line D&own");

        const auto command = TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
            point.x, point.y, window, nullptr);
        DestroyMenu(menu);
        // A process can exit and close its tab while the menu pumps messages.
        if (!command || !IsWindowVisible(window) || GetWindowLongPtrW(window, GWLP_USERDATA) != owner)
            return;
        switch (command)
        {
        case findText:
            openSearch();
            break;
        case newTab:
        case closeTab:
            if (const auto callback = events.tabCommand)
                callback(command == newTab ? TabCommand::New : TabCommand::Close);
            return;
        case copy:
            copyText(window, selectedText());
            break;
        case pasteText:
            paste();
            break;
        case selectAll:
            match.reset();
            selection = Selection{{0, 0}, {totalRows() - 1, screen.cols()}};
            repaint();
            break;
        case pageUp:
        case pageDown:
        case lineUp:
        case lineDown:
            if (!screen.alternate())
            {
                constexpr std::array<WPARAM, 4> scrollCommands{SB_PAGEUP, SB_PAGEDOWN, SB_LINEUP, SB_LINEDOWN};
                SendMessageW(window, WM_VSCROLL, scrollCommands[command - pageUp], 0);
            }
            break;
        }
    }

    bool overGrid(POINT point) const
    {
        return point.x >= left && point.y >= top &&
            point.x < left + static_cast<long long>(screen.cols()) * width &&
            point.y < top + static_cast<long long>(screen.rows()) * height;
    }

    void clearLinkHover()
    {
        links.clear();
        linkPress = false;
        if (std::exchange(linkHover, false))
            repaint();
    }

    bool updateLinkHover(POINT point)
    {
        if (!overGrid(point))
        {
            clearLinkHover();
            return false;
        }
        const auto position = glyph(point, false);
        if (linkHover && links.hovered(position.row, position.col))
            return true;
        links.hover(position.row, position.col);
        const bool hit = links.hovered(position.row, position.col);
        if (std::exchange(linkHover, hit) || hit)
            repaint();
        return hit;
    }

    void reportPosition(POINT point)
    {
        const auto position = glyph(point, false);
        if (reportedButtons || position.row >= screen.history())
            screen.mouse(std::clamp(position.row - screen.history(), 0, screen.rows() - 1),
                position.col, modifiers(down(VK_CONTROL), down(VK_MENU), down(VK_SHIFT)));
    }

    bool pointer(UINT msg, WPARAM wp, LPARAM lp)
    {
        if (!IsWindowVisible(window))
            return false;
        if (msg == WM_MOUSEWHEEL)
        {
            wheel += GET_WHEEL_DELTA_WPARAM(wp);
            const int steps = wheel / WHEEL_DELTA;
            wheel %= WHEEL_DELTA;
            if (screen.mouseEnabled() && !down(VK_SHIFT) && firstRow() == screen.history())
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(window, &point);
                reportPosition(point);
                for (int i = 0; i < std::abs(steps); ++i)
                    screen.button(steps > 0 ? 4 : 5, true,
                        modifiers(down(VK_CONTROL), down(VK_MENU), down(VK_SHIFT)));
            }
            else
            {
                UINT lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                const int step = lines == WHEEL_PAGESCROLL ? screen.rows() : static_cast<int>((std::min)(lines, 10000u));
                scrollTo(firstRow() - steps * step);
            }
            return true;
        }

        const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const bool shift = down(VK_SHIFT);
        const bool report = screen.mouseEnabled() && !shift && firstRow() == screen.history();
        if (msg == WM_MOUSEMOVE)
        {
            if (selecting && (point.x != lastClick.x || point.y != lastClick.y))
            {
                clearLinkHover();
                moveSelection(point);
            }
            if (reportedButtons || (!selecting && report))
            {
                clearLinkHover();
                reportPosition(point);
            }
            else if (!selecting)
            {
                if (!trackingMouse)
                {
                    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
                    trackingMouse = TrackMouseEvent(&track) != FALSE;
                }
                if (updateLinkHover(point))
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                else
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            }
            return true;
        }

        const bool press = msg != WM_LBUTTONUP && msg != WM_MBUTTONUP && msg != WM_RBUTTONUP;
        int button = 0;
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_LBUTTONUP)
            button = 1;
        else if (msg == WM_MBUTTONDOWN || msg == WM_MBUTTONDBLCLK || msg == WM_MBUTTONUP)
            button = 2;
        else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK || msg == WM_RBUTTONUP)
            button = 3;
        if (!button)
            return false;
        if (press)
            SetFocus(window);

        const int mask = 1 << button;
        // The recipient of a button press also owns its release, even when Shift or mouse mode changes.
        if ((reportedButtons & mask) || (press && report))
        {
            clearLinkHover();
            if (press)
            {
                reportedButtons |= mask;
                SetCapture(window);
            }
            reportPosition(point);
            screen.button(button, press, modifiers(down(VK_CONTROL), down(VK_MENU), shift));
            if (!press)
            {
                reportedButtons &= ~mask;
                if (!reportedButtons && !selecting && GetCapture() == window)
                    ReleaseCapture();
            }
            return true;
        }

        if (button == 1)
        {
            if (press)
            {
                linkPress = msg == WM_LBUTTONDOWN && !shift && !down(VK_MENU) && updateLinkHover(point);
                startSelection(point, shift);
                linkPress = linkPress && clicks == 1;
            }
            else if (selecting)
            {
                const auto position = glyph(point, false);
                const bool activate = linkPress && !selectionChanged && overGrid(point) &&
                    links.hovered(position.row, position.col);
                linkPress = false;
                finishSelection();
                if (activate && IsWindowVisible(window))
                    links.activate(position.row, position.col);
            }
        }
        else if (button == 2)
        {
            if (press && middlePaste)
                paste();
        }
        else if (press)
            localRightDown = true;
        else if (std::exchange(localRightDown, false) && !selecting)
        {
            RECT client{};
            POINT location = point;
            if (GetClientRect(window, &client) && PtInRect(&client, point) && ClientToScreen(window, &location))
                contextMenu(location);
        }
        return true;
    }

    bool searchOpen() const
    {
        return search[queryEdit] && (GetWindowLongPtrW(search[queryEdit], GWL_STYLE) & WS_VISIBLE) != 0;
    }

    void layoutSearch()
    {
        if (!search[0])
            return;
        RECT client{};
        GetClientRect(window, &client);
        const int boxWidth = std::clamp(client.right - 12, 0L, 310L);
        const int boxHeight = (std::max)(height + 6, 22);
        const int buttonWidth = (std::min)(boxHeight, boxWidth / searchCount);
        const int editWidth = boxWidth - (searchCount - 1) * buttonWidth;
        int x = (std::max)(0L, client.right - boxWidth - 6);
        const int y = 6;
        for (size_t i = 0; i < search.size(); ++i)
        {
            const int controlWidth = i == 0 ? editWidth : buttonWidth;
            MoveWindow(search[i], x, y, controlWidth, boxHeight, TRUE);
            SendMessageW(search[i], WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            x += controlWidth;
        }
    }

    bool createSearch()
    {
        const auto module = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window, GWLP_HINSTANCE));
        constexpr std::array<const wchar_t*, searchCount> captions{L"", L"Aa", L".*", L"\u2191", L"\u2193", L"\u00d7"};
        for (size_t i = 0; i < search.size(); ++i)
        {
            const DWORD controlStyle = i == 0 ? WS_BORDER | ES_AUTOHSCROLL : BS_OWNERDRAW;
            search[i] = CreateWindowExW(0, i == 0 ? L"EDIT" : L"BUTTON", captions[i], WS_CHILD | WS_TABSTOP | controlStyle,
                0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(searchEditId + i)), module, nullptr);
            if (!search[i])
            {
                for (auto& control : search)
                {
                    if (control)
                        DestroyWindow(control);
                    control = nullptr;
                }
                return false;
            }
        }
        layoutSearch();
        return true;
    }

    void openSearch()
    {
        if (!search[0] && !createSearch())
            return;
        const auto text = selectedText();
        if (!text.empty() && text.find_first_of(L"\r\n") == text.npos)
        {
            settingQuery = true;
            SetWindowTextW(search[0], text.c_str());
            settingQuery = false;
        }
        for (const auto control : search)
            ShowWindow(control, SW_SHOWNA);
        SetFocus(search[0]);
        SendMessageW(search[0], EM_SETSEL, 0, -1);
        find(false, true);
    }

    void closeSearch()
    {
        for (const auto control : search)
            if (control)
                ShowWindow(control, SW_HIDE);
        if (searchScheduled)
            KillTimer(window, searchTimer);
        searchScheduled = queryChanged = searchOutput = invalidQuery = false;
        searchRequest.reset();
        match.reset();
        selection.reset();
        query.clear();
        searchLine = {};
        expression.reset();
        std::vector<Selection>().swap(searchMatches);
        miss = false;
        SetFocus(window);
        repaint();
    }

    auto matchAtOrAfter(Position position) const
    {
        return std::lower_bound(searchMatches.begin(), searchMatches.end(), position,
            [](const Selection& range, Position cell) { return range.start < cell; });
    }

    auto matchAfter(Position position) const
    {
        return std::upper_bound(searchMatches.begin(), searchMatches.end(), position,
            [](Position cell, const Selection& range) { return cell < range.start; });
    }

    bool searchHit(Position position) const
    {
        const auto next = matchAfter(position);
        return next != searchMatches.begin() && std::prev(next)->contains(position) &&
            (!match || !match->contains(position));
    }

    void scheduleSearch(UINT delay)
    {
        if (!searchScheduled && SetTimer(window, searchTimer, delay, nullptr))
            searchScheduled = true;
    }

    void clearSearchFrom(int row)
    {
        searchMatches.erase(matchAtOrAfter({row, 0}), searchMatches.cend());
        searchRow = row;
        searchLine.reset(row);
    }

    void synchronizeSearch()
    {
        const auto discardedRows = screen.discarded();
        const int history = screen.history();
        const int columns = screen.cols();
        const int rows = screen.rows();
        const bool alternateScreen = screen.alternate();
        const auto delta = discardedRows - indexedDiscarded;
        if (columns != indexedColumns || rows != indexedRows || alternateScreen != indexedAlternate ||
            delta < 0 || delta > indexedHistory)
            clearSearchFrom(0);
        else if (searchOutput)
        {
            const int shift = static_cast<int>(delta);
            const int stableRows = logicalStart(std::clamp(indexedHistory - shift, 0, history));
            if (shift)
            {
                searchMatches.erase(searchMatches.cbegin(), matchAtOrAfter({shift, 0}));
                for (auto& range : searchMatches)
                {
                    range.start.row -= shift;
                    range.end.row -= shift;
                }
                searchRow = (std::max)(0, searchRow - shift);
            }
            if (shift || searchRow >= stableRows)
                clearSearchFrom((std::min)(searchRow, stableRows));
        }
        indexedHistory = history;
        indexedColumns = columns;
        indexedRows = rows;
        indexedAlternate = alternateScreen;
        indexedDiscarded = discardedRows;
        searchOutput = false;
    }

    void beginSearch()
    {
        queryChanged = false;
        invalidQuery = false;
        clearSearchFrom(0);
        match.reset();
        expression.reset();
        const int length = GetWindowTextLengthW(search[queryEdit]);
        query.resize(static_cast<size_t>(length) + 1);
        query.resize(static_cast<size_t>(GetWindowTextW(search[queryEdit], query.data(), length + 1)));
        if (!query.empty() && useRegex)
        {
            boost::regex_constants::syntax_option_type flags = boost::regex_constants::normal;
            if (!matchCase)
                flags |= boost::regex_constants::icase;
            expression.emplace(query, flags);
        }
    }

    void appendSearchMatch(size_t begin, size_t end)
    {
        if (begin >= end || end > searchLine.cells.size())
            return;
        const auto first = searchLine.cells[begin];
        const auto last = searchLine.cells[end - 1];
        const Position finish{last.row, glyphEnd(last)};
        // Both UTF-16 units of a surrogate pair, and combining marks, map to the same terminal cell.
        if (!searchMatches.empty() && !(searchMatches.back().start < first) && !(searchMatches.back().end < finish))
            return;
        searchMatches.push_back({first, finish});
    }

    void scanSearchStep()
    {
        auto& line = searchLine;
        if (!line.matching)
        {
            const int row = line.nextRow++;
            const auto text = screen.text(row, &line.columns);
            line.text += text;
            for (size_t index = 0; index < text.size(); ++index)
                line.cells.push_back({row, line.columns[index]});
            if (line.nextRow < totalRows() && screen.wrapped(line.nextRow))
                return;
            line.matching = true;
            if (expression && !line.text.empty())
                line.regex = RegexIterator(RegexPosition(line.text.data()),
                    RegexPosition(line.text.data() + line.text.size()), *expression, boost::match_not_null);
            return;
        }
        if (expression)
        {
            if (line.regex != RegexIterator{})
            {
                const auto& range = (*line.regex)[0];
                appendSearchMatch(static_cast<size_t>(range.first.current - line.text.data()),
                    static_cast<size_t>(range.second.current - line.text.data()));
                ++line.regex;
                return;
            }
        }
        else
        {
            const int length = static_cast<int>(line.text.size());
            const int size = static_cast<int>(query.size());
            if (line.literalOffset <= length - size)
            {
                const int found = FindStringOrdinal(FIND_FROMSTART, line.text.data() + line.literalOffset,
                    length - line.literalOffset, query.data(), size, !matchCase);
                if (found >= 0)
                {
                    const int start = line.literalOffset + found;
                    line.literalOffset = start + size;
                    appendSearchMatch(static_cast<size_t>(start), static_cast<size_t>(line.literalOffset));
                    return;
                }
            }
        }
        searchRow = line.nextRow;
        line.reset(searchRow);
    }

    void selectSearchMatch(SearchRequest request)
    {
        match.reset();
        if (searchMatches.empty())
            return;
        selection.reset();
        auto found = request.backwards == request.inclusive ? matchAfter(request.start) : matchAtOrAfter(request.start);
        if (request.backwards)
        {
            if (found == searchMatches.cbegin())
                found = searchMatches.cend();
            --found;
        }
        else if (found == searchMatches.cend())
            found = searchMatches.cbegin();
        match = *found;
        if (match->start.row < firstRow() || match->start.row >= firstRow() + screen.rows())
            scrollTo(match->start.row);
        else if (match->end.row >= firstRow() + screen.rows() && match->end.row - match->start.row < screen.rows())
            scrollTo(match->end.row - screen.rows() + 1);
    }

    void refreshSearch()
    {
        try
        {
            if (queryChanged)
                beginSearch();
            synchronizeSearch();
            if (!query.empty() && !invalidQuery)
            {
                const auto deadline = GetTickCount64() + 7;
                while (searchRow < totalRows() && GetTickCount64() <= deadline)
                    scanSearchStep();
                if (searchRow < totalRows())
                {
                    repaint();
                    scheduleSearch(searchRefresh);
                    return;
                }
            }
        }
        catch (const std::runtime_error&)
        {
            // Invalid or too complex patterns leave the query editable and the terminal responsive.
            invalidQuery = true;
            clearSearchFrom(0);
            expression.reset();
            match.reset();
        }
        if (const auto request = std::exchange(searchRequest, std::nullopt))
            selectSearchMatch(*request);
        else if (match)
        {
            const auto found = matchAtOrAfter(match->start);
            if (found == searchMatches.cend() || match->start < found->start ||
                match->end < found->end || found->end < match->end)
                match.reset();
        }
        miss = invalidQuery || (!query.empty() && searchMatches.empty());
        InvalidateRect(search[queryEdit], nullptr, TRUE);
        repaint();
    }

    void find(bool backwards, bool incremental = false)
    {
        if (!searchOpen())
            return;
        const auto* previous = activeSelection();
        const SearchRequest request{previous ? previous->start : Position{firstRow(), 0},
            backwards, incremental || !previous};
        if (incremental)
        {
            queryChanged = true;
            if (searchScheduled)
            {
                KillTimer(window, searchTimer);
                searchScheduled = false;
            }
        }
        if (queryChanged || searchOutput || searchScheduled)
        {
            searchRequest = request;
            scheduleSearch(incremental ? searchDebounce : searchRefresh);
        }
        else
        {
            selectSearchMatch(request);
            repaint();
        }
    }

    bool drawSearchButton(const DRAWITEMSTRUCT& item) const
    {
        if (std::find(search.begin() + 1, search.end(), item.hwndItem) == search.end())
            return false;
        const bool toggled = (item.hwndItem == search[matchCaseButton] && matchCase) ||
            (item.hwndItem == search[regexButton] && useRegex);
        const bool pressed = toggled || (item.itemState & ODS_SELECTED) != 0;
        SetDCBrushColor(item.hDC, dark ? (pressed ? RGB(78, 78, 78) : RGB(58, 58, 58)) :
            (pressed ? RGB(205, 220, 237) : RGB(242, 242, 242)));
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        FillRect(item.hDC, &item.rcItem, brush);
        SetDCBrushColor(item.hDC, toggled ? (dark ? RGB(155, 208, 255) : RGB(32, 98, 160)) :
            (dark ? RGB(100, 100, 100) : RGB(175, 175, 175)));
        FrameRect(item.hDC, &item.rcItem, brush);
        wchar_t text[8]{};
        GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
        const auto oldFont = font ? SelectObject(item.hDC, font) : nullptr;
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, dark ? RGB(230, 230, 230) : RGB(34, 34, 34));
        RECT textRect = item.rcItem;
        DrawTextW(item.hDC, text, -1, &textRect, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        if (oldFont)
            SelectObject(item.hDC, oldFont);
        if (item.itemState & ODS_FOCUS)
        {
            InflateRect(&textRect, -3, -3);
            DrawFocusRect(item.hDC, &textRect);
        }
        return true;
    }

    bool imeInProgress(HWND control) const
    {
        if (control == window)
            return composing;
        const auto context = ImmGetContext(control);
        if (!context)
            return false;
        const bool active = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) > 0;
        ImmReleaseContext(control, context);
        return active;
    }

    void clearPreedit()
    {
        if (!preedit.cells.empty())
            repaint();
        preedit.cells.clear();
        imeCells.clear();
        imeCaret = 0;
    }

    void endComposition()
    {
        clearPreedit();
        composing = false;
        openCandidates = 0;
    }

    void setPreedit(std::wstring_view text, const std::vector<BYTE>& attributes, LONG caret)
    {
        imeCells.clear();
        imeCaret = 0;
        const size_t caretOffset = caret < 0 ? text.size() : static_cast<size_t>(caret);
        for (size_t offset = 0; offset < text.size();)
        {
            const size_t start = offset;
            const uint32_t value = imeCodepoint(text, offset);
            const int columns = vterm_unicode_width(value);
            if (columns < 0)
                continue;
            if (columns == 0 && !imeCells.empty())
            {
                const size_t base = imeCells.size() - (imeCells.back().width == 0 ? 2 : 1);
                auto& chars = imeCells[base].chars;
                const auto free = std::find(std::begin(chars), std::end(chars), 0u);
                if (free != std::end(chars))
                    *free = value;
            }
            else
            {
                const BYTE attribute = start < attributes.size() ? attributes[start] : ATTR_INPUT;
                VTermScreenCell cell{};
                cell.chars[0] = columns == 0 ? 0x25ccu : value;
                if (columns == 0)
                    cell.chars[1] = value;
                cell.width = static_cast<char>((std::max)(1, columns));
                cell.fg.type = VTERM_COLOR_DEFAULT_FG;
                cell.bg.type = VTERM_COLOR_DEFAULT_BG;
                cell.attrs.reverse = attribute == ATTR_TARGET_CONVERTED || attribute == ATTR_TARGET_NOTCONVERTED;
                cell.attrs.underline = attribute == ATTR_INPUT_ERROR ? VTERM_UNDERLINE_DOUBLE : VTERM_UNDERLINE_SINGLE;
                imeCells.push_back(cell);
                if (columns == 2)
                    imeCells.push_back({});
            }
            if (start < caretOffset)
                imeCaret = imeCells.size();
        }
        placeIme();
        repaint();
    }

    void placeIme()
    {
        if (!composing || GetFocus() != window || firstRow() != screen.history())
            return;
        const auto cursor = screen.cursor();
        const int cols = screen.cols();
        const int cursorColumn = std::clamp(static_cast<int>(cursor.x), 0, cols - 1);
        preedit.row = std::clamp(static_cast<int>(cursor.y), 0, screen.rows() - 1);
        preedit.column = preedit.caretColumn = cursorColumn;

        const auto capacity = static_cast<size_t>(cols);
        const auto length = imeCells.size();
        size_t start = 0;
        if (length > capacity && imeCaret >= capacity)
            start = (std::min)(imeCaret - capacity + 1, length - capacity);
        if (start < length && imeCells[start].width == 0)
            ++start;
        size_t end = (std::min)(length, start + capacity);
        if (end > start && end < length && imeCells[end].width == 0)
            --end;
        preedit.cells.assign(imeCells.begin() + start, imeCells.begin() + end);
        const int span = static_cast<int>(end - start);
        if (span)
        {
            // Shift left at the right edge so a candidate remains visible without splitting a wide cell.
            preedit.column = (std::min)(cursorColumn, cols - span);
            const auto relativeCaret = std::clamp(imeCaret, start, end) - start;
            preedit.caretColumn = (std::min)(cols - 1, preedit.column + static_cast<int>(relativeCaret));
        }

        const ImeContext context(window);
        if (!context.get())
            return;
        // Keep the list at the start of raw input as the user types. When
        // converting part of a phrase the IME moves the caret to that clause.
        const auto isTarget = [](const VTermScreenCell& cell) { return cell.width && cell.attrs.reverse; };
        const bool partialTarget = imeCaret < length &&
            std::any_of(imeCells.begin(), imeCells.end(), isTarget) &&
            std::any_of(imeCells.begin(), imeCells.end(), [](const VTermScreenCell& cell) {
                return cell.width && !cell.attrs.reverse;
            });
        const LONG x = left + (partialTarget ? preedit.caretColumn : preedit.column) * width;
        const LONG y = top + preedit.row * height;
        CANDIDATEFORM candidate{};
        candidate.dwStyle = CFS_EXCLUDE;
        // Match Scintilla: anchor near the caret and keep the entire text row clear.
        candidate.ptCurrentPos = {x, y + (std::max)(4, height / 4)};
        candidate.rcArea = {left, y, left + cols * width, y + height};
        const DWORD indices = openCandidates ? openCandidates : 1;
        for (DWORD index = 0; index < 32; ++index)
        {
            if (indices & (DWORD{1} << index))
            {
                candidate.dwIndex = index;
                ImmSetCandidateWindow(context.get(), &candidate);
            }
        }
    }

    bool updateComposition(WPARAM unit, LPARAM flags)
    {
        constexpr LPARAM updates = GCS_COMPSTR | GCS_COMPATTR | GCS_CURSORPOS | GCS_COMPCLAUSE | CS_INSERTCHAR;
        if (!flags)
        {
            endComposition();
            return true;
        }
        if (GetFocus() != window)
            return true;

        std::optional<std::wstring> committed, current;
        std::vector<BYTE> attributes;
        LONG caret = -1;
        {
            const ImeContext context(window);
            if (!context.get())
                return false;
            if (flags & GCS_RESULTSTR)
                committed = imeBuffer<std::wstring>(context.get(), GCS_RESULTSTR);
            if (flags & updates)
            {
                current = imeBuffer<std::wstring>(context.get(), GCS_COMPSTR);
                if ((flags & CS_INSERTCHAR) && (!current || current->empty()) && unit <= 0xffff)
                    current.emplace(1, static_cast<wchar_t>(unit));
                if (current && !current->empty())
                {
                    if (auto read = imeBuffer<std::vector<BYTE>>(context.get(), GCS_COMPATTR))
                        attributes = std::move(*read);
                    caret = (flags & CS_NOMOVECARET) ? 0 :
                        ImmGetCompositionStringW(context.get(), GCS_CURSORPOS, nullptr, 0);
                }
            }
        }

        if (flags & GCS_RESULTSTR)
        {
            clearPreedit();
            if (!committed)
                return false;
            if (!committed->empty())
            {
                highSurrogate = 0;
                beforeInput();
                for (size_t offset = 0; offset < committed->size();)
                    screen.character(imeCodepoint(*committed, offset), VTERM_MOD_NONE);
            }
        }
        if (current)
        {
            composing = true;
            scrollTo(screen.history());
            setPreedit(*current, attributes, caret);
        }
        return true;
    }

    void codepoint(unsigned value, bool alt)
    {
        beforeInput();
        screen.character(value, modifiers(false, alt, false));
    }

    void character(wchar_t unit, bool alt, unsigned repeat)
    {
        if (unit >= 0xd800 && unit <= 0xdbff)
        {
            highSurrogate = unit;
            return;
        }
        unsigned value = unit;
        if (unit >= 0xdc00 && unit <= 0xdfff)
            value = highSurrogate ? 0x10000 + ((highSurrogate - 0xd800) << 10) + (unit - 0xdc00) : 0xfffd;
        else if (highSurrogate)
            codepoint(0xfffd, alt);
        highSurrogate = 0;
        for (unsigned i = 0; i < repeat; ++i)
            codepoint(value, alt);
    }

    bool translate(MSG& msg)
    {
        if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN)
            return false;
        const auto control = std::find(search.begin(), search.end(), msg.hwnd);
        const bool inSearch = searchOpen() && control != search.end();
        if (!inSearch && msg.hwnd != window)
            return false;
        const auto key = static_cast<UINT>(msg.wParam);
        const bool ctrl = down(VK_CONTROL);
        const bool alt = down(VK_MENU);
        const bool shift = down(VK_SHIFT);
        const bool repeat = (msg.lParam & (1L << 30)) != 0;
        const bool composingInput = key == VK_PROCESSKEY || altGr() || imeInProgress(msg.hwnd);
        if (!composingInput)
        {
            if (alt && !ctrl && (key == VK_F4 || key == VK_SPACE || key == VK_MENU))
                return false;
            if (ctrl && !alt && !shift && key == 'F')
            {
                if (!repeat)
                {
                    if (inSearch)
                    {
                        SetFocus(search[0]);
                        SendMessageW(search[0], EM_SETSEL, 0, -1);
                    }
                    else
                        openSearch();
                }
                return true;
            }
            if (inSearch)
            {
                if (key == VK_ESCAPE && !alt)
                {
                    closeSearch();
                    return true;
                }
                if (key == VK_RETURN && !alt && !ctrl)
                {
                    if (control == search.begin())
                        find(shift);
                    else
                        SendMessageW(*control, BM_CLICK, 0, 0);
                    return true;
                }
                if (key == VK_TAB && !alt && !ctrl)
                {
                    const auto index = static_cast<size_t>(control - search.begin());
                    SetFocus(search[(index + (shift ? search.size() - 1 : 1)) % search.size()]);
                    return true;
                }
            }
            else
            {
                if (ctrl && !alt && key == 'C')
                {
                    if (shift || activeSelection())
                    {
                        if (!repeat)
                            copyText(window, selectedText());
                    }
                    else
                    {
                        beforeInput();
                        screen.character('c', VTERM_MOD_CTRL);
                    }
                    return true;
                }
                if (!alt && ((ctrl && key == 'V') || (!ctrl && shift && key == VK_INSERT)))
                {
                    if (!repeat)
                        paste();
                    return true;
                }
                if (shift && !ctrl && !alt && !screen.alternate() && (key == VK_PRIOR || key == VK_NEXT))
                {
                    scrollTo(firstRow() + (key == VK_PRIOR ? -screen.rows() : screen.rows()));
                    return true;
                }
                const auto special = terminalKey(key, (msg.lParam & (1L << 24)) != 0);
                if (special != VTERM_KEY_NONE)
                {
                    beforeInput();
                    const auto count = (std::max)(1u, static_cast<unsigned>(LOWORD(msg.lParam)));
                    for (unsigned i = 0; i < count; ++i)
                        screen.key(special, modifiers(ctrl, alt, shift));
                    return true;
                }
            }
        }

        // Handle native character translation inside the page so the editor's
        // global accelerator table cannot consume ordinary shell or search keys.
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        return true;
    }


    bool message(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result)
    {
        result = 0;
        switch (msg)
        {
        case WM_CHAR:
        case WM_SYSCHAR:
            character(static_cast<wchar_t>(wp), msg == WM_SYSCHAR && !altGr() && (lp & (1L << 29)),
                (std::max)(1u, static_cast<unsigned>(LOWORD(lp))));
            return true;
        case WM_UNICHAR:
            if (wp == UNICODE_NOCHAR)
                result = TRUE;
            else if (wp <= 0x10ffff && (wp < 0xd800 || wp > 0xdfff))
                codepoint(static_cast<unsigned>(wp), false);
            return true;
        case WM_IME_SETCONTEXT:
            if (!wp)
                endComposition();
            return false;
        case WM_IME_STARTCOMPOSITION:
            endComposition();
            highSurrogate = 0;
            composing = true;
            scrollTo(screen.history());
            placeIme();
            return true;
        case WM_IME_COMPOSITION:
            // Default processing would deliver another character message for a result we consume here.
            return updateComposition(wp, lp);
        case WM_IME_ENDCOMPOSITION:
            endComposition();
            result = DefWindowProcW(window, msg, wp, lp);
            return true;
        case WM_IME_NOTIFY:
            if (wp == IMN_OPENCANDIDATE)
            {
                openCandidates |= static_cast<DWORD>(lp);
                placeIme();
            }
            else if (wp == IMN_CLOSECANDIDATE)
                openCandidates &= ~static_cast<DWORD>(lp);
            return false;
        case WM_KILLFOCUS:
            highSurrogate = 0;
            endComposition();
            return false;
        case WM_GETDLGCODE:
            result = DLGC_WANTALLKEYS | DLGC_WANTCHARS;
            return true;
        case WM_COPY:
            copyText(window, selectedText());
            return true;
        case WM_PASTE:
            paste();
            return true;
        case WM_VSCROLL:
            return scrollBar(wp);
        case WM_MOUSELEAVE:
            trackingMouse = false;
            clearLinkHover();
            return true;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && reinterpret_cast<HWND>(wp) == window && linkHover)
            {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                result = TRUE;
                return true;
            }
            return false;
        case WM_CANCELMODE:
            localRightDown = false;
            clearLinkHover();
            if (GetCapture() == window)
                ReleaseCapture();
            return false;
        case WM_CAPTURECHANGED:
        {
            selecting = false;
            localRightDown = false;
            clearLinkHover();
            const int buttons = std::exchange(reportedButtons, 0);
            for (int button = 1; button <= 3; ++button)
                if (buttons & (1 << button))
                    screen.button(button, false, modifiers(down(VK_CONTROL), down(VK_MENU), down(VK_SHIFT)));
            return false;
        }
        case WM_TIMER:
            if (wp != searchTimer)
                return false;
            if (searchScheduled)
            {
                KillTimer(window, searchTimer);
                searchScheduled = false;
                if (searchOpen())
                    refreshSearch();
            }
            return true;
        case WM_COMMAND:
        {
            const auto source = reinterpret_cast<HWND>(lp);
            if (!source || std::find(search.begin(), search.end(), source) == search.end())
                return false;
            if (source == search[queryEdit] && HIWORD(wp) == EN_CHANGE && searchOpen() && !settingQuery)
                find(false, true);
            else if (HIWORD(wp) == BN_CLICKED)
            {
                if (source == search[matchCaseButton] || source == search[regexButton])
                {
                    auto& option = source == search[matchCaseButton] ? matchCase : useRegex;
                    option = !option;
                    InvalidateRect(source, nullptr, FALSE);
                    find(false, true);
                }
                else if (source == search[previousButton])
                    find(true);
                else if (source == search[nextButton])
                    find(false);
                else if (source == search[closeButton])
                    closeSearch();
            }
            return true;
        }
        case WM_CTLCOLOREDIT:
            if (search[0] && reinterpret_cast<HWND>(lp) == search[0])
            {
                const auto dc = reinterpret_cast<HDC>(wp);
                const auto background = miss ? (dark ? RGB(85, 43, 43) : RGB(255, 226, 226)) :
                    (dark ? RGB(45, 45, 45) : RGB(255, 255, 255));
                SetBkColor(dc, background);
                SetTextColor(dc, dark ? RGB(230, 230, 230) : RGB(34, 34, 34));
                const auto brush = miss ? missingBackground : searchBackground;
                result = reinterpret_cast<LRESULT>(brush ? brush : GetSysColorBrush(COLOR_WINDOW));
                return true;
            }
            return false;
        case WM_DRAWITEM:
            if (lp && drawSearchButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)))
            {
                result = TRUE;
                return true;
            }
            return false;
        default:
            return pointer(msg, wp, lp);
        }
    }

    void layout(int cellWidth, int cellHeight, int x, int y, HFONT textFont, bool isDark)
    {
        width = (std::max)(1, cellWidth);
        height = (std::max)(1, cellHeight);
        left = x;
        top = y;
        font = textFont;
        if (!searchBackground || dark != isDark)
        {
            dark = isDark;
            if (searchBackground)
                DeleteObject(searchBackground);
            if (missingBackground)
                DeleteObject(missingBackground);
            searchBackground = CreateSolidBrush(dark ? RGB(45, 45, 45) : RGB(255, 255, 255));
            missingBackground = CreateSolidBrush(dark ? RGB(85, 43, 43) : RGB(255, 226, 226));
        }
        layoutSearch();
        updateScroll();
        placeIme();
    }

    void output()
    {
        clearLinkHover();
        const auto removed = screen.discarded();
        const bool newAlternate = screen.alternate();
        if (alternate != newAlternate || removed < discarded)
        {
            follow = true;
            viewRow = 0;
            selection.reset();
            match.reset();
            selecting = false;
        }
        else if (removed != discarded)
        {
            const auto delta = removed - discarded;
            viewRow = delta < viewRow ? viewRow - static_cast<int>(delta) : 0;
            if (selecting && anchor.row >= delta)
                anchor.row -= static_cast<int>(delta);
            else if (selecting)
                selecting = false;
            for (auto* range : {&selection, &match})
            {
                if (!*range)
                    continue;
                if ((*range)->start.row < delta)
                    range->reset();
                else
                {
                    (*range)->start.row -= static_cast<int>(delta);
                    (*range)->end.row -= static_cast<int>(delta);
                }
            }
        }
        alternate = newAlternate;
        discarded = removed;
        for (auto* range : {&selection, &match})
        {
            if (*range && ((*range)->end.row >= totalRows() || (*range)->start.col > screen.cols() ||
                (*range)->end.col > screen.cols()))
                range->reset();
        }
        updateScroll();
        placeIme();
        if (searchOpen() && !query.empty() && !invalidQuery)
        {
            searchOutput = true;
            scheduleSearch(searchRefresh);
        }
    }
};

TerminalInteraction::TerminalInteraction(HWND window, TerminalScreen& screen, bool copyOnSelect, bool middlePaste,
    const ViewEvents& events) :
    _impl(std::make_unique<Impl>(window, screen, copyOnSelect, middlePaste, events))
{
}

TerminalInteraction::~TerminalInteraction() = default;

void TerminalInteraction::copyToClipboard(HWND window, const std::wstring& text)
{
    copyText(window, text);
}

void TerminalInteraction::layout(int cellWidth, int cellHeight, int left, int top, HFONT font, bool dark)
{
    _impl->layout(cellWidth, cellHeight, left, top, font, dark);
}

void TerminalInteraction::output()
{
    _impl->output();
}

bool TerminalInteraction::translate(MSG& msg)
{
    return _impl->translate(msg);
}

bool TerminalInteraction::message(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result)
{
    return _impl->message(msg, wp, lp, result);
}

const TerminalPreedit* TerminalInteraction::preedit() const
{
    if (!_impl->composing || _impl->preedit.cells.empty() || _impl->firstRow() != _impl->screen.history())
        return nullptr;
    return &_impl->preedit;
}

int TerminalInteraction::firstRow() const
{
    return _impl->firstRow();
}

bool TerminalInteraction::searchHit(int row, int col) const
{
    if (_impl->queryChanged || _impl->searchMatches.empty() || row < 0 || row >= _impl->totalRows() ||
        col < 0 || col >= _impl->screen.cols())
        return false;
    if (col > 0 && _impl->screen.cell(row, col).width == 0)
        --col;
    return _impl->searchHit({row, col});
}

bool TerminalInteraction::linkHovered(int row, int col) const
{
    return _impl->links.hovered(row, col);
}

bool TerminalInteraction::selected(int row, int col) const
{
    const auto range = _impl->activeSelection();
    if (!range || row < 0 || row >= _impl->totalRows() || col < 0 || col >= _impl->screen.cols())
        return false;
    if (col > 0 && _impl->screen.cell(row, col).width == 0)
        --col;
    return range->contains({row, col});
}
}
