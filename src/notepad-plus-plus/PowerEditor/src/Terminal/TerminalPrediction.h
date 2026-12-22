// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "TerminalScreen.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <iterator>
#include <utility>

namespace terminal
{
// Only the live cursor row is predicted. The terminal screen remains the
// source of truth for input, copying, and scrollback.
class TerminalPrediction
{
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Duration = Clock::duration;

    struct Cell
    {
        VTermScreenCell value{};
        bool predicted = false;
    };

    struct Line
    {
        std::vector<Cell> cells;
        int cursor = 0;
        int end = 0;
    };

    struct Edit
    {
        int start = 0;
        int removed = 0;
        char inserted = 0;
        int cursor = 0;
        Time sent;
    };

    enum class Key
    {
        unknown, backspace, erase, left, right, home, end, wordLeft, wordRight, wordBackspace
    };

    static constexpr auto maximumDelay = std::chrono::milliseconds(1500);
    std::chrono::milliseconds _threshold{100};
    std::array<Duration, 30> _latencies{};
    size_t _samples = 0;
    size_t _nextSample = 0;
    Time _lastKey{};
    int _row = -1;
    long long _absoluteRow = -1;
    int _firstColumn = 0;
    bool _echoConfirmed = false;
    bool _slow = false;
    bool _outOfSync = false;
    bool _bracketedPaste = false;
    Line _confirmed;
    Line _preview;
    std::deque<Edit> _edits;

    static bool printable(char byte)
    {
        return byte >= ' ' && byte <= '~';
    }

    static Key keyFor(std::string_view bytes)
    {
        struct Binding { std::string_view bytes; Key key; };
        static constexpr Binding bindings[] = {
            // BS is shared by Ctrl+Backspace and Ctrl+H. Wait for the actual edit.
            { "\x7f", Key::backspace },
            { "\x1b[3~", Key::erase },
            { "\x1b[D", Key::left }, { "\x1bOD", Key::left },
            { "\x1b[C", Key::right }, { "\x1bOC", Key::right },
            { "\x01", Key::home }, { "\x1b[H", Key::home }, { "\x1bOH", Key::home },
            { "\x05", Key::end }, { "\x1b[F", Key::end }, { "\x1bOF", Key::end },
            { "\x1b" "b", Key::wordLeft }, { "\x1b[1;3D", Key::wordLeft }, { "\x1b[1;5D", Key::wordLeft },
            { "\x1b" "f", Key::wordRight }, { "\x1b[1;3C", Key::wordRight }, { "\x1b[1;5C", Key::wordRight },
            { "\x1b\x7f", Key::wordBackspace }, { "\x1b\b", Key::wordBackspace }
        };
        for (const auto& binding : bindings)
            if (binding.bytes == bytes) return binding.key;
        return Key::unknown;
    }

    static bool blank(const VTermScreenCell& cell)
    {
        return cell.width == 1 && !cell.chars[1] && (!cell.chars[0] || cell.chars[0] == ' ');
    }

    static bool sameContent(const Cell& left, const Cell& right)
    {
        const auto& a = left.value;
        const auto& b = right.value;
        return a.width == b.width && a.attrs.conceal == b.attrs.conceal &&
            ((blank(a) && blank(b)) ||
            std::equal(std::begin(a.chars), std::end(a.chars), std::begin(b.chars)));
    }

    static bool editable(const Line& line, int first)
    {
        for (int column = first; column <= line.end; ++column)
        {
            const auto& cell = line.cells[column].value;
            if (cell.width != 1 || cell.attrs.conceal || cell.chars[1] || cell.chars[0] > '~')
                return false;
        }
        return true;
    }

    static bool canTrack(const TerminalScreen& screen, POINT pos)
    {
        if (screen.alternate() || screen.concealed() || !screen.cursorVisible() ||
            pos.x < 0 || pos.x >= screen.cols() || pos.y < 0 || pos.y >= screen.rows())
            return false;
        const int row = screen.history() + pos.y;
        return !screen.wrapped(row) && (pos.y + 1 == screen.rows() || !screen.wrapped(row + 1));
    }

    static Line readLine(const TerminalScreen& screen, POINT pos)
    {
        Line line;
        line.cursor = line.end = pos.x;
        const int row = screen.history() + pos.y;
        const int width = screen.cols();
        line.cells.reserve(width);
        for (int column = 0; column < width; ++column)
        {
            line.cells.push_back({screen.cell(row, column)});
            if (!blank(line.cells.back().value)) line.end = column + 1;
        }
        line.end = (std::max)(line.end, line.cursor);
        return line;
    }

    static Cell emptyCell()
    {
        Cell cell;
        cell.value.width = 1;
        cell.value.fg.type = VTERM_COLOR_DEFAULT_FG;
        cell.value.bg.type = VTERM_COLOR_DEFAULT_BG;
        return cell;
    }

    static bool changesText(const Edit& edit) { return edit.removed || edit.inserted; }

    static void replay(Line& line, const Edit& edit)
    {
        if (edit.inserted)
        {
            const auto background = line.cells[edit.start].value.bg;
            std::move_backward(line.cells.begin() + edit.start, line.cells.begin() + line.end,
                line.cells.begin() + line.end + 1);
            auto cell = emptyCell();
            cell.value.chars[0] = static_cast<unsigned char>(edit.inserted);
            cell.value.bg = background;
            cell.predicted = true;
            line.cells[edit.start] = cell;
            ++line.end;
        }
        else if (edit.removed)
        {
            std::move(line.cells.begin() + edit.start + edit.removed, line.cells.begin() + line.end,
                line.cells.begin() + edit.start);
            std::fill(line.cells.begin() + line.end - edit.removed, line.cells.begin() + line.end, emptyCell());
            line.end -= edit.removed;
        }
        line.cursor = edit.cursor;
    }

    bool tracksSameRow(const TerminalScreen& screen, POINT pos) const
    {
        return _row == pos.y && _absoluteRow == screen.discarded() + screen.history() + pos.y &&
            _confirmed.cells.size() == static_cast<size_t>(screen.cols());
    }

    static bool wordCharacter(unsigned ch)
    {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
    }

    // Use Readline's ASCII word boundaries. A different shell's actual
    // cursor or text wins as soon as the echo is received.
    int wordBoundary(int cursor, bool right) const
    {
        if (right)
        {
            while (cursor < _preview.end && !wordCharacter(_preview.cells[cursor].value.chars[0])) ++cursor;
            while (cursor < _preview.end && wordCharacter(_preview.cells[cursor].value.chars[0])) ++cursor;
        }
        else
        {
            while (cursor > _firstColumn && !wordCharacter(_preview.cells[cursor - 1].value.chars[0])) --cursor;
            while (cursor > _firstColumn && wordCharacter(_preview.cells[cursor - 1].value.chars[0])) --cursor;
        }
        return cursor;
    }

    void updateSlow(bool rapid)
    {
        if (_samples < 2) return;
        auto ordered = _latencies;
        std::sort(ordered.begin(), ordered.begin() + _samples);
        auto median = ordered[_samples / 2];
        if (_samples % 2 == 0)
            median = ordered[_samples / 2 - 1] + (median - ordered[_samples / 2 - 1]) / 2;
        if (median >= _threshold)
            _slow = true;
        else if (!rapid && median < _threshold / 2.0)
            _slow = false;
    }

    bool rapidInput(Time now) const
    {
        const auto cap = std::chrono::duration_cast<Duration>(maximumDelay);
        const auto limit = _samples < 2 ? cap :
            (std::min)(cap, *std::max_element(_latencies.begin(), _latencies.begin() + _samples));
        return _lastKey != Time{} && now - _lastKey < limit;
    }

    void sample(Duration elapsed)
    {
        _latencies[_nextSample] = elapsed;
        _nextSample = (_nextSample + 1) % _latencies.size();
        if (_samples < _latencies.size()) ++_samples;
    }

    bool append(Edit edit)
    {
        if (_edits.size() >= _preview.cells.size()) return false;
        replay(_preview, edit);
        _edits.push_back(edit);
        return true;
    }

    bool insert(char byte, Time now)
    {
        if (_preview.end + 1 >= static_cast<int>(_preview.cells.size())) return false;
        const int cursor = _preview.cursor;
        return append({cursor, 0, byte, cursor + 1, now});
    }

    bool moveOrErase(Key key, Time now)
    {
        const int cursor = _preview.cursor;
        Edit edit{cursor, 0, 0, cursor, now};
        switch (key)
        {
            case Key::backspace:
            case Key::wordBackspace:
                edit.start = edit.cursor = key == Key::backspace ?
                    (std::max)(_firstColumn, cursor - 1) : wordBoundary(cursor, false);
                edit.removed = cursor - edit.start;
                break;
            case Key::erase:
                edit.removed = cursor < _preview.end ? 1 : 0;
                break;
            case Key::left: edit.cursor = (std::max)(_firstColumn, cursor - 1); break;
            case Key::right: edit.cursor = (std::min)(_preview.end, cursor + 1); break;
            case Key::home: edit.cursor = _firstColumn; break;
            case Key::end: edit.cursor = _preview.end; break;
            case Key::wordLeft: edit.cursor = wordBoundary(cursor, false); break;
            case Key::wordRight: edit.cursor = wordBoundary(cursor, true); break;
            default: return false;
        }
        return (edit.cursor == cursor && !changesText(edit)) || append(edit);
    }

    void resetPreview(Line actual, int logicalEnd)
    {
        actual.end = logicalEnd;
        _confirmed = std::move(actual);
        _preview = _confirmed;
        for (const auto& outstanding : _edits) replay(_preview, outstanding);
    }

    void reconcile(Line actual)
    {
        // Compare the confirmed row once, then update the mismatch count only
        // where each edit changes cells. Appending a character touches one cell.
        const auto differs = [&actual](const Line& line, int column)
        {
            return !sameContent(line.cells[column], actual.cells[column]);
        };
        int differences = 0;
        for (int column = 0; column < static_cast<int>(actual.cells.size()); ++column)
            differences += differs(_confirmed, column);
        if (!differences && _confirmed.cursor == actual.cursor)
        {
            // A redraw can change colors without confirming any input.
            resetPreview(std::move(actual), _confirmed.end);
            return;
        }
        if (_edits.empty())
        {
            stop();
            return;
        }

        Line candidate = _confirmed;
        size_t matched = 0;
        for (const auto& edit : _edits)
        {
            const int end = candidate.end + (edit.inserted ? 1 : 0);
            const int first = changesText(edit) ? edit.start : end;
            for (int column = first; column < end; ++column)
                differences -= differs(candidate, column);
            replay(candidate, edit);
            for (int column = first; column < end; ++column)
                differences += differs(candidate, column);
            ++matched;
            if (!differences && candidate.cursor == actual.cursor)
            {
                const auto now = Clock::now();
                for (size_t i = 0; i < matched; ++i)
                {
                    const auto& confirmed = _edits.front();
                    sample(now - confirmed.sent);
                    _echoConfirmed = _echoConfirmed || confirmed.inserted != 0;
                    _edits.pop_front();
                }
                resetPreview(std::move(actual), candidate.end);
                return;
            }
        }

        stop();
        _outOfSync = true;
    }

public:
    void configure(int thresholdMs)
    {
        _threshold = std::chrono::milliseconds(thresholdMs);
        _slow = false;
        updateSlow(false);
    }

    void stop()
    {
        _row = -1;
        _echoConfirmed = _outOfSync = false;
        _confirmed.cells.clear();
        _preview.cells.clear();
        _edits.clear();
    }

    bool pending() const { return !_edits.empty(); }
    bool visible() const { return _echoConfirmed && _slow && pending(); }
    int cursorColumn() const { return _preview.cursor; }

    void input(const TerminalScreen& screen, std::string_view bytes)
    {
        if (bytes.empty()) return;
        if (bytes == "\x1b[200~" || bytes == "\x1b[201~")
        {
            stop();
            _bracketedPaste = bytes == "\x1b[200~";
            return;
        }
        if (_bracketedPaste) return;

        const auto cursor = screen.cursor();
        const auto key = keyFor(bytes);
        const bool startsWithText = printable(bytes.front());
        if ((!startsWithText && key == Key::unknown) || !canTrack(screen, cursor))
        {
            stop();
            return;
        }

        const auto now = Clock::now();
        const bool rapid = rapidInput(now);
        _lastKey = now;
        if (_outOfSync && rapid) return;
        _outOfSync = false;
        updateSlow(rapid);
        if (_row >= 0 && !tracksSameRow(screen, cursor)) stop();
        if (_row < 0)
        {
            if (!startsWithText) return;
            auto line = readLine(screen, cursor);
            if (line.end + 1 >= screen.cols() || !editable(line, cursor.x)) return;
            _row = cursor.y;
            _absoluteRow = screen.discarded() + screen.history() + cursor.y;
            _firstColumn = cursor.x;
            _confirmed = std::move(line);
            _preview = _confirmed;
        }

        if (startsWithText)
        {
            for (char byte : bytes)
            {
                if (printable(byte) && insert(byte, now)) continue;
                stop();
                break;
            }
        }
        else if (!moveOrErase(key, now))
            stop();
    }

    void output(const TerminalScreen& screen)
    {
        if (_row < 0) return;
        const auto cursor = screen.cursor();
        if (!canTrack(screen, cursor) || !tracksSameRow(screen, cursor))
        {
            stop();
            return;
        }

        auto actual = readLine(screen, cursor);
        if (actual.end >= screen.cols() || !editable(actual, _firstColumn))
        {
            stop();
            return;
        }
        reconcile(std::move(actual));
    }

    void apply(int column, VTermScreenCell& cell) const
    {
        if (column < _firstColumn || column >= (std::max)(_confirmed.end, _preview.end)) return;
        const auto& preview = _preview.cells[column];
        cell = preview.value;
        if (preview.predicted)
            vterm_color_indexed(&cell.fg, 8);
    }
};
}
