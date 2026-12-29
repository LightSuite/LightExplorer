#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "core/zip_reader.h"

namespace core {

struct DocxBlock {
    enum class Type { Paragraph, Heading, Table };
    Type type = Type::Paragraph;
    int heading_level = 0;
    bool bold = false;
    std::wstring text;
    std::vector<std::vector<std::wstring>> rows;  // Table cells
};

struct DocxDocument {
    std::vector<DocxBlock> blocks;
    std::wstring plain_text;
};

struct SheetCell {
    std::wstring text;
};

struct SheetData {
    std::wstring name;
    int max_row = 0;
    int max_col = 0;
    std::map<int, std::map<int, SheetCell>> cells;  // 1-based row/col
    std::vector<double> col_widths;                 // logical character widths
    std::wstring plain_text;
};

struct SlideShape {
    double x = 0, y = 0, cx = 0, cy = 0;  // EMU
    bool has_fill = false;
    uint32_t fill_rgb = 0;
    bool has_text = false;
    std::wstring text;
    double font_pt = 18.0;
    bool bold = false;
    bool has_text_color = false;
    uint32_t text_rgb = 0;
};

struct SlideData {
    double width_emu = 9144000.0;
    double height_emu = 6858000.0;
    std::vector<SlideShape> shapes;
    std::wstring plain_text;
};

// Native OOXML text/layout extraction (ZIP + XML only, bounded, no external libraries).
bool parse_docx(const ZipArchive& zip, DocxDocument& out);
bool parse_xlsx(const ZipArchive& zip, SheetData& out);
bool parse_pptx(const ZipArchive& zip, SlideData& out);

}  // namespace core
