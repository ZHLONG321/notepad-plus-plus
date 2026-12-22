// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "TerminalScreen.h"
#include "TerminalAppearance.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <deque>
#include <utility>

namespace terminal
{
namespace
{
constexpr size_t historyLimit = 10000;
constexpr size_t pasteChunk = 4096;
constexpr uint32_t wideContinuation = UINT32_MAX;

VTermColor rgb(COLORREF color)
{
    VTermColor result{};
    vterm_color_rgb(&result, GetRValue(color), GetGValue(color), GetBValue(color));
    return result;
}

VTermScreenCell blankCell(bool reverse = false)
{
    VTermScreenCell result{};
    result.width = 1;
    result.attrs.reverse = reverse;
    result.fg.type = VTERM_COLOR_DEFAULT_FG;
    result.bg.type = VTERM_COLOR_DEFAULT_BG;
    return result;
}

bool plainBlank(const VTermScreenCell& cell, bool reverse)
{
    const auto& attr = cell.attrs;
    return !cell.chars[0] && cell.width == 1 &&
        VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) && VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) &&
        (attr.reverse != 0) == reverse && !attr.bold && !attr.underline && !attr.italic &&
        !attr.blink && !attr.conceal && !attr.strike && !attr.font && !attr.dwl &&
        !attr.dhl && !attr.small && !attr.baseline;
}

uint32_t unicodeScalar(uint32_t codepoint)
{
    if (codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF))
        return 0xFFFD;
    return codepoint;
}

// The pseudoconsole uses short coordinates. A two-column screen also has
// room for a double-width glyph.
int columnCount(int cols)
{
    return std::clamp(cols, 2, SHRT_MAX);
}

int rowCount(int rows)
{
    return std::clamp(rows, 1, SHRT_MAX);
}
}

struct TerminalScreen::Impl
{
    struct HistoryRow
    {
        std::vector<VTermScreenCell> cells;
        bool continuation;
    };

    Impl(int cols, int rows, const TerminalAppearance& appearance, Output onOutput)
        : output(std::move(onOutput)),
          vt(vterm_new(rowCount(rows), columnCount(cols)), &vterm_free)
    {
        vterm_set_utf8(vt.get(), 1);
        screen = vterm_obtain_screen(vt.get());
        state = vterm_obtain_state(vt.get());
        vterm_screen_enable_altscreen(screen, 1);

        static const auto callbacks = []
        {
            VTermScreenCallbacks result{};
            result.settermprop = &termProperty;
            result.sb_pushline = &pushLine;
            result.sb_popline = &popLine;
            result.sb_clear = &clearHistory;
            return result;
        }();
        static const auto fallbacks = []
        {
            VTermStateFallbacks result{};
            result.osc = &osc;
            return result;
        }();

        vterm_screen_set_callbacks(screen, &callbacks, this);
        vterm_screen_set_unrecognised_fallbacks(screen, &fallbacks, this);
        vterm_output_set_callback(vt.get(), &terminalOutput, this);
        vterm_screen_reset(screen, 1);
        setTheme(appearance);
    }

    void setTheme(const TerminalAppearance& appearance)
    {
        defaultForeground = appearance.foreground;
        defaultBackground = appearance.background;
        const auto fg = rgb(defaultForeground);
        const auto bg = rgb(defaultBackground);
        // Keep the default-color flags in both screen buffers and scrollback.
        // The screen-level setter can overwrite them with the current pen colors.
        vterm_state_set_default_colors(state, &fg, &bg);
    }

    int historyRows() const
    {
        return alternate ? 0 : static_cast<int>(scrollback.size());
    }

    void transmit(const char* bytes, size_t size) const
    {
        if (output && size)
            output(std::string(bytes, size));
    }

    static void terminalOutput(const char* bytes, size_t size, void* user) noexcept
    {
        try
        {
            static_cast<Impl*>(user)->transmit(bytes, size);
        }
        catch (...)
        {
            // Exceptions from a C++ consumer cannot unwind through libvterm.
        }
    }

    static int termProperty(VTermProp prop, VTermValue* value, void* user)
    {
        auto& self = *static_cast<Impl*>(user);
        switch (prop)
        {
        case VTERM_PROP_ALTSCREEN:
            self.alternate = value->boolean != 0;
            break;
        case VTERM_PROP_CURSORVISIBLE:
            self.cursorVisible = value->boolean != 0;
            break;
        case VTERM_PROP_MOUSE:
            self.mouseEnabled = value->number != VTERM_PROP_MOUSE_NONE;
            break;
        case VTERM_PROP_REVERSE:
            self.reverse = value->boolean != 0;
            break;
        default:
            break;
        }
        return 1;
    }

    static int pushLine(int cols, const VTermScreenCell* cells, bool continuation, void* user) noexcept
    {
        auto& self = *static_cast<Impl*>(user);
        while (cols > 0 && plainBlank(cells[cols - 1], self.reverse))
            --cols;

        try
        {
            HistoryRow line{std::vector<VTermScreenCell>(cells, cells + cols), continuation};
            for (auto& cell : line.cells)
                cell.attrs.reverse ^= self.reverse;

            self.scrollback.push_back(std::move(line));
            if (self.scrollback.size() > historyLimit)
            {
                self.scrollback.pop_front();
                ++self.discarded;
            }
            return 1;
        }
        catch (...)
        {
            return 0;
        }
    }

    static int popLine(int cols, VTermScreenCell* cells, bool* continuation, void* user)
    {
        auto& self = *static_cast<Impl*>(user);
        if (self.scrollback.empty())
            return 0;

        const auto& line = self.scrollback.back();
        const auto copied = (std::min)(static_cast<size_t>(cols), line.cells.size());
        std::copy_n(line.cells.begin(), copied, cells);
        for (size_t col = 0; col < copied; ++col)
            cells[col].attrs.reverse ^= self.reverse;
        std::fill(cells + copied, cells + cols, blankCell(self.reverse));
        *continuation = line.continuation;
        self.scrollback.pop_back();
        return 1;
    }

    static int clearHistory(void* user)
    {
        auto& self = *static_cast<Impl*>(user);
        if (!self.alternate)
        {
            self.discarded += static_cast<long long>(self.scrollback.size());
            self.scrollback.clear();
        }
        return 1;
    }

    static int osc(int command, VTermStringFragment fragment, void* user)
    {
        if (command != 133 && command != 633)
            return 0;

        auto& self = *static_cast<Impl*>(user);
        if (fragment.initial)
        {
            self.promptCode = 0;
            self.promptHasSeparator = false;
        }

        size_t offset = 0;
        if (!self.promptCode && fragment.len)
        {
            const char code = fragment.str[offset++];
            self.promptCode = code >= 'A' && code <= 'D' ? code : '?';
        }
        if (self.promptCode != '?' && !self.promptHasSeparator && offset < fragment.len)
        {
            if (fragment.str[offset] == ';')
                self.promptHasSeparator = true;
            else
                self.promptCode = '?';
        }
        if (fragment.final && self.promptCode && self.promptCode != '?')
        {
            self.promptMarker = ((self.promptMarker >> 1) + 1) * 2 + (self.promptCode == 'B');
        }
        return 1;
    }

    Output output;
    std::unique_ptr<VTerm, decltype(&vterm_free)> vt;
    VTermScreen* screen = nullptr;
    VTermState* state = nullptr;
    std::deque<HistoryRow> scrollback;
    long long discarded = 0;
    unsigned long long promptMarker = 0;
    char promptCode = '\0';
    bool promptHasSeparator = false;
    COLORREF defaultForeground = 0;
    COLORREF defaultBackground = 0;
    bool alternate = false;
    bool cursorVisible = true;
    bool mouseEnabled = false;
    bool reverse = false;
};

TerminalScreen::TerminalScreen(int cols, int rows, const TerminalAppearance& appearance, Output output)
    : _impl(std::make_unique<Impl>(cols, rows, appearance, std::move(output)))
{
}

TerminalScreen::~TerminalScreen() = default;

void TerminalScreen::resize(int cols, int rows)
{
    vterm_set_size(_impl->vt.get(), rowCount(rows), columnCount(cols));
}

void TerminalScreen::theme(const TerminalAppearance& appearance)
{
    _impl->setTheme(appearance);
}

void TerminalScreen::write(std::string_view bytes)
{
    if (!bytes.empty())
    {
        vterm_input_write(_impl->vt.get(), bytes.data(), bytes.size());
        vterm_screen_flush_damage(_impl->screen);
    }
}

int TerminalScreen::cols() const
{
    int cols = 0;
    vterm_get_size(_impl->vt.get(), nullptr, &cols);
    return cols;
}

int TerminalScreen::rows() const
{
    int rows = 0;
    vterm_get_size(_impl->vt.get(), &rows, nullptr);
    return rows;
}

int TerminalScreen::history() const
{
    return _impl->historyRows();
}

long long TerminalScreen::discarded() const
{
    return _impl->discarded;
}

bool TerminalScreen::alternate() const
{
    return _impl->alternate;
}

bool TerminalScreen::mouseEnabled() const
{
    return _impl->mouseEnabled;
}

bool TerminalScreen::cursorVisible() const
{
    return _impl->cursorVisible;
}

bool TerminalScreen::concealed() const
{
    VTermValue value{};
    return vterm_state_get_penattr(_impl->state, VTERM_ATTR_CONCEAL, &value) && value.boolean;
}

unsigned long long TerminalScreen::promptMarker() const
{
    return _impl->promptMarker;
}

POINT TerminalScreen::cursor() const
{
    VTermPos position{};
    vterm_state_get_cursorpos(_impl->state, &position);
    return {position.col, position.row};
}

bool TerminalScreen::wrapped(int row) const
{
    if (row <= 0)
        return false;
    const int retained = history();
    if (row < retained)
        return _impl->scrollback[row].continuation;
    const int liveRow = row - retained;
    return liveRow < rows() && vterm_state_get_lineinfo(_impl->state, liveRow)->continuation;
}

VTermScreenCell TerminalScreen::cell(int row, int col) const
{
    const int width = cols();
    auto result = blankCell(_impl->reverse);
    if (row < 0 || col < 0 || col >= width)
        return result;

    const int retained = history();
    if (row < retained)
    {
        const auto& line = _impl->scrollback[row].cells;
        if (static_cast<size_t>(col) < line.size())
        {
            result = line[col];
            result.attrs.reverse ^= _impl->reverse;
        }
    }
    else
    {
        vterm_screen_get_cell(_impl->screen, {row - retained, col}, &result);
    }

    if (result.chars[0] == wideContinuation)
    {
        std::fill_n(result.chars, VTERM_MAX_CHARS_PER_CELL, 0);
        result.width = 0;
    }
    else if (result.width == 2 && col + 1 == width)
    {
        result.width = 1;
    }
    return result;
}

COLORREF TerminalScreen::color(VTermColor value) const
{
    if (VTERM_COLOR_IS_DEFAULT_FG(&value))
        return _impl->defaultForeground;
    if (VTERM_COLOR_IS_DEFAULT_BG(&value))
        return _impl->defaultBackground;

    vterm_screen_convert_color_to_rgb(_impl->screen, &value);
    return RGB(value.rgb.red, value.rgb.green, value.rgb.blue);
}

std::wstring TerminalScreen::text(int row, std::vector<int>* columns) const
{
    if (columns)
        columns->clear();

    std::wstring result;
    auto append = [&](wchar_t unit, int column)
    {
        result.push_back(unit);
        if (columns)
            columns->push_back(column);
    };

    const int width = cols();
    int end = 0;
    for (int col = 0; col < width && row >= 0 && row < history() + rows(); ++col)
    {
        const auto value = cell(row, col);
        if (!value.width || !value.chars[0])
            continue;

        for (int gap = end; gap < col; ++gap)
            append(L' ', gap);

        for (uint32_t codepoint : value.chars)
        {
            if (!codepoint)
                break;
            codepoint = unicodeScalar(codepoint);
            if (codepoint <= 0xFFFF)
            {
                append(static_cast<wchar_t>(codepoint), col);
            }
            else
            {
                codepoint -= 0x10000;
                append(static_cast<wchar_t>(0xD800 + (codepoint >> 10)), col);
                append(static_cast<wchar_t>(0xDC00 + (codepoint & 0x3FF)), col);
            }
        }
        end = col + value.width;
    }
    if (columns)
        columns->push_back(end);
    return result;
}

void TerminalScreen::key(VTermKey key, VTermModifier mods)
{
    // Use the legacy VT pair understood by ConPTY and JediTerm: DEL for
    // Backspace and BS for Ctrl+Backspace. The shell owns the edit.
    if (key == VTERM_KEY_BACKSPACE && mods == VTERM_MOD_CTRL)
    {
        _impl->transmit("\b", 1);
        return;
    }
    vterm_keyboard_key(_impl->vt.get(), key, mods);
}

void TerminalScreen::character(unsigned codepoint, VTermModifier mods)
{
    vterm_keyboard_unichar(_impl->vt.get(), unicodeScalar(codepoint), mods);
}

void TerminalScreen::paste(std::string_view utf8)
{
    if (utf8.empty())
        return;

    vterm_keyboard_start_paste(_impl->vt.get());
    std::array<char, pasteChunk> buffer{};
    size_t used = 0;
    bool afterCr = false;
    for (const char byte : utf8)
    {
        // Match terminal paste behavior for both Windows and Unix line breaks.
        if (byte != '\n' || !afterCr)
            buffer[used++] = byte == '\n' ? '\r' : byte;
        afterCr = byte == '\r';
        if (used == buffer.size())
        {
            Impl::terminalOutput(buffer.data(), used, _impl.get());
            used = 0;
        }
    }
    Impl::terminalOutput(buffer.data(), used, _impl.get());
    vterm_keyboard_end_paste(_impl->vt.get());
}

void TerminalScreen::mouse(int row, int col, VTermModifier mods)
{
    vterm_mouse_move(_impl->vt.get(), std::clamp(row, 0, rows() - 1),
        std::clamp(col, 0, cols() - 1), mods);
}

void TerminalScreen::button(int button, bool down, VTermModifier mods)
{
    vterm_mouse_button(_impl->vt.get(), button, down, mods);
}

void TerminalScreen::focus(bool active)
{
    if (active)
        vterm_state_focus_in(_impl->state);
    else
        vterm_state_focus_out(_impl->state);
}
}
