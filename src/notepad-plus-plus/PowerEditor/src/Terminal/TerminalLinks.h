// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <algorithm>
#include <cwctype>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TerminalScreen.h"
#include "TerminalView.h"
#include <shellapi.h>

namespace terminal
{
class TerminalLinks
{
public:
    TerminalLinks(TerminalScreen& screen, const ViewEvents& events) : _screen(screen), _events(events)
    {
        wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetComputerNameW(name, &size))
            _computer.assign(name, size);
    }

    bool hover(int row, int col)
    {
        clear();
        if (row < 0 || row >= _screen.history() + _screen.rows() || col < 0 || col >= _screen.cols())
            return false;
        col = leadingColumn(row, col);
        const auto cell = _screen.cell(row, col);
        if (!cell.chars[0] || cell.attrs.conceal)
            return false;

        if (cell.uri)
        {
            _target = target(_screen.hyperlink(row, col), true);
            if (_target)
                explicitSpans(row, col, cell.uri);
        }
        else
            plainLink(row, col);
        return hovered(row, col);
    }

    bool hovered(int row, int col) const
    {
        const auto it = std::lower_bound(_spans.begin(), _spans.end(), row,
            [](const Span& span, int wanted) { return span.row < wanted; });
        return it != _spans.end() && it->row == row && col >= it->first && col < it->last;
    }

    bool activate(int row, int col)
    {
        // The click releases mouse capture before it reaches this method,
        // which clears hover state. Resolve again from the clicked cells.
        if (!hover(row, col) || !_target)
            return false;
        const auto link = std::move(*_target);
        clear();

        // Either launch can take focus or synchronously close the terminal.
        // Keep all values needed by it independent of this object's lifetime.
        if (link.web)
            return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", link.value.c_str(),
                nullptr, nullptr, SW_SHOWNORMAL)) > 32;

        const auto open = _events.openFile;
        if (!open || _events.remote)
            return false;
        const auto path = localFile(link.value);
        if (path.empty())
            return false;
        open(path, link.line, link.column);
        return true;
    }

    void clear()
    {
        _target.reset();
        _spans.clear();
    }

private:
    struct Target
    {
        std::wstring value;
        bool web = false;
        int line = 1;
        int column = 1;
    };
    struct Span
    {
        int row, first, last;
    };
    struct TextRow
    {
        int row;
        size_t offset;
        std::vector<int> columns;
    };

    // The launch argument or Windows path must fit in at most 32,767 UTF-16
    // units including its terminator.
    static constexpr size_t maxUnits = 32766;

    static bool asciiLetter(wchar_t ch)
    {
        return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
    }

    static bool digit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }
    static bool separator(wchar_t ch) { return ch == L'\\' || ch == L'/'; }

    static bool equal(std::wstring_view left, std::wstring_view right)
    {
        return left.size() == right.size() && (left.empty() ||
            CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL);
    }

    static bool starts(std::wstring_view text, std::wstring_view prefix)
    {
        return text.size() >= prefix.size() && equal(text.substr(0, prefix.size()), prefix);
    }

    static bool drivePath(std::wstring_view path)
    {
        return path.size() >= 3 && asciiLetter(path[0]) && path[1] == L':' && separator(path[2]);
    }

    static bool decimal(std::wstring_view text, size_t& pos, int& value)
    {
        const size_t first = pos;
        value = 0;
        while (pos < text.size() && digit(text[pos]))
        {
            const int n = text[pos++] - L'0';
            if (value > ((std::numeric_limits<int>::max)() - n) / 10)
                return false;
            value = value * 10 + n;
        }
        return pos != first && value > 0;
    }

    static size_t location(std::wstring_view text, size_t pos, int& line, int& column)
    {
        if (pos >= text.size() || (text[pos] != L':' && text[pos] != L'('))
            return pos;
        const size_t start = pos;
        const bool parens = text[pos++] == L'(';
        int parsedLine, parsedColumn = 1;
        if (!decimal(text, pos, parsedLine))
            return start;
        if (pos < text.size() && text[pos] == (parens ? L',' : L':'))
        {
            ++pos;
            if (parens)
                while (pos < text.size() && text[pos] == L' ') ++pos;
            if (!decimal(text, pos, parsedColumn))
                return start;
        }
        if (parens && (pos == text.size() || text[pos++] != L')'))
            return start;
        line = parsedLine;
        column = parsedColumn;
        return pos;
    }

    static void removeLocation(std::wstring_view& path, int& line, int& column)
    {
        if (path.empty())
            return;
        if (path.back() == L')')
        {
            const auto pos = path.rfind(L'(');
            if (pos != path.npos && location(path, pos, line, column) == path.size())
                path = path.substr(0, pos);
            return;
        }
        const auto last = path.rfind(L':');
        if (last == path.npos || last <= 1)
            return;
        const auto previous = path.rfind(L':', last - 1);
        if (previous != path.npos && previous > 1 && location(path, previous, line, column) == path.size())
            path = path.substr(0, previous);
        else if (location(path, last, line, column) == path.size())
            path = path.substr(0, last);
    }

    static bool webUrl(std::wstring_view url)
    {
        const size_t scheme = starts(url, L"https://") ? 8 : starts(url, L"http://") ? 7 : 0;
        if (!scheme || std::any_of(url.begin(), url.end(), [](wchar_t ch)
            { return !ch || iswspace(ch) || iswcntrl(ch) || ch == L'\\' || ch == L'"' || ch == L'<' || ch == L'>'; }))
            return false;
        const auto end = url.find_first_of(L"/?#", scheme);
        auto host = url.substr(scheme, end == url.npos ? url.npos : end - scheme);
        const auto user = host.find(L'@');
        if (user != host.npos)
            host.remove_prefix(user + 1);
        if (host.empty() || host.find_first_of(L"@%") != host.npos)
            return false;
        size_t port = host.npos;
        if (host.front() == L'[')
        {
            const auto close = host.find(L']');
            if (close == host.npos || close == 1 ||
                host.substr(1, close - 1).find_first_not_of(L"0123456789abcdefABCDEF:.") != host.npos)
                return false;
            if (close + 1 < host.size())
            {
                if (host[close + 1] != L':')
                    return false;
                port = close + 1;
            }
        }
        else
        {
            port = host.find(L':');
            const auto name = host.substr(0, port);
            if (name.empty() || name.find_first_not_of(L'.') == name.npos ||
                name.find_first_of(L"[]'") != name.npos)
                return false;
        }
        if (port == host.npos)
            return true;
        size_t pos = port + 1;
        int value;
        return decimal(host, pos, value) && pos == host.size() && value <= 65535;
    }

    static bool ordinaryPath(std::wstring_view path)
    {
        if (path.empty() || path.size() > maxUnits || separator(path.front()) || separator(path.back()))
            return false;
        const size_t start = drivePath(path) ? 3 : 0;
        for (size_t i = start; i < path.size(); ++i)
        {
            const wchar_t ch = path[i];
            if (ch < L' ' || std::wstring_view(L"<>:\"|?*").find(ch) != path.npos)
                return false;
        }
        size_t pos = start;
        while (pos < path.size())
        {
            const auto end = path.find_first_of(L"\\/", pos);
            const auto part = path.substr(pos, end == path.npos ? path.npos : end - pos);
            if (!part.empty() && part != L"." && part != L"..")
            {
                if (part.front() == L' ' || part.back() == L' ' || part.back() == L'.')
                    return false;
                auto name = part.substr(0, part.find(L'.'));
                while (!name.empty() && name.back() == L' ') name.remove_suffix(1);
                if (equal(name, L"CON") || equal(name, L"CONIN$") || equal(name, L"CONOUT$") ||
                    equal(name, L"PRN") || equal(name, L"AUX") || equal(name, L"NUL") ||
                    (name.size() == 4 && (starts(name, L"COM") || starts(name, L"LPT")) &&
                        std::wstring_view(L"123456789\u00B9\u00B2\u00B3").find(name[3]) != path.npos))
                    return false;
            }
            if (end == path.npos)
                break;
            pos = end + 1;
        }
        return true;
    }

    std::wstring fromFileUrl(std::wstring_view url) const
    {
        const auto slash = url.find(L'/', 7);
        if (slash == url.npos || url.find_first_of(L"?#\\") != url.npos ||
            url.find(L"%00") != url.npos)
            return {};
        const auto host = url.substr(7, slash - 7);
        if (!host.empty() && !equal(host, L"localhost") && !equal(host, _computer))
            return {};
        const auto encoded = url.substr(slash + 1);
        const int units = static_cast<int>(encoded.size());
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            encoded.data(), units, nullptr, 0, nullptr, nullptr);
        if (!size)
            return {};
        std::string bytes(size, '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            encoded.data(), units, bytes.data(), size, nullptr, nullptr))
            return {};
        const auto hex = [](unsigned char ch)
        {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            return -1;
        };
        size_t length = 0;
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            char ch = bytes[i];
            if (ch == '%')
            {
                if (i + 2 >= bytes.size())
                    return {};
                const int high = hex(bytes[++i]);
                const int low = hex(bytes[++i]);
                if (high < 0 || low < 0)
                    return {};
                ch = static_cast<char>(high * 16 + low);
            }
            if (!ch)
                return {};
            bytes[length++] = ch;
        }
        const int decoded = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            bytes.data(), static_cast<int>(length), nullptr, 0);
        if (!decoded)
            return {};
        std::wstring path(decoded, L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            bytes.data(), static_cast<int>(length), path.data(), decoded))
            return {};
        return drivePath(path) ? path : std::wstring{};
    }

    std::wstring_view directory() const
    {
        const auto& reported = _screen.directory();
        return reported.empty() ? std::wstring_view(_events.directory) : std::wstring_view(reported);
    }

    std::optional<Target> target(std::wstring_view text, bool explicitLink,
        int line = 1, int column = 1) const
    {
        if (text.empty() || text.size() > maxUnits)
            return {};
        if (webUrl(text))
            return Target{std::wstring(text), true};
        if (_events.remote || !_events.openFile)
            return {};

        const auto original = text;
        if (line == 1 && column == 1)
            removeLocation(text, line, column);
        std::wstring decoded;
        const bool fileUri = starts(text, L"file://");
        if (fileUri)
        {
            decoded = fromFileUrl(text);
            text = decoded;
        }
        if (!ordinaryPath(text))
            return {};
        const bool absolute = drivePath(text);
        if (!absolute && !drivePath(directory()))
            return {};
        if (!absolute && !explicitLink && original.size() == text.size() &&
            text.find_first_of(L"\\/") == text.npos)
        {
            const auto dot = text.rfind(L'.');
            if (dot == text.npos || dot == 0 || dot + 1 == text.size())
                return {};
        }
        return Target{std::wstring(text), false, line, column};
    }

    std::wstring localFile(std::wstring_view path) const
    {
        std::wstring full;
        if (!drivePath(path))
        {
            auto base = directory();
            // "C:\" is also a valid initial directory.
            while (base.size() > 3 && separator(base.back())) base.remove_suffix(1);
            if (!drivePath(base) || (base.size() != 3 && !ordinaryPath(base)))
                return {};
            full.assign(base);
            if (!separator(full.back())) full += L'\\';
        }
        full += path;
        if (full.size() > maxUnits)
            return {};
        std::replace(full.begin(), full.end(), L'/', L'\\');
        const DWORD required = GetFullPathNameW(full.c_str(), 0, nullptr, nullptr);
        if (!required || required > maxUnits + 1)
            return {};
        std::wstring normalized(required, L'\0');
        const DWORD size = GetFullPathNameW(full.c_str(), required, normalized.data(), nullptr);
        if (!size || size >= required)
            return {};
        normalized.resize(size);
        if (!drivePath(normalized) || !ordinaryPath(normalized))
            return {};
        const wchar_t root[]{normalized[0], L':', L'\\', L'\0'};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_REMOTE || type == DRIVE_UNKNOWN || type == DRIVE_NO_ROOT_DIR)
            return {};
        const DWORD attributes = GetFileAttributesW(normalized.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY) ?
            normalized : std::wstring{};
    }

    int leadingColumn(int row, int col) const
    {
        return col > 0 && _screen.cell(row, col).width == 0 ? col - 1 : col;
    }

    bool sameLink(int row, int column, unsigned id) const
    {
        const auto cell = _screen.cell(row, leadingColumn(row, column));
        return cell.uri == id && cell.chars[0] && !cell.attrs.conceal;
    }

    int rowEnd(int row) const
    {
        std::vector<int> columns;
        _screen.text(row, &columns);
        return columns.back();
    }

    Span explicitSpan(int row, int col, unsigned id) const
    {
        int first = col;
        int last = col + 1;
        while (first > 0 && sameLink(row, first - 1, id)) --first;
        while (last < _screen.cols() && sameLink(row, last, id)) ++last;
        return {row, first, last};
    }

    void explicitSpans(int row, int col, unsigned id)
    {
        const auto center = explicitSpan(row, col, id);
        auto span = center;
        while (span.first == 0 && span.row > 0 && _screen.wrapped(span.row))
        {
            const int previous = span.row - 1;
            const int end = rowEnd(previous);
            if (!end || !sameLink(previous, end - 1, id))
                break;
            span = explicitSpan(previous, end - 1, id);
            _spans.push_back(span);
        }
        std::reverse(_spans.begin(), _spans.end());
        _spans.push_back(center);
        span = center;
        while (span.row + 1 < _screen.history() + _screen.rows() && _screen.wrapped(span.row + 1) &&
            span.last == rowEnd(span.row) && sameLink(span.row + 1, 0, id))
        {
            span = explicitSpan(span.row + 1, 0, id);
            _spans.push_back(span);
        }
    }

    static bool space(wchar_t ch) { return iswspace(ch) != 0; }

    static bool delimiter(wchar_t ch)
    {
        return space(ch) || std::wstring_view(L"<>\"'\x60|").find(ch) != std::wstring_view::npos;
    }

    static bool boundary(wchar_t ch)
    {
        return delimiter(ch) || std::wstring_view(L"([{=,;").find(ch) != std::wstring_view::npos;
    }

    static size_t trimToken(std::wstring_view token)
    {
        int parens = 0, brackets = 0, braces = 0;
        for (const auto ch : token)
        {
            if (ch == L'(') ++parens;
            else if (ch == L')') --parens;
            else if (ch == L'[') ++brackets;
            else if (ch == L']') --brackets;
            else if (ch == L'{') ++braces;
            else if (ch == L'}') --braces;
        }
        size_t end = token.size();
        while (end)
        {
            const auto ch = token[end - 1];
            if (ch == L')' && parens < 0) ++parens;
            else if (ch == L']' && brackets < 0) ++brackets;
            else if (ch == L'}' && braces < 0) ++braces;
            else if (std::wstring_view(L".,;!:").find(ch) == token.npos) break;
            --end;
        }
        return end;
    }

    std::optional<Target> findPlain(std::wstring_view text, size_t hit, size_t& first, size_t& last) const
    {
        for (size_t pos = 0; pos <= hit; ++pos)
        {
            if (pos && !boundary(text[pos - 1]))
                continue;
            const auto ch = text[pos];
            if (ch == L'"' || ch == L'\'')
            {
                const auto end = text.find(ch, pos + 1);
                if (end == text.npos)
                    continue;
                int line = 1, column = 1;
                const auto suffix = location(text, end + 1, line, column);
                if (hit > pos && (hit < end || (hit > end && hit < suffix)))
                {
                    if (auto found = target(text.substr(pos + 1, end - pos - 1), true, line, column))
                    {
                        first = pos + 1;
                        last = suffix > end + 1 ? suffix : end;
                        return found;
                    }
                }
                continue;
            }
            if (delimiter(ch) || ch == L'(' || ch == L'[' || ch == L'{')
                continue;
            size_t end = pos;
            while (end < text.size() && !delimiter(text[end]))
            {
                int line, column;
                const auto suffix = text[end] == L'(' ? location(text, end, line, column) : end;
                end = suffix > end ? suffix : end + 1;
            }

            const auto start = text.substr(pos);
            // Compiler locations can disambiguate spaces even without quotes.
            if (drivePath(start) || starts(start, L".\\") || starts(start, L"./") ||
                starts(start, L"..\\") || starts(start, L"../"))
            {
                const auto stop = text.find_first_of(L"<>\"'|\t", end);
                const auto limit = stop == text.npos ? text.size() : stop;
                for (size_t suffix = pos; suffix < limit; ++suffix)
                {
                    int line, column;
                    const auto located = location(text, suffix, line, column);
                    if (located == suffix || (located < text.size() && !boundary(text[located]) &&
                        std::wstring_view(L").]}").find(text[located]) == text.npos))
                        continue;
                    if (hit < located)
                    {
                        if (auto found = target(text.substr(pos, located - pos), false))
                        {
                            first = pos;
                            last = located;
                            return found;
                        }
                    }
                    break;
                }
            }

            const auto trimmed = pos + trimToken(text.substr(pos, end - pos));
            if (hit < trimmed)
            {
                if (auto found = target(text.substr(pos, trimmed - pos), false))
                {
                    first = pos;
                    last = trimmed;
                    return found;
                }
            }
            if (hit >= end && end > pos)
                pos = end - 1;
        }
        return {};
    }

    void plainLink(int row, int col)
    {
        // Enough neighboring rows to contain the longest launchable target,
        // even when a terminal wraps during a long line of output.
        const int neighbors = static_cast<int>(maxUnits / _screen.cols()) + 2;
        int firstRow = row;
        int lastRow = row;
        while (firstRow > 0 && row - firstRow < neighbors && _screen.wrapped(firstRow)) --firstRow;
        const int total = _screen.history() + _screen.rows();
        while (lastRow + 1 < total && lastRow - row < neighbors && _screen.wrapped(lastRow + 1)) ++lastRow;
        std::wstring text;
        std::vector<TextRow> rows;
        size_t hit = std::wstring::npos;
        for (int current = firstRow; current <= lastRow; ++current)
        {
            rows.push_back({current, text.size(), {}});
            auto& columns = rows.back().columns;
            auto fragment = _screen.text(current, &columns);
            // Plain detection must not read through concealed text or take over
            // part of a label that already has an explicit OSC 8 destination.
            for (size_t unit = 0; unit < fragment.size(); )
            {
                const int column = columns[unit];
                const auto cell = _screen.cell(current, column);
                do
                {
                    if (cell.uri || cell.attrs.conceal)
                        fragment[unit] = L'<';
                    ++unit;
                } while (unit < fragment.size() && columns[unit] == column);
            }
            text += fragment;
            if (current == row)
            {
                const auto at = std::lower_bound(columns.begin(), columns.end() - 1, col);
                if (at != columns.end() - 1 && *at == col)
                    hit = rows.back().offset + static_cast<size_t>(at - columns.begin());
            }
        }
        if (hit == text.npos)
            return;
        size_t first, last;
        _target = findPlain(text, hit, first, last);
        if (!_target)
            return;
        for (const auto& part : rows)
        {
            if (last <= part.offset)
                break;
            const auto count = part.columns.size() - 1;
            if (first >= part.offset + count)
                continue;
            const auto from = first > part.offset ? first - part.offset : 0;
            const auto to = (std::min)(last - part.offset, count);
            if (from < to)
                _spans.push_back({part.row, part.columns[from], part.columns[to]});
        }
    }

    TerminalScreen& _screen;
    const ViewEvents& _events;
    std::wstring _computer;
    std::optional<Target> _target;
    std::vector<Span> _spans;
};
}
