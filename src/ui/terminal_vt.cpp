#include "ui/terminal_vt.h"

#include <algorithm>
#include <cstdlib>

namespace ui {

namespace {

int char_width(uint32_t cp)
{
    if (cp == 0)
        return 0;
    // Combining marks: ignore (keeps the base glyph intact).
    if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
        (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE20 && cp <= 0xFE2F) || (cp >= 0xFE00 && cp <= 0xFE0F))
        return 0;
    // Wide East Asian / emoji blocks occupy two cells.
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E) ||
        (cp >= 0x3041 && cp <= 0x33FF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) ||
        (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;
    return 1;
}

}  // namespace

TerminalVt::TerminalVt()
{
    reset(80, 24);
}

std::vector<TermCell> TerminalVt::blank_row() const
{
    return std::vector<TermCell>(static_cast<size_t>(std::max(1, cols_)));
}

void TerminalVt::reset(int cols, int rows)
{
    cols_ = std::max(1, cols);
    rows_ = std::max(1, rows);
    cx_ = 0;
    cy_ = 0;
    lines_.clear();
    for (int i = 0; i < rows_; ++i)
        lines_.push_back(blank_row());
    pen_ = TermCell{};
    wrap_pending_ = false;
    scroll_top_ = 0;
    scroll_bottom_ = rows_ - 1;
    view_offset_ = 0;
    cursor_visible_ = true;
    alt_screen_ = false;
    main_lines_.clear();
    saved_valid_ = false;
    parse_ = Parse::Ground;
    seq_.clear();
    seq_private_.clear();
    osc_text_.clear();
    str_esc_ = false;
    title_.clear();
    utf8_cp_ = 0;
    utf8_need_ = 0;
}

void TerminalVt::resize(int cols, int rows)
{
    cols = std::max(1, cols);
    rows = std::max(1, rows);
    if (cols == cols_ && rows == rows_) {
        scroll_bottom_ = rows_ - 1;
        return;
    }
    const bool saved_wrap = wrap_pending_;
    for (auto& line : lines_) {
        line.resize(static_cast<size_t>(cols));
        for (auto& cell : line) {
            if (cell.continuation) {
                cell = TermCell{};
            }
        }
    }
    if (rows > rows_) {
        for (int i = 0; i < rows - rows_; ++i)
            lines_.push_back(blank_row());
    } else if (rows < rows_) {
        // Drop blank/cursor-unused rows from the bottom of the live screen; keep scrollback.
        const int history = std::max(0, static_cast<int>(lines_.size()) - rows_);
        while (static_cast<int>(lines_.size()) > history + rows)
            lines_.pop_back();
        if (lines_.empty())
            lines_.push_back(blank_row());
    }
    cols_ = cols;
    rows_ = rows;
    if (cy_ >= rows_)
        cy_ = rows_ - 1;
    if (cx_ >= cols_)
        cx_ = cols_ - 1;
    if (cy_ < 0)
        cy_ = 0;
    if (cx_ < 0)
        cx_ = 0;
    scroll_top_ = 0;
    scroll_bottom_ = rows_ - 1;
    trim_history();
    view_offset_ = std::clamp(view_offset_, 0, scrollback_lines());
    wrap_pending_ = saved_wrap && cx_ < cols_ - 1;
}

const TermCell& TerminalVt::cell_at(int line, int col) const
{
    static const TermCell kBlank{};
    if (line < 0 || line >= static_cast<int>(lines_.size()) || col < 0 || col >= cols_)
        return kBlank;
    return lines_[static_cast<size_t>(line)][static_cast<size_t>(col)];
}

std::vector<TermCell>& TerminalVt::screen_row(int screen_y)
{
    const int line = static_cast<int>(lines_.size()) - rows_ + screen_y;
    return lines_[static_cast<size_t>(std::clamp(line, 0, static_cast<int>(lines_.size()) - 1))];
}

const std::vector<TermCell>& TerminalVt::screen_row(int screen_y) const
{
    const int line = static_cast<int>(lines_.size()) - rows_ + screen_y;
    return lines_[static_cast<size_t>(std::clamp(line, 0, static_cast<int>(lines_.size()) - 1))];
}

void TerminalVt::trim_history()
{
    const int limit = rows_ + kMaxScrollback;
    if (alt_screen_) {
        while (static_cast<int>(lines_.size()) > rows_)
            lines_.pop_front();
    } else {
        while (static_cast<int>(lines_.size()) > limit)
            lines_.pop_front();
    }
    view_offset_ = std::clamp(view_offset_, 0, scrollback_lines());
}

void TerminalVt::scroll_lines(int delta)
{
    view_offset_ = std::clamp(view_offset_ + delta, 0, scrollback_lines());
}

void TerminalVt::scroll_up_region(int top, int bottom, int count)
{
    if (count <= 0 || top < 0 || bottom >= rows_ || top > bottom)
        return;
    const bool full_screen = (top == 0 && bottom == rows_ - 1);
    for (int i = 0; i < count; ++i) {
        if (full_screen && !alt_screen_) {
            lines_.push_back(blank_row());
            trim_history();
            continue;
        }
        lines_.erase(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + bottom));
        lines_.insert(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + bottom), blank_row());
    }
}

void TerminalVt::scroll_down_region(int top, int bottom, int count)
{
    if (count <= 0 || top < 0 || bottom >= rows_ || top > bottom)
        return;
    for (int i = 0; i < count; ++i) {
        lines_.erase(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + top));
        lines_.insert(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + top), blank_row());
    }
}

void TerminalVt::new_line()
{
    wrap_pending_ = false;
    if (cy_ == scroll_bottom_) {
        scroll_up_region(scroll_top_, scroll_bottom_, 1);
    } else if (cy_ < rows_ - 1) {
        ++cy_;
    }
}

void TerminalVt::put_char(wchar_t ch)
{
    if (wrap_pending_) {
        cx_ = 0;
        new_line();
    }
    const uint32_t cp = static_cast<uint32_t>(ch);
    int width = char_width(cp);
    if (width == 0)
        return;
    if (width == 2 && cols_ < 2)
        width = 1;
    if (width == 2 && cx_ >= cols_ - 1) {
        cx_ = 0;
        new_line();
    }
    auto& row = screen_row(cy_);
    TermCell cell = pen_;
    cell.ch = ch;
    cell.continuation = false;
    if (cx_ >= 0 && cx_ < cols_) {
        if (row[static_cast<size_t>(cx_)].continuation && cx_ > 0) {
            // Overwriting the tail of a wide glyph clears its lead cell.
            row[static_cast<size_t>(cx_ - 1)] = TermCell{};
        }
        row[static_cast<size_t>(cx_)] = cell;
        if (width == 2 && cx_ + 1 < cols_) {
            TermCell tail = pen_;
            tail.ch = L' ';
            tail.continuation = true;
            row[static_cast<size_t>(cx_ + 1)] = tail;
        }
    }
    cx_ += width;
    if (cx_ >= cols_) {
        cx_ = cols_ - 1;
        wrap_pending_ = true;
    }
    if (view_offset_ != 0 && !wrap_pending_)
        view_offset_ = std::clamp(view_offset_, 0, scrollback_lines());
}

void TerminalVt::put_codepoint(uint32_t cp)
{
    if (cp == 0)
        return;
    if (cp > 0xFFFF)
        put_char(L'?');
    else
        put_char(static_cast<wchar_t>(cp));
}

void TerminalVt::erase_cells(int screen_y, int from_x, int to_x)
{
    if (screen_y < 0 || screen_y >= rows_)
        return;
    auto& row = screen_row(screen_y);
    const int a = std::clamp(from_x, 0, cols_);
    const int b = std::clamp(to_x, 0, cols_);
    for (int x = a; x < b; ++x) {
        const TermCell& old = row[static_cast<size_t>(x)];
        TermCell blank = pen_;
        blank.ch = L' ';
        blank.continuation = false;
        // Background color of the erased cell is the current pen background (xterm ED/EL).
        if (old.continuation && x > 0)
            row[static_cast<size_t>(x - 1)] = TermCell{};
        row[static_cast<size_t>(x)] = blank;
    }
}

void TerminalVt::clear_screen_from(int screen_y, int from_x, bool include_after_rows)
{
    if (screen_y < 0 || screen_y >= rows_)
        return;
    erase_cells(screen_y, from_x, cols_);
    for (int y = screen_y + 1; y < rows_ && include_after_rows; ++y)
        erase_cells(y, 0, cols_);
    wrap_pending_ = false;
}

void TerminalVt::enter_alt_screen(bool save_cursor)
{
    if (alt_screen_)
        return;
    if (save_cursor) {
        main_lines_ = lines_;
        main_cx_ = cx_;
        main_cy_ = cy_;
        main_view_offset_ = view_offset_;
    }
    alt_screen_ = true;
    lines_.clear();
    for (int i = 0; i < rows_; ++i)
        lines_.push_back(blank_row());
    cx_ = 0;
    cy_ = 0;
    view_offset_ = 0;
    wrap_pending_ = false;
    scroll_top_ = 0;
    scroll_bottom_ = rows_ - 1;
}

void TerminalVt::leave_alt_screen(bool restore_cursor)
{
    if (!alt_screen_)
        return;
    alt_screen_ = false;
    if (restore_cursor && !main_lines_.empty()) {
        lines_.swap(main_lines_);
        main_lines_.clear();
        cx_ = std::clamp(main_cx_, 0, cols_ - 1);
        cy_ = std::clamp(main_cy_, 0, rows_ - 1);
        view_offset_ = main_view_offset_;
    }
    wrap_pending_ = false;
    scroll_top_ = 0;
    scroll_bottom_ = rows_ - 1;
    trim_history();
}

int TerminalVt::param(size_t i, int def) const
{
    // seq_ holds the raw parameter bytes (without private prefix / intermediates).
    size_t start = 0;
    size_t index = 0;
    size_t pos = 0;
    while (pos <= seq_.size()) {
        const bool end = pos == seq_.size() || seq_[pos] == ';';
        if (end) {
            int value = 0;
            bool any = false;
            for (size_t k = start; k < pos; ++k) {
                if (seq_[k] >= '0' && seq_[k] <= '9') {
                    any = true;
                    value = value * 10 + (seq_[k] - '0');
                    if (value > 65535)
                        value = 65535;
                }
            }
            if (index == i)
                return any ? value : def;
            ++index;
            start = pos + 1;
        }
        ++pos;
    }
    return def;
}

void TerminalVt::handle_control(uint32_t cp)
{
    switch (cp) {
    case 0x07:  // BEL
    case 0x00:
    case 0x0E:
    case 0x0F:
        break;
    case 0x08:  // BS
        if (cx_ > 0) {
            --cx_;
            if (screen_row(cy_)[static_cast<size_t>(cx_)].continuation && cx_ > 0)
                --cx_;
        }
        wrap_pending_ = false;
        break;
    case 0x09: {  // HT: next tab stop (8 columns)
        const int next = std::min(cols_ - 1, ((cx_ / 8) + 1) * 8);
        cx_ = next;
        wrap_pending_ = false;
        break;
    }
    case 0x0A:  // LF
    case 0x0B:  // VT
    case 0x0C:  // FF
        new_line();
        break;
    case 0x0D:  // CR
        cx_ = 0;
        wrap_pending_ = false;
        break;
    default:
        break;
    }
}

void TerminalVt::handle_esc(uint32_t cp)
{
    switch (cp) {
    case '[':
        parse_ = Parse::Csi;
        seq_.clear();
        seq_private_.clear();
        break;
    case ']':
        parse_ = Parse::Osc;
        osc_text_.clear();
        str_esc_ = false;
        break;
    case 'P':
    case '^':
    case '_':
    case 'X':
        parse_ = Parse::Str;
        osc_text_.clear();
        str_esc_ = false;
        break;
    case '(':
    case ')':
    case '*':
    case '+':
    case '#':
    case '%':
        parse_ = Parse::Charset;
        break;
    case '7':
        saved_valid_ = true;
        saved_x_ = cx_;
        saved_y_ = cy_;
        saved_pen_ = pen_;
        parse_ = Parse::Ground;
        break;
    case '8':
        if (saved_valid_) {
            cx_ = std::clamp(saved_x_, 0, cols_ - 1);
            cy_ = std::clamp(saved_y_, 0, rows_ - 1);
            pen_ = saved_pen_;
            wrap_pending_ = false;
        }
        parse_ = Parse::Ground;
        break;
    case 'D':  // IND
        new_line();
        parse_ = Parse::Ground;
        break;
    case 'E':  // NEL
        cx_ = 0;
        new_line();
        parse_ = Parse::Ground;
        break;
    case 'M':  // RI
        wrap_pending_ = false;
        if (cy_ == scroll_top_)
            scroll_down_region(scroll_top_, scroll_bottom_, 1);
        else if (cy_ > 0)
            --cy_;
        parse_ = Parse::Ground;
        break;
    case 'c':  // RIS
        reset(cols_, rows_);
        break;
    default:
        parse_ = Parse::Ground;
        break;
    }
}

void TerminalVt::handle_sgr()
{
    // Parse parameter list (empty = 0).
    std::vector<int> params;
    {
        int value = 0;
        bool any = false;
        for (char ch : seq_) {
            if (ch >= '0' && ch <= '9') {
                any = true;
                value = value * 10 + (ch - '0');
                if (value > 65535)
                    value = 65535;
            } else if (ch == ';') {
                params.push_back(any ? value : 0);
                value = 0;
                any = false;
            }
        }
        params.push_back(any ? value : 0);
    }
    for (size_t i = 0; i < params.size(); ++i) {
        const int n = params[i];
        if (n == 0) {
            const wchar_t keep = pen_.ch;
            pen_ = TermCell{};
            pen_.ch = keep;
        } else if (n == 1) {
            pen_.bold = true;
        } else if (n == 2) {
            pen_.dim = true;
        } else if (n == 4) {
            pen_.underline = true;
        } else if (n == 7) {
            pen_.inverse = true;
        } else if (n == 21 || n == 22) {
            pen_.bold = false;
            pen_.dim = false;
        } else if (n == 24) {
            pen_.underline = false;
        } else if (n == 27) {
            pen_.inverse = false;
        } else if (n >= 30 && n <= 37) {
            pen_.fg_kind = 1;
            pen_.fg = static_cast<uint32_t>(n - 30);
        } else if (n == 38 || n == 48) {
            const bool is_fg = n == 38;
            if (i + 1 < params.size()) {
                const int mode = params[i + 1];
                if (mode == 5 && i + 2 < params.size()) {
                    if (is_fg) {
                        pen_.fg_kind = 1;
                        pen_.fg = static_cast<uint32_t>(params[i + 2] & 255);
                    } else {
                        pen_.bg_kind = 1;
                        pen_.bg = static_cast<uint32_t>(params[i + 2] & 255);
                    }
                    i += 2;
                } else if (mode == 2 && i + 4 < params.size()) {
                    const uint32_t pack = (static_cast<uint32_t>(params[i + 2] & 255) << 16) |
                                          (static_cast<uint32_t>(params[i + 3] & 255) << 8) |
                                          static_cast<uint32_t>(params[i + 4] & 255);
                    if (is_fg) {
                        pen_.fg_kind = 2;
                        pen_.fg = pack;
                    } else {
                        pen_.bg_kind = 2;
                        pen_.bg = pack;
                    }
                    i += 4;
                }
            }
        } else if (n == 39) {
            pen_.fg_kind = 0;
            pen_.fg = 0;
        } else if (n >= 40 && n <= 47) {
            pen_.bg_kind = 1;
            pen_.bg = static_cast<uint32_t>(n - 40);
        } else if (n == 49) {
            pen_.bg_kind = 0;
            pen_.bg = 0;
        } else if (n >= 90 && n <= 97) {
            pen_.fg_kind = 1;
            pen_.fg = static_cast<uint32_t>(n - 90 + 8);
        } else if (n >= 100 && n <= 107) {
            pen_.bg_kind = 1;
            pen_.bg = static_cast<uint32_t>(n - 100 + 8);
        }
    }
}

void TerminalVt::handle_csi(uint32_t final_ch)
{
    const char priv = seq_private_.empty() ? 0 : seq_private_[0];
    const int p0 = param(0, 0);
    const int p1 = param(1, 0);
    const int n1 = p0 > 0 ? p0 : 1;
    const int n2 = p1 > 0 ? p1 : 1;
    const int top = scroll_top_;
    const int bottom = scroll_bottom_;

    auto home = [&]() {
        cx_ = 0;
        cy_ = top;
        wrap_pending_ = false;
    };

    if (priv == '?') {
        if (final_ch == 'h' || final_ch == 'l') {
            const bool set = final_ch == 'h';
            // Iterate all ';'-separated modes.
            size_t start = 0;
            for (size_t pos = 0; pos <= seq_.size(); ++pos) {
                if (pos == seq_.size() || seq_[pos] == ';') {
                    int mode = 0;
                    for (size_t k = start; k < pos; ++k)
                        if (seq_[k] >= '0' && seq_[k] <= '9')
                            mode = mode * 10 + (seq_[k] - '0');
                    start = pos + 1;
                    switch (mode) {
                    case 25:
                        cursor_visible_ = set;
                        break;
                    case 47:
                    case 1047:
                        if (set)
                            enter_alt_screen(false);
                        else
                            leave_alt_screen(false);
                        break;
                    case 1048:
                        if (set) {
                            saved_valid_ = true;
                            saved_x_ = cx_;
                            saved_y_ = cy_;
                            saved_pen_ = pen_;
                        } else if (saved_valid_) {
                            cx_ = std::clamp(saved_x_, 0, cols_ - 1);
                            cy_ = std::clamp(saved_y_, 0, rows_ - 1);
                            pen_ = saved_pen_;
                            wrap_pending_ = false;
                        }
                        break;
                    case 1049:
                        if (set) {
                            saved_valid_ = true;
                            saved_x_ = cx_;
                            saved_y_ = cy_;
                            saved_pen_ = pen_;
                            enter_alt_screen(true);
                        } else {
                            leave_alt_screen(true);
                            if (saved_valid_) {
                                cx_ = std::clamp(saved_x_, 0, cols_ - 1);
                                cy_ = std::clamp(saved_y_, 0, rows_ - 1);
                                pen_ = saved_pen_;
                            }
                            wrap_pending_ = false;
                        }
                        break;
                    default:
                        break;
                    }
                }
            }
        }
        parse_ = Parse::Ground;
        return;
    }
    if (priv != 0) {
        parse_ = Parse::Ground;
        return;
    }

    switch (final_ch) {
    case 'A':  // CUU
        cy_ = std::max(top, cy_ - n1);
        wrap_pending_ = false;
        break;
    case 'B':  // CUD
    case 'e':  // VPR
        cy_ = std::min(bottom, cy_ + n1);
        wrap_pending_ = false;
        break;
    case 'C':  // CUF
    case 'a':  // HPR
        cx_ = std::min(cols_ - 1, cx_ + n1);
        wrap_pending_ = false;
        break;
    case 'D':  // CUB
        cx_ = std::max(0, cx_ - n1);
        wrap_pending_ = false;
        break;
    case 'E':  // CNL
        cy_ = std::min(bottom, cy_ + n1);
        cx_ = 0;
        wrap_pending_ = false;
        break;
    case 'F':  // CPL
        cy_ = std::max(top, cy_ - n1);
        cx_ = 0;
        wrap_pending_ = false;
        break;
    case 'G':  // CHA
    case '`':  // HPA
        cx_ = std::clamp(n1 - 1, 0, cols_ - 1);
        wrap_pending_ = false;
        break;
    case 'd':  // VPA
        cy_ = std::clamp(top + n1 - 1, top, bottom);
        wrap_pending_ = false;
        break;
    case 'H':  // CUP
    case 'f':  // HVP
        cx_ = std::clamp(n2 - 1, 0, cols_ - 1);
        cy_ = std::clamp(top + n1 - 1, top, bottom);
        wrap_pending_ = false;
        break;
    case 'J': {  // ED
        const int mode = p0;
        if (mode == 0) {
            erase_cells(cy_, cx_, cols_);
            for (int y = cy_ + 1; y < rows_; ++y)
                erase_cells(y, 0, cols_);
            wrap_pending_ = false;
        } else if (mode == 1) {
            for (int y = 0; y < cy_; ++y)
                erase_cells(y, 0, cols_);
            erase_cells(cy_, 0, cx_ + 1);
            wrap_pending_ = false;
        } else if (mode == 2 || mode == 3) {
            if (mode == 3 && !alt_screen_ && static_cast<int>(lines_.size()) > rows_) {
                const int history = static_cast<int>(lines_.size()) - rows_;
                lines_.erase(lines_.begin(), lines_.begin() + history);
            }
            for (int y = 0; y < rows_; ++y)
                erase_cells(y, 0, cols_);
            wrap_pending_ = false;
        }
        view_offset_ = 0;
        break;
    }
    case 'K': {  // EL
        const int mode = p0;
        if (mode == 0)
            erase_cells(cy_, cx_, cols_);
        else if (mode == 1)
            erase_cells(cy_, 0, cx_ + 1);
        else if (mode == 2)
            erase_cells(cy_, 0, cols_);
        wrap_pending_ = false;
        break;
    }
    case 'X': {  // ECH
        erase_cells(cy_, cx_, std::min(cols_, cx_ + n1));
        break;
    }
    case 'L': {  // IL
        if (cy_ >= top && cy_ <= bottom) {
            const int count = std::min(n1, bottom - cy_ + 1);
            for (int i = 0; i < count; ++i) {
                lines_.erase(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + bottom));
                lines_.insert(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + cy_), blank_row());
            }
        }
        cx_ = 0;
        wrap_pending_ = false;
        break;
    }
    case 'M': {  // DL
        if (cy_ >= top && cy_ <= bottom) {
            const int count = std::min(n1, bottom - cy_ + 1);
            for (int i = 0; i < count; ++i) {
                lines_.erase(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + cy_));
                lines_.insert(lines_.begin() + (static_cast<int>(lines_.size()) - rows_ + bottom), blank_row());
            }
        }
        cx_ = 0;
        wrap_pending_ = false;
        break;
    }
    case '@': {  // ICH
        auto& row = screen_row(cy_);
        const int count = std::min(n1, cols_ - cx_);
        if (count > 0) {
            for (int x = cols_ - 1; x >= cx_ + count; --x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x - count)];
            for (int x = cx_; x < cx_ + count; ++x) {
                TermCell blank = pen_;
                blank.ch = L' ';
                blank.continuation = false;
                row[static_cast<size_t>(x)] = blank;
            }
        }
        wrap_pending_ = false;
        break;
    }
    case 'P': {  // DCH
        auto& row = screen_row(cy_);
        const int count = std::min(n1, cols_ - cx_);
        if (count > 0) {
            for (int x = cx_; x < cols_ - count; ++x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x + count)];
            for (int x = cols_ - count; x < cols_; ++x) {
                TermCell blank = pen_;
                blank.ch = L' ';
                blank.continuation = false;
                row[static_cast<size_t>(x)] = blank;
            }
        }
        wrap_pending_ = false;
        break;
    }
    case 'S':  // SU
        scroll_up_region(top, bottom, n1);
        break;
    case 'T':  // SD
        scroll_down_region(top, bottom, n1);
        break;
    case 'm':
        handle_sgr();
        break;
    case 'r': {  // DECSTBM
        const int new_top = std::clamp(n1 - 1, 0, rows_ - 1);
        const int new_bottom = std::clamp((p1 > 0 ? p1 : rows_) - 1, 0, rows_ - 1);
        if (new_top < new_bottom) {
            scroll_top_ = new_top;
            scroll_bottom_ = new_bottom;
        } else {
            scroll_top_ = 0;
            scroll_bottom_ = rows_ - 1;
        }
        home();
        break;
    }
    case 's':
        saved_valid_ = true;
        saved_x_ = cx_;
        saved_y_ = cy_;
        saved_pen_ = pen_;
        break;
    case 'u':
        if (saved_valid_) {
            cx_ = std::clamp(saved_x_, 0, cols_ - 1);
            cy_ = std::clamp(saved_y_, 0, rows_ - 1);
            pen_ = saved_pen_;
            wrap_pending_ = false;
        }
        break;
    case 'h':
    case 'l':
        // Non-private insert/replace modes (4 = IRM) are ignored; we always replace.
        break;
    default:
        break;
    }
    parse_ = Parse::Ground;
}

void TerminalVt::feed_utf8(const char* data, size_t len)
{
    if (!data || len == 0)
        return;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char b = static_cast<unsigned char>(data[i]);
        uint32_t cp = 0;
        if (utf8_need_ == 0) {
            if (b < 0x80) {
                cp = b;
            } else if ((b & 0xE0) == 0xC0) {
                utf8_cp_ = b & 0x1F;
                utf8_need_ = 1;
                continue;
            } else if ((b & 0xF0) == 0xE0) {
                utf8_cp_ = b & 0x0F;
                utf8_need_ = 2;
                continue;
            } else if ((b & 0xF8) == 0xF0) {
                utf8_cp_ = b & 0x07;
                utf8_need_ = 3;
                continue;
            } else {
                continue;  // stray continuation / invalid lead
            }
        } else {
            if ((b & 0xC0) != 0x80) {
                utf8_need_ = 0;
                utf8_cp_ = 0;
                continue;
            }
            utf8_cp_ = (utf8_cp_ << 6) | (b & 0x3F);
            if (--utf8_need_ > 0)
                continue;
            cp = utf8_cp_;
            utf8_need_ = 0;
        }

        // Route the decoded codepoint to the parser.
        switch (parse_) {
        case Parse::Ground:
            if (cp == 0x1B) {
                parse_ = Parse::Esc;
            } else if (cp < 0x20 || cp == 0x7F) {
                handle_control(cp == 0x7F ? 0 : cp);
            } else {
                put_codepoint(cp);
            }
            break;
        case Parse::Esc:
            if (cp < 0x20) {
                handle_control(cp);
                break;
            }
            handle_esc(cp);
            break;
        case Parse::Charset:
            parse_ = Parse::Ground;
            break;
        case Parse::Csi:
            if (cp == 0x1B) {
                parse_ = Parse::Esc;
            } else if (cp >= 0x40 && cp <= 0x7E) {
                handle_csi(cp);
            } else if (cp == '?' || cp == '>' || cp == '<' || cp == '=' || cp == '!') {
                if (seq_.empty())
                    seq_private_.push_back(static_cast<char>(cp));
                else
                    seq_.push_back(static_cast<char>(cp));
            } else if (cp >= 0x20 && cp <= 0x3F) {
                seq_.push_back(static_cast<char>(cp));
            } else if (cp == 0x18 || cp == 0x1A) {
                parse_ = Parse::Ground;
            }
            break;
        case Parse::Osc:
        case Parse::Str: {
            const bool osc = parse_ == Parse::Osc;
            if (cp == 0x07) {
                if (osc) {
                    const size_t sep = osc_text_.find(L';');
                    if (sep != std::wstring::npos) {
                        const std::wstring code = osc_text_.substr(0, sep);
                        if (code == L"0" || code == L"2")
                            title_ = osc_text_.substr(sep + 1);
                    }
                }
                parse_ = Parse::Ground;
            } else if (cp == 0x1B) {
                str_esc_ = true;
            } else if (cp == '\\' && str_esc_) {
                if (osc) {
                    const size_t sep = osc_text_.find(L';');
                    if (sep != std::wstring::npos) {
                        const std::wstring code = osc_text_.substr(0, sep);
                        if (code == L"0" || code == L"2")
                            title_ = osc_text_.substr(sep + 1);
                    }
                }
                parse_ = Parse::Ground;
                str_esc_ = false;
            } else {
                str_esc_ = false;
                if (osc && osc_text_.size() < 512) {
                    if (cp > 0xFFFF)
                        osc_text_.push_back(L'?');
                    else
                        osc_text_.push_back(static_cast<wchar_t>(cp));
                }
            }
            break;
        }
        }
    }
}

}  // namespace ui
