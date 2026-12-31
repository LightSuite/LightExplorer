#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace ui {

// One terminal screen cell (character + SGR attributes). Color kinds mirror the VT model:
// 0 = theme default, 1 = indexed (0..255), 2 = 24-bit RGB.
struct TermCell {
    wchar_t ch = L' ';
    bool continuation = false;  // second column of a wide glyph
    uint8_t fg_kind = 0;
    uint32_t fg = 0;
    uint8_t bg_kind = 0;
    uint32_t bg = 0;
    bool bold = false;
    bool dim = false;
    bool underline = false;
    bool inverse = false;
};

// Pure VT100/xterm screen emulator used by the embedded ConPTY terminal pane. No Win32 or
// UI dependencies so the render harness can drive it deterministically with fake output.
class TerminalVt {
public:
    static constexpr int kMaxScrollback = 2000;

    TerminalVt();
    void reset(int cols, int rows);
    void resize(int cols, int rows);
    void feed(const std::string& bytes) { feed_utf8(bytes.data(), bytes.size()); }
    void feed_utf8(const char* data, size_t len);

    int cols() const { return cols_; }
    int rows() const { return rows_; }
    int cursor_x() const { return cx_; }
    int cursor_y() const { return cy_; }
    bool cursor_visible() const { return cursor_visible_; }
    bool alt_screen() const { return alt_screen_; }
    const std::wstring& title() const { return title_; }
    // Absolute line index into scrollback + screen (0 = oldest retained line).
    int total_lines() const { return static_cast<int>(lines_.size()); }
    const TermCell& cell_at(int line, int col) const;
    // Lines scrolled up from the live bottom (0 = following output).
    int scroll_offset() const { return view_offset_; }
    int scrollback_lines() const { return total_lines() > rows_ ? total_lines() - rows_ : 0; }
    // delta > 0 scrolls up toward older output; clamps to [0, scrollback].
    void scroll_lines(int delta);
    void scroll_to_bottom() { view_offset_ = 0; }

private:
    enum class Parse { Ground, Esc, Csi, Osc, Str, Charset };

    std::vector<TermCell> blank_row() const;
    std::vector<TermCell>& screen_row(int screen_y);
    const std::vector<TermCell>& screen_row(int screen_y) const;
    void trim_history();
    void scroll_up_region(int top, int bottom, int count);
    void scroll_down_region(int top, int bottom, int count);
    void new_line();
    void put_char(wchar_t ch);
    void put_codepoint(uint32_t cp);
    void handle_control(uint32_t cp);
    void handle_esc(uint32_t cp);
    void handle_csi(uint32_t final_ch);
    void handle_sgr();
    void erase_cells(int screen_y, int from_x, int to_x);
    void clear_screen_from(int screen_y, int from_x, bool include_after_rows);
    void enter_alt_screen(bool save_cursor);
    void leave_alt_screen(bool restore_cursor);
    int param(size_t i, int def) const;

    int cols_ = 80;
    int rows_ = 24;
    int cx_ = 0;
    int cy_ = 0;
    std::deque<std::vector<TermCell>> lines_;
    TermCell pen_;
    bool wrap_pending_ = false;
    int scroll_top_ = 0;
    int scroll_bottom_ = 23;
    int view_offset_ = 0;
    bool cursor_visible_ = true;
    bool alt_screen_ = false;
    // Saved main screen while the alternate screen is active.
    std::deque<std::vector<TermCell>> main_lines_;
    int main_cx_ = 0;
    int main_cy_ = 0;
    int main_view_offset_ = 0;
    // DECSC/DECRC (ESC 7/8, CSI s/u).
    bool saved_valid_ = false;
    int saved_x_ = 0;
    int saved_y_ = 0;
    TermCell saved_pen_;

    // Parser state.
    Parse parse_ = Parse::Ground;
    std::string seq_;
    std::string seq_private_;
    std::wstring osc_text_;
    bool str_esc_ = false;
    std::wstring title_;

    // Incremental UTF-8 decoder.
    uint32_t utf8_cp_ = 0;
    int utf8_need_ = 0;
};

}  // namespace ui
