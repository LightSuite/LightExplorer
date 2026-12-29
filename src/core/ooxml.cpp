#include "core/ooxml.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace core {

namespace {

std::string zip_text(const ZipArchive& zip, const std::string& name)
{
    std::vector<unsigned char> bytes;
    if (!zip.extract(name, bytes, 16u * 1024u * 1024u))
        return std::string();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::wstring unescape_xml(const std::wstring& in)
{
    std::wstring out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != L'&') {
            out.push_back(in[i]);
            continue;
        }
        const size_t semi = in.find(L';', i + 1);
        if (semi == std::wstring::npos || semi - i > 10) {
            out.push_back(in[i]);
            continue;
        }
        const std::wstring ent = in.substr(i + 1, semi - i - 1);
        if (ent == L"amp") out.push_back(L'&');
        else if (ent == L"lt") out.push_back(L'<');
        else if (ent == L"gt") out.push_back(L'>');
        else if (ent == L"quot") out.push_back(L'"');
        else if (ent == L"apos") out.push_back(L'\'');
        else if (!ent.empty() && ent[0] == L'#') {
            wchar_t* tail = nullptr;
            long v = 0;
            if (ent.size() > 1 && (ent[1] == L'x' || ent[1] == L'X'))
                v = wcstol(ent.c_str() + 2, &tail, 16);
            else
                v = wcstol(ent.c_str() + 1, &tail, 10);
            if (tail && *tail == 0 && v > 0 && v <= 0x10FFFF)
                out.push_back(static_cast<wchar_t>(v));
            else
                out.push_back(L'?');
        } else {
            out.push_back(L'&');
            out += ent;
            out.push_back(L';');
        }
        i = semi;
    }
    return out;
}

std::wstring xml_to_wide(const std::string& xml)
{
    return utf8_to_wstring(xml);
}

// Attribute lookup on a single tag string (start `<...` up to `>`).
std::wstring tag_attr(const std::wstring& tag, const std::wstring& name)
{
    if (tag.empty())
        return std::wstring();
    size_t pos = 0;
    while ((pos = tag.find(name, pos)) != std::wstring::npos) {
        const size_t before = pos;
        pos += name.size();
        if (before > 0) {
            const wchar_t prev = tag[before - 1];
            if (prev != L' ' && prev != L'\t' && prev != L'\n' && prev != L'<' && prev != L':')
                continue;
        }
        while (pos < tag.size() && (tag[pos] == L' ' || tag[pos] == L'\t'))
            ++pos;
        if (pos >= tag.size() || tag[pos] != L'=')
            continue;
        ++pos;
        while (pos < tag.size() && (tag[pos] == L' ' || tag[pos] == L'\t'))
            ++pos;
        if (pos >= tag.size())
            return std::wstring();
        const wchar_t q = tag[pos];
        if (q != L'"' && q != L'\'')
            return std::wstring();
        const size_t end = tag.find(q, pos + 1);
        if (end == std::wstring::npos)
            return std::wstring();
        return unescape_xml(tag.substr(pos + 1, end - pos - 1));
    }
    return std::wstring();
}

std::wstring find_tag_text(const std::wstring& xml, const std::wstring& open_name, size_t from = 0,
                           size_t* end_out = nullptr)
{
    // Finds `<open_name ...>...</open_name>` or self-closing `<open_name .../>`.
    const std::wstring open = L"<" + open_name;
    size_t p = from;
    while ((p = xml.find(open, p)) != std::wstring::npos) {
        const size_t after = p + open.size();
        if (after >= xml.size())
            break;
        const wchar_t c = xml[after];
        if (c != L' ' && c != L'\t' && c != L'\n' && c != L'\r' && c != L'>' && c != L'/')
            continue;
        const size_t gt = xml.find(L'>', after);
        if (gt == std::wstring::npos)
            break;
        if (gt > 0 && xml[gt - 1] == L'/') {
            if (end_out) *end_out = gt + 1;
            return std::wstring();
        }
        const std::wstring close = L"</" + open_name + L">";
        const size_t ce = xml.find(close, gt + 1);
        if (ce == std::wstring::npos)
            break;
        if (end_out) *end_out = ce + close.size();
        return xml.substr(gt + 1, ce - gt - 1);
    }
    if (end_out) *end_out = xml.size();
    return std::wstring();
}

// All text inside `<tag ...>` elements (concatenated), e.g. `<w:t>` / `<a:t>`.
std::wstring collect_tag_texts(const std::wstring& xml, const std::wstring& tag, size_t from = 0,
                               size_t to = std::wstring::npos)
{
    std::wstring out;
    const std::wstring open = L"<" + tag;
    const std::wstring close = L"</" + tag + L">";
    if (to == std::wstring::npos || to > xml.size())
        to = xml.size();
    size_t p = from;
    while (p < to) {
        const size_t s = xml.find(open, p);
        if (s == std::wstring::npos || s >= to)
            break;
        const size_t after = s + open.size();
        if (after >= xml.size() || (xml[after] != L' ' && xml[after] != L'\t' && xml[after] != L'\n' &&
                                    xml[after] != L'\r' && xml[after] != L'>'))
        {
            p = after;
            continue;
        }
        const size_t gt = xml.find(L'>', after);
        if (gt == std::wstring::npos || gt >= to)
            break;
        if (gt > 0 && xml[gt - 1] == L'/') {
            p = gt + 1;
            continue;
        }
        const size_t ce = xml.find(close, gt + 1);
        if (ce == std::wstring::npos || ce >= to)
            break;
        out += unescape_xml(xml.substr(gt + 1, ce - gt - 1));
        p = ce + close.size();
    }
    return out;
}

uint32_t parse_hex_rgb(const std::wstring& v)
{
    if (v.size() != 6)
        return 0;
    uint32_t out = 0;
    for (wchar_t ch : v) {
        int n = 0;
        if (ch >= L'0' && ch <= L'9') n = ch - L'0';
        else if (ch >= L'a' && ch <= L'f') n = ch - L'a' + 10;
        else if (ch >= L'A' && ch <= L'F') n = ch - L'A' + 10;
        else return 0;
        out = (out << 4) | static_cast<uint32_t>(n);
    }
    return out;
}

double attr_double(const std::wstring& tag, const std::wstring& name, double fallback = 0.0)
{
    const std::wstring v = tag_attr(tag, name);
    if (v.empty())
        return fallback;
    wchar_t* tail = nullptr;
    const double d = wcstod(v.c_str(), &tail);
    return (tail && *tail == 0) ? d : fallback;
}

int attr_int(const std::wstring& tag, const std::wstring& name, int fallback = 0)
{
    const std::wstring v = tag_attr(tag, name);
    if (v.empty())
        return fallback;
    wchar_t* tail = nullptr;
    const long n = wcstol(v.c_str(), &tail, 10);
    return (tail && *tail == 0) ? static_cast<int>(n) : fallback;
}

std::string resolve_zip_target(const std::string& base_dir, const std::string& target)
{
    std::string t = target;
    std::replace(t.begin(), t.end(), '\\', '/');
    if (!t.empty() && t[0] == '/')
        return t.substr(1);
    std::string full = base_dir.empty() ? t : (base_dir + "/" + t);
    std::vector<std::string> parts;
    size_t p = 0;
    while (p <= full.size()) {
        const size_t slash = full.find('/', p);
        const size_t end = slash == std::string::npos ? full.size() : slash;
        const std::string seg = full.substr(p, end - p);
        if (seg == "..") {
            if (!parts.empty())
                parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        if (slash == std::string::npos)
            break;
        p = slash + 1;
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i)
            out += '/';
        out += parts[i];
    }
    return out;
}

std::string rels_target(const ZipArchive& zip, const std::string& rels_path, const std::wstring& rel_id)
{
    const std::string xml = zip_text(zip, rels_path);
    if (xml.empty())
        return std::string();
    const std::wstring wx = xml_to_wide(xml);
    size_t p = 0;
    while ((p = wx.find(L"<Relationship", p)) != std::wstring::npos) {
        const size_t gt = wx.find(L'>', p);
        if (gt == std::wstring::npos)
            break;
        const std::wstring tag = wx.substr(p, gt - p + 1);
        if (tag_attr(tag, L"Id") == rel_id) {
            const std::wstring target = tag_attr(tag, L"Target");
            return std::string(target.begin(), target.end());
        }
        p = gt + 1;
    }
    return std::string();
}

}  // namespace

bool parse_docx(const ZipArchive& zip, DocxDocument& out)
{
    out = {};
    const std::string xml_utf8 = zip_text(zip, "word/document.xml");
    if (xml_utf8.empty())
        return false;
    const std::wstring xml = xml_to_wide(xml_utf8);
    size_t pos = 0;
    const size_t body = xml.find(L"<w:body");
    if (body != std::wstring::npos) {
        const size_t gt = xml.find(L'>', body);
        if (gt != std::wstring::npos)
            pos = gt + 1;
    }
    auto add_block = [&](DocxBlock&& b) {
        if (b.type == DocxBlock::Type::Table) {
            std::wstring row_text;
            for (const auto& row : b.rows) {
                std::wstring line;
                for (const auto& cell : row) {
                    if (!line.empty())
                        line += L" | ";
                    line += cell;
                }
                if (!row_text.empty())
                    row_text += L"\n";
                row_text += line;
            }
            b.text = row_text;
        }
        if (!b.text.empty() || b.type == DocxBlock::Type::Table) {
            if (!out.plain_text.empty())
                out.plain_text += L"\n";
            out.plain_text += b.text;
            out.blocks.push_back(std::move(b));
        }
    };
    while (pos < xml.size()) {
        const size_t tbl = xml.find(L"<w:tbl", pos);
        const size_t par = xml.find(L"<w:p", pos);
        auto valid_par = [&](size_t p) {
            if (p == std::wstring::npos)
                return false;
            const size_t a = p + 4;
            if (a >= xml.size())
                return false;
            return xml[a] == L' ' || xml[a] == L'>' || xml[a] == L'\t' || xml[a] == L'\n' || xml[a] == L'\r';
        };
        const bool par_ok = valid_par(par);
        if (tbl == std::wstring::npos && !par_ok)
            break;
        if (tbl != std::wstring::npos && (!par_ok || tbl < par)) {
            const size_t tbl_end = xml.find(L"</w:tbl>", tbl);
            if (tbl_end == std::wstring::npos)
                break;
            DocxBlock b;
            b.type = DocxBlock::Type::Table;
            size_t tp = tbl;
            while (tp < tbl_end) {
                const size_t tr = xml.find(L"<w:tr", tp);
                if (tr == std::wstring::npos || tr >= tbl_end)
                    break;
                const size_t tr_gt = xml.find(L'>', tr);
                const size_t tr_end = xml.find(L"</w:tr>", tr_gt == std::wstring::npos ? tr : tr_gt);
                if (tr_gt == std::wstring::npos || tr_end == std::wstring::npos || tr_end > tbl_end)
                    break;
                std::vector<std::wstring> row;
                size_t cp = tr_gt + 1;
                while (cp < tr_end) {
                    const size_t tc = xml.find(L"<w:tc", cp);
                    if (tc == std::wstring::npos || tc >= tr_end)
                        break;
                    const size_t tc_gt = xml.find(L'>', tc);
                    const size_t tc_end = xml.find(L"</w:tc>", tc_gt == std::wstring::npos ? tc : tc_gt);
                    if (tc_gt == std::wstring::npos || tc_end == std::wstring::npos || tc_end > tr_end)
                        break;
                    const std::wstring cell_xml = xml.substr(tc_gt + 1, tc_end - tc_gt - 1);
                    std::wstring cell;
                    // Multiple paragraphs inside a cell join with spaces.
                    size_t pp = 0;
                    while (pp < cell_xml.size()) {
                        const std::wstring ptext = collect_tag_texts(cell_xml, L"w:t", pp);
                        if (ptext.empty())
                            break;
                        if (!cell.empty())
                            cell += L" ";
                        cell += ptext;
                        // advance past last w:t
                        const size_t last = cell_xml.rfind(L"</w:t>");
                        if (last == std::wstring::npos)
                            break;
                        // collect_tag_texts already returns all w:t concatenated; stop after one call
                        break;
                    }
                    row.push_back(cell);
                    cp = tc_end + 7;
                }
                if (!row.empty())
                    b.rows.push_back(std::move(row));
                tp = tr_end + 7;
            }
            if (!b.rows.empty())
                add_block(std::move(b));
            pos = tbl_end + 8;
            continue;
        }
        // Paragraph
        const size_t gt = xml.find(L'>', par);
        if (gt == std::wstring::npos)
            break;
        const size_t close = xml.find(L"</w:p>", gt + 1);
        if (close == std::wstring::npos)
            break;
        const std::wstring p = xml.substr(par, close + 6 - par);
        DocxBlock b;
        b.type = DocxBlock::Type::Paragraph;
        const size_t ppr = p.find(L"<w:pPr");
        if (ppr != std::wstring::npos) {
            const size_t ppr_gt = p.find(L'>', ppr);
            const size_t ppr_end = p.find(L"</w:pPr>", ppr_gt == std::wstring::npos ? ppr : ppr_gt);
            if (ppr_gt != std::wstring::npos && ppr_end != std::wstring::npos) {
                const std::wstring ppr_xml = p.substr(ppr, ppr_end - ppr);
                const size_t ps = ppr_xml.find(L"<w:pStyle");
                if (ps != std::wstring::npos) {
                    const size_t ps_gt = ppr_xml.find(L'>', ps);
                    if (ps_gt != std::wstring::npos) {
                        const std::wstring style = tag_attr(ppr_xml.substr(ps, ps_gt - ps + 1), L"w:val");
                        std::wstring ls;
                        for (wchar_t ch : style)
                            ls.push_back(static_cast<wchar_t>(towlower(ch)));
                        if (ls == L"title") {
                            b.heading_level = 1;
                        } else if (ls.rfind(L"heading", 0) == 0) {
                            int lvl = 0;
                            for (size_t i = 7; i < ls.size() && ls[i] >= L'0' && ls[i] <= L'9'; ++i)
                                lvl = lvl * 10 + (ls[i] - L'0');
                            b.heading_level = std::clamp(lvl, 1, 6);
                        }
                    }
                }
                const size_t ol = ppr_xml.find(L"<w:outlineLvl");
                if (ol != std::wstring::npos && b.heading_level == 0) {
                    const size_t ol_gt = ppr_xml.find(L'>', ol);
                    if (ol_gt != std::wstring::npos)
                        b.heading_level = std::clamp(attr_int(ppr_xml.substr(ol, ol_gt - ol + 1), L"w:val", 0) + 1, 1, 6);
                }
            }
        }
        if (b.heading_level > 0)
            b.type = DocxBlock::Type::Heading;
        if (p.find(L"<w:b/>") != std::wstring::npos || p.find(L"<w:b ") != std::wstring::npos ||
            p.find(L"<w:b>") != std::wstring::npos)
            b.bold = true;
        // Text runs (with tabs/breaks in document order).
        size_t rp = 0;
        while (rp < p.size()) {
            const size_t t = p.find(L"<w:t", rp);
            const size_t tab = p.find(L"<w:tab/>", rp);
            const size_t br = p.find(L"<w:br/>", rp);
            size_t next = std::min(t == std::wstring::npos ? p.size() : t,
                                   std::min(tab == std::wstring::npos ? p.size() : tab,
                                            br == std::wstring::npos ? p.size() : br));
            if (next >= p.size())
                break;
            if (next == t) {
                const size_t after = t + 4;
                if (after < p.size() && (p[after] == L' ' || p[after] == L'>')) {
                    const size_t tgt = p.find(L'>', after);
                    if (tgt == std::wstring::npos)
                        break;
                    if (!(tgt > 0 && p[tgt - 1] == L'/')) {
                        const size_t te = p.find(L"</w:t>", tgt + 1);
                        if (te == std::wstring::npos)
                            break;
                        b.text += unescape_xml(p.substr(tgt + 1, te - tgt - 1));
                        rp = te + 6;
                        continue;
                    }
                }
                rp = after;
            } else if (next == tab) {
                b.text += L"    ";
                rp = tab + 8;
            } else {
                b.text += L"\n";
                rp = br + 7;
            }
        }
        add_block(std::move(b));
        pos = close + 6;
    }
    return !out.blocks.empty();
}

bool parse_xlsx(const ZipArchive& zip, SheetData& out)
{
    out = {};
    const std::string wb_utf8 = zip_text(zip, "xl/workbook.xml");
    if (wb_utf8.empty())
        return false;
    const std::wstring wb = xml_to_wide(wb_utf8);
    std::wstring sheet_name = L"Sheet";
    std::wstring rel_id;
    size_t sh = 0;
    while ((sh = wb.find(L"<sheet", sh)) != std::wstring::npos) {
        const size_t after = sh + 6;
        if (after < wb.size() && (wb[after] == L' ' || wb[after] == L'>' || wb[after] == L'/')) {
            const size_t gt = wb.find(L'>', sh);
            if (gt != std::wstring::npos) {
                const std::wstring tag = wb.substr(sh, gt - sh + 1);
                sheet_name = tag_attr(tag, L"name");
                rel_id = tag_attr(tag, L"r:id");
            }
            break;
        }
        sh = after;
    }
    std::string target;
    if (!rel_id.empty())
        target = rels_target(zip, "xl/_rels/workbook.xml.rels", rel_id);
    std::string sheet_path = resolve_zip_target("xl", target.empty() ? "worksheets/sheet1.xml" : target);
    std::string sh_utf8 = zip_text(zip, sheet_path);
    if (sh_utf8.empty()) {
        sheet_path = "xl/worksheets/sheet1.xml";
        sh_utf8 = zip_text(zip, sheet_path);
    }
    if (sh_utf8.empty())
        return false;
    out.name = sheet_name.empty() ? L"Sheet" : sheet_name;
    // Shared strings
    std::vector<std::wstring> shared;
    const std::string ss_utf8 = zip_text(zip, "xl/sharedStrings.xml");
    if (!ss_utf8.empty()) {
        const std::wstring ss = xml_to_wide(ss_utf8);
        size_t sp = 0;
        while ((sp = ss.find(L"<si", sp)) != std::wstring::npos) {
            const size_t after = sp + 3;
            if (after < ss.size() && ss[after] != L' ' && ss[after] != L'>' && ss[after] != L'/') {
                sp = after;
                continue;
            }
            const size_t gt = ss.find(L'>', sp);
            if (gt == std::wstring::npos)
                break;
            if (gt > 0 && ss[gt - 1] == L'/') {
                shared.push_back(L"");
                sp = gt + 1;
                continue;
            }
            const size_t ce = ss.find(L"</si>", gt + 1);
            if (ce == std::wstring::npos)
                break;
            shared.push_back(collect_tag_texts(ss.substr(gt + 1, ce - gt - 1), L"t"));
            sp = ce + 5;
        }
    }
    const std::wstring sheet = xml_to_wide(sh_utf8);
    // Column widths (1-based min/max)
    std::map<int, double> widths;
    size_t cp = 0;
    while ((cp = sheet.find(L"<col ", cp)) != std::wstring::npos) {
        const size_t gt = sheet.find(L'>', cp);
        if (gt == std::wstring::npos)
            break;
        const std::wstring tag = sheet.substr(cp, gt - cp + 1);
        const int mn = std::max(1, attr_int(tag, L"min", 1));
        const int mx = std::min(256, std::max(mn, attr_int(tag, L"max", mn)));
        const double width = attr_double(tag, L"width", 8.43);
        for (int c = mn; c <= mx; ++c)
            widths[c] = width;
        cp = gt + 1;
    }
    const size_t sd = sheet.find(L"<sheetData");
    size_t rp = sd == std::wstring::npos ? 0 : sd;
    const size_t sd_end = sd == std::wstring::npos ? sheet.size() : sheet.find(L"</sheetData>", sd);
    if (sd_end == std::wstring::npos)
        rp = sheet.size();
    int row_seq = 0;
    while (rp < sd_end) {
        const size_t row = sheet.find(L"<row", rp);
        if (row == std::wstring::npos || row >= sd_end)
            break;
        const size_t row_gt = sheet.find(L'>', row);
        if (row_gt == std::wstring::npos || row_gt >= sd_end)
            break;
        const std::wstring row_tag = sheet.substr(row, row_gt - row + 1);
        const int rnum = attr_int(row_tag, L"r", ++row_seq);
        if (attr_int(row_tag, L"r", 0) != 0)
            row_seq = rnum;
        const size_t row_end = sheet.find(L"</row>", row_gt + 1);
        const size_t row_limit = (row_end == std::wstring::npos || row_end > sd_end) ? sd_end : row_end;
        size_t cpos = row_gt + 1;
        int col_seq = 0;
        while (cpos < row_limit) {
            const size_t c = sheet.find(L"<c", cpos);
            if (c == std::wstring::npos || c >= row_limit)
                break;
            const size_t after = c + 2;
            if (after >= sheet.size())
                break;
            if (sheet[after] != L' ' && sheet[after] != L'>' && sheet[after] != L'/') {
                cpos = after;
                continue;
            }
            const size_t cgt = sheet.find(L'>', c);
            if (cgt == std::wstring::npos || cgt >= row_limit)
                break;
            const std::wstring ctag = sheet.substr(c, cgt - c + 1);
            const std::wstring ref = tag_attr(ctag, L"r");
            int col = 0;
            for (wchar_t ch : ref) {
                if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')) {
                    const wchar_t u = static_cast<wchar_t>(towupper(ch));
                    col = col * 26 + (u - L'A' + 1);
                } else if (col > 0) {
                    break;
                }
            }
            ++col_seq;
            if (col <= 0)
                col = col_seq;
            if (cgt > 0 && sheet[cgt - 1] == L'/') {
                cpos = cgt + 1;
                continue;
            }
            const size_t ce = sheet.find(L"</c>", cgt + 1);
            if (ce == std::wstring::npos || ce > row_limit)
                break;
            const std::wstring content = sheet.substr(cgt + 1, ce - cgt - 1);
            const std::wstring type = tag_attr(ctag, L"t");
            std::wstring text;
            if (type == L"inlineStr") {
                text = collect_tag_texts(content, L"t");
            } else if (type == L"s") {
                const std::wstring v = find_tag_text(content, L"v");
                wchar_t* tail = nullptr;
                const long idx = v.empty() ? -1 : wcstol(v.c_str(), &tail, 10);
                if (idx >= 0 && static_cast<size_t>(idx) < shared.size())
                    text = shared[static_cast<size_t>(idx)];
            } else if (type == L"b") {
                const std::wstring v = find_tag_text(content, L"v");
                text = (v == L"1") ? L"TRUE" : (v == L"0" ? L"FALSE" : v);
            } else {
                text = find_tag_text(content, L"v");
            }
            if (!text.empty()) {
                // Keep preview bounded (first 100 rows x 64 cols).
                if (rnum >= 1 && rnum <= 100 && col >= 1 && col <= 64) {
                    out.cells[rnum][col].text = text;
                    out.max_row = std::max(out.max_row, rnum);
                    out.max_col = std::max(out.max_col, col);
                }
            }
            cpos = ce + 4;
        }
        rp = row_limit + 6;
    }
    if (out.max_row == 0) {
        // Empty worksheet still yields a valid preview shell.
        out.max_row = 0;
        out.max_col = 0;
    }
    out.col_widths.assign(static_cast<size_t>(std::max(1, out.max_col)), 8.43);
    for (int c = 1; c <= out.max_col; ++c) {
        const auto it = widths.find(c);
        if (it != widths.end())
            out.col_widths[static_cast<size_t>(c - 1)] = std::clamp(it->second, 4.0, 40.0);
    }
    std::wstring plain;
    for (const auto& r : out.cells) {
        for (const auto& c : r.second) {
            if (!plain.empty())
                plain += L"\t";
            plain += c.second.text;
        }
        plain += L"\n";
    }
    out.plain_text = plain;
    return true;
}

bool parse_pptx(const ZipArchive& zip, SlideData& out)
{
    out = {};
    const std::string pres_utf8 = zip_text(zip, "ppt/presentation.xml");
    if (pres_utf8.empty())
        return false;
    const std::wstring pres = xml_to_wide(pres_utf8);
    const size_t sz = pres.find(L"<p:sldSz");
    if (sz != std::wstring::npos) {
        const size_t gt = pres.find(L'>', sz);
        if (gt != std::wstring::npos) {
            const std::wstring tag = pres.substr(sz, gt - sz + 1);
            const double cx = attr_double(tag, L"cx", 0);
            const double cy = attr_double(tag, L"cy", 0);
            if (cx > 0 && cy > 0) {
                out.width_emu = cx;
                out.height_emu = cy;
            }
        }
    }
    std::wstring rel_id;
    size_t sid = 0;
    while ((sid = pres.find(L"<p:sldId", sid)) != std::wstring::npos) {
        const size_t after = sid + 9;
        if (after < pres.size() && (pres[after] == L' ' || pres[after] == L'>' || pres[after] == L'/')) {
            const size_t gt = pres.find(L'>', sid);
            if (gt != std::wstring::npos)
                rel_id = tag_attr(pres.substr(sid, gt - sid + 1), L"r:id");
            break;
        }
        sid = after;
    }
    std::string target;
    if (!rel_id.empty())
        target = rels_target(zip, "ppt/_rels/presentation.xml.rels", rel_id);
    const std::string slide_path = resolve_zip_target("ppt", target.empty() ? "slides/slide1.xml" : target);
    std::string slide_utf8 = zip_text(zip, slide_path);
    if (slide_utf8.empty())
        slide_utf8 = zip_text(zip, "ppt/slides/slide1.xml");
    if (slide_utf8.empty())
        return false;
    const std::wstring slide = xml_to_wide(slide_utf8);
    size_t p = 0;
    while (p < slide.size()) {
        const size_t sp = slide.find(L"<p:sp", p);
        if (sp == std::wstring::npos)
            break;
        const size_t after = sp + 5;
        if (after >= slide.size())
            break;
        if (slide[after] != L' ' && slide[after] != L'>' && slide[after] != L'/') {
            p = after;
            continue;
        }
        const size_t gt = slide.find(L'>', sp);
        if (gt == std::wstring::npos)
            break;
        if (gt > 0 && slide[gt - 1] == L'/') {
            p = gt + 1;
            continue;
        }
        const size_t ce = slide.find(L"</p:sp>", gt + 1);
        if (ce == std::wstring::npos)
            break;
        const std::wstring block = slide.substr(gt + 1, ce - gt - 1);
        SlideShape sh;
        const size_t off = block.find(L"<a:off");
        if (off != std::wstring::npos) {
            const size_t ogt = block.find(L'>', off);
            if (ogt != std::wstring::npos) {
                const std::wstring tag = block.substr(off, ogt - off + 1);
                sh.x = attr_double(tag, L"x", 0);
                sh.y = attr_double(tag, L"y", 0);
            }
        }
        const size_t ext = block.find(L"<a:ext");
        if (ext != std::wstring::npos) {
            const size_t egt = block.find(L'>', ext);
            if (egt != std::wstring::npos) {
                const std::wstring tag = block.substr(ext, egt - ext + 1);
                sh.cx = attr_double(tag, L"cx", 0);
                sh.cy = attr_double(tag, L"cy", 0);
            }
        }
        // Fill color: first srgbClr in spPr before txBody.
        const size_t tx = block.find(L"<p:txBody");
        const std::wstring props = tx == std::wstring::npos ? block : block.substr(0, tx);
        const size_t fill = props.find(L"<a:srgbClr");
        if (fill != std::wstring::npos) {
            const size_t fgt = props.find(L'>', fill);
            const size_t fend = props.find(L'/', fill);
            const size_t fclose = fgt == std::wstring::npos ? std::wstring::npos : (fend != std::wstring::npos && fend < fgt ? fend : fgt);
            (void)fclose;
            const std::wstring tag = fgt == std::wstring::npos ? props.substr(fill, fend == std::wstring::npos ? props.size() - fill : fend - fill)
                                                               : props.substr(fill, fgt - fill + 1);
            const std::wstring val = tag_attr(tag, L"val");
            if (val.size() == 6) {
                sh.has_fill = true;
                sh.fill_rgb = parse_hex_rgb(val);
            }
        }
        if (tx != std::wstring::npos) {
            const std::wstring body = block.substr(tx);
            std::wstring text;
            const size_t ts = body.find(L"<a:t");
            (void)ts;
            text = collect_tag_texts(body, L"a:t");
            if (!text.empty()) {
                sh.has_text = true;
                sh.text = text;
                const size_t rpr = body.find(L"<a:rPr");
                if (rpr != std::wstring::npos) {
                    const size_t rgt = body.find(L'>', rpr);
                    if (rgt != std::wstring::npos) {
                        const std::wstring rtag = body.substr(rpr, rgt - rpr + 1);
                        const int sz100 = attr_int(rtag, L"sz", 1800);
                        sh.font_pt = std::max(6.0, sz100 / 100.0);
                        sh.bold = attr_int(rtag, L"b", 0) != 0;
                        const size_t after_rgt = body.find(L"</a:rPr>", rgt + 1);
                        const size_t col = body.find(L"<a:srgbClr", rgt + 1);
                        if (col != std::wstring::npos && (after_rgt == std::wstring::npos || col < after_rgt)) {
                            const size_t cgt = body.find(L'>', col);
                            if (cgt != std::wstring::npos) {
                                const std::wstring ctag = body.substr(col, cgt - col + 1);
                                const std::wstring cval = tag_attr(ctag, L"val");
                                if (cval.size() == 6) {
                                    sh.has_text_color = true;
                                    sh.text_rgb = parse_hex_rgb(cval);
                                }
                            }
                        }
                    }
                }
            }
        }
        if (sh.cx > 0 && sh.cy > 0 && (sh.has_fill || sh.has_text)) {
            if (sh.has_text) {
                if (!out.plain_text.empty())
                    out.plain_text += L"\n";
                out.plain_text += sh.text;
            }
            out.shapes.push_back(std::move(sh));
        }
        p = ce + 7;
    }
    return !out.shapes.empty();
}

}  // namespace core
