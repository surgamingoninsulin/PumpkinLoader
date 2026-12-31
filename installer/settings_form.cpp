// Visual settings editor for mod .ini / .json files (see settings_form.h).
#include "settings_form.h"

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "nlohmann/json.hpp"

// ---------------------------------------------------------------- text helpers
static std::wstring W(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::string U(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static bool Space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static std::string TrimA(const std::string& s) {
    size_t a = 0, z = s.size();
    while (a < z && Space(s[a])) ++a;
    while (z > a && Space(s[z - 1])) --z;
    return s.substr(a, z - a);
}
static std::wstring TrimW(const std::wstring& s) {
    size_t a = 0, z = s.size();
    while (a < z && iswspace(s[a])) ++a;
    while (z > a && iswspace(s[z - 1])) --z;
    return s.substr(a, z - a);
}
static std::string Lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static std::wstring Join(const std::vector<std::wstring>& v) {
    std::wstring o;
    for (auto& s : v) o += (o.empty() ? L"" : L"\r\n") + s;
    return o;
}
static bool IsNumber(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}
static bool StartsWithI(const std::string& s, const char* p) {
    return Lower(s).rfind(Lower(p), 0) == 0;
}

// A comment line's text without its marker ("; ", "# ", "// ").
static std::string CommentText(const std::string& line, size_t markerLen) {
    std::string c = line.substr(markerLen);
    if (!c.empty() && c[0] == ' ') c.erase(0, 1);
    while (!c.empty() && Space(c.back())) c.pop_back();
    return c;
}

// Ini values: true/false, yes/no, on/off are checkboxes; 0/1 too when the name or comment says so.
static void DetectIniKind(CfgField& f, const std::string& v, const std::string& key, const std::string& hint) {
    std::string l = Lower(v);
    static const char* pairs[][2] = {{"true", "false"}, {"yes", "no"}, {"on", "off"}};
    for (auto& p : pairs)
        if (l == p[0] || l == p[1]) {
            bool upper = !v.empty() && isupper((unsigned char)v[0]);
            f.kind = CfgField::Bool;
            f.yes = p[0];
            f.no = p[1];
            if (upper) { f.yes[0] = (char)toupper(f.yes[0]); f.no[0] = (char)toupper(f.no[0]); }
            f.value = l == p[0] ? L"1" : L"0";
            return;
        }
    if (l == "0" || l == "1") {
        static const char* prefixes[] = {"invert", "enable", "disable", "show", "hide", "use", "allow", "auto", "is", "can", "lock", "toggle"};
        bool boolish = hint.find("1 =") != std::string::npos || hint.find("1=") != std::string::npos;
        for (auto p : prefixes) boolish = boolish || StartsWithI(key, p);
        if (boolish) {
            f.kind = CfgField::Bool;
            f.yes = "1";
            f.no = "0";
            f.value = W(l);
            return;
        }
    }
    if (l.size() > 2 && l[0] == '0' && l[1] == 'x' && l.size() <= 4 &&
        std::all_of(l.begin() + 2, l.end(), [](char c) { return isxdigit((unsigned char)c) != 0; })) {
        f.kind = CfgField::Key;  // a Windows virtual-key code, like 0x56 (V)
        f.value = std::to_wstring(std::strtol(l.c_str() + 2, nullptr, 16));
        return;
    }
    f.kind = IsNumber(v) ? CfgField::Number : CfgField::Text;
    f.value = W(v);
}

// "V          - first person on/off" -> "first person on/off": the key name goes stale once it changes.
static std::string KeyHint(const std::string& h) {
    size_t d = h.find(" - ");
    if (d != std::string::npos) return TrimA(h.substr(d + 3));
    return h.size() <= 12 ? "" : h;
}

// ---------------------------------------------------------------- ConfigDoc: .ini
bool ConfigDoc::ParseIni() {
    std::vector<std::wstring> pending;  // comment lines right above the next section / key
    bool seen = false;                  // a section or key came already (comments before = intro)
    std::string section;
    for (size_t pos = 0; pos <= text.size();) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        size_t a = pos, z = eol;
        while (a < z && Space(text[a])) ++a;
        while (z > a && Space(text[z - 1])) --z;
        std::string line = text.substr(a, z - a);
        auto takeDesc = [&] {
            std::wstring d = Join(pending);
            pending.clear();
            if (!seen) { intro = d; d.clear(); }
            seen = true;
            return d;
        };
        if (line.empty()) {
            if (!seen && !pending.empty()) { intro = Join(pending); pending.clear(); seen = true; }
            pending.clear();
        } else if (line[0] == ';' || line[0] == '#') {
            pending.push_back(W(CommentText(line, 1)));
        } else if (line[0] == '[') {
            size_t close = line.find(']');
            CfgField f;
            f.kind = CfgField::Header;
            section = TrimA(line.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            f.label = W(section);
            f.desc = takeDesc();
            fields.push_back(f);
        } else if (size_t eq = line.find('='); eq != std::string::npos) {
            size_t v0 = a + eq + 1, cs = z;
            for (size_t i = v0; i < z; ++i)  // inline comment: ; or # at the start or after a space
                if ((text[i] == ';' || text[i] == '#') && (i == v0 || Space(text[i - 1]))) { cs = i; break; }
            size_t vb = v0, ve = cs;
            while (vb < ve && Space(text[vb])) ++vb;
            while (ve > vb && Space(text[ve - 1])) --ve;
            CfgField f;
            std::string key = TrimA(line.substr(0, eq));
            std::string hint = cs < z ? CommentText(text.substr(cs, z - cs), 1) : "";
            f.label = W(key);
            f.desc = takeDesc();
            f.b = vb;
            f.e = ve;
            DetectIniKind(f, text.substr(vb, ve - vb), key, hint);
            f.hint = W(f.kind == CfgField::Key ? KeyHint(hint) : hint);
            fields.push_back(f);
        } else {
            pending.clear();
        }
        if (eol >= text.size()) break;
        pos = eol + 1;
    }
    return true;
}

// ---------------------------------------------------------------- ConfigDoc: .json (comments allowed)
namespace {
struct JsonReader {
    const std::string& t;
    size_t i = 0;
    std::wstring err;
    std::wstring* intro;

    explicit JsonReader(const std::string& text, std::wstring* introOut) : t(text), intro(introOut) {}

    bool Fail(const wchar_t* what) {
        size_t line = 1 + std::count(t.begin(), t.begin() + (std::min)(i, t.size()), '\n');
        err = std::wstring(what) + L" (line " + std::to_wstring(line) + L")";
        return false;
    }
    void Skip() {
        while (i < t.size()) {
            if (Space(t[i])) { ++i; continue; }
            if (t.compare(i, 2, "//") == 0) { while (i < t.size() && t[i] != '\n') ++i; continue; }
            if (t.compare(i, 2, "/*") == 0) {
                size_t e = t.find("*/", i + 2);
                i = e == std::string::npos ? t.size() : e + 2;
                continue;
            }
            break;
        }
    }
    // The // comment lines directly above the line at pos (stops at a blank or other line).
    std::wstring CommentsAbove(size_t pos) const {
        size_t ls = t.rfind('\n', pos == 0 ? 0 : pos - 1);
        ls = ls == std::string::npos ? 0 : ls + 1;
        std::vector<std::wstring> out;
        while (ls > 0) {
            size_t pe = ls - 1;  // the '\n' ending the previous line
            size_t ps = pe == 0 ? 0 : t.rfind('\n', pe - 1);
            ps = ps == std::string::npos ? 0 : ps + 1;
            std::string line = TrimA(t.substr(ps, pe - ps));
            if (line.rfind("//", 0) != 0) break;
            out.insert(out.begin(), W(CommentText(line, 2)));
            ls = ps;
        }
        return Join(out);
    }
    // A // comment after pos on the same line (after the value and its comma).
    std::wstring CommentAfter(size_t pos) const {
        size_t j = pos;
        while (j < t.size() && (t[j] == ' ' || t[j] == '\t' || t[j] == ',')) ++j;
        if (t.compare(j, 2, "//") != 0) return L"";
        size_t e = t.find('\n', j);
        return W(CommentText(t.substr(j, (e == std::string::npos ? t.size() : e) - j), 2));
    }
    bool String(std::string& out) {
        size_t b = i++;
        while (i < t.size() && t[i] != '"') i += t[i] == '\\' ? 2 : 1;
        if (i >= t.size()) return Fail(L"a text value has no closing quote");
        ++i;
        auto j = nlohmann::json::parse(t.substr(b, i - b), nullptr, false);
        if (!j.is_string()) return Fail(L"bad text value");
        out = j.get<std::string>();
        return true;
    }
    // One value; its rows are appended to out.
    //   section     heading path ("Xp", "Changes > 1")
    //   memberStart where this member starts (its "name", or the value for list items): removed with it
    //   parentOpen  position of the { or [ around it (npos for the file's top level object)
    //   depth       indent level of its rows
    bool Value(std::vector<CfgField>& out, const std::wstring& label, const std::wstring& section, size_t memberStart,
               size_t parentOpen, int depth) {
        Skip();
        if (i >= t.size()) return Fail(L"the file ends too early");
        if (depth > 32) return Fail(L"too deeply nested");
        const bool top = parentOpen == std::string::npos;
        char c = t[i];
        size_t vb = i;
        CfgField f;
        f.json = true;
        f.label = label;
        f.depth = depth;
        f.ms = memberStart;
        f.pco = parentOpen;
        f.removable = !top;
        f.desc = top ? L"" : CommentsAbove(memberStart);
        if (c == '{') {
            size_t open = i++;
            const int inner = top ? 0 : depth + 1;
            std::vector<CfgField> own, subs;  // own values first, then groups
            CfgField add;
            add.kind = CfgField::Add;
            add.json = true;
            add.depth = inner;
            add.co = open;
            add.label = L"+ Add setting";
            int members = 0;
            for (;;) {
                Skip();
                if (i >= t.size()) return Fail(L"a { has no closing }");
                if (t[i] == '}') break;
                if (t[i] != '"') return Fail(L"expected a \"name\"");
                size_t kp = i;
                std::string key;
                if (!String(key)) return false;
                if (top && members == 0 && intro) {  // comments at the top, before a blank line
                    std::string head = t.substr(open + 1, kp - open - 1);
                    size_t blank = std::string::npos;
                    for (size_t p = head.find('\n'); p != std::string::npos; p = head.find('\n', p + 1)) {
                        size_t q = head.find('\n', p + 1);
                        if (q != std::string::npos && TrimA(head.substr(p + 1, q - p - 1)).empty()) blank = q;
                    }
                    if (blank != std::string::npos) {
                        std::vector<std::wstring> lines;
                        size_t s = 0;
                        for (size_t e; (e = head.find('\n', s)) != std::string::npos && s < blank; s = e + 1) {
                            std::string l = TrimA(head.substr(s, e - s));
                            if (l.rfind("//", 0) == 0) lines.push_back(W(CommentText(l, 2)));
                            else if (l.empty() && !lines.empty()) lines.push_back(L"");
                        }
                        while (!lines.empty() && lines.back().empty()) lines.pop_back();
                        *intro = Join(lines);
                    }
                }
                Skip();
                if (i >= t.size() || t[i] != ':') return Fail(L"expected a : after a name");
                ++i;
                Skip();
                std::wstring name = W(key);
                std::wstring sub = section.empty() ? name : section + L"  \u203A  " + name;
                size_t valStart = i;
                std::vector<CfgField> rows;
                if (!Value(rows, name, sub, kp, open, inner)) return false;
                auto& dst = !rows.empty() && rows.front().kind == CfgField::Header ? subs : own;
                dst.insert(dst.end(), rows.begin(), rows.end());
                add.lastMs = kp;
                add.lastMe = i;
                add.keys.push_back(name);
                if (t[valStart] == '{') {  // a group: "+ Add setting" can copy the last one
                    add.cloneB = valStart;
                    add.cloneE = i;
                    add.cloneName = name;
                }
                ++members;
                Skip();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == '}') break;
                return Fail(L"expected , or }");
            }
            add.cc = i++;  // the closing }
            if (!top) {
                CfgField h = f;
                h.kind = CfgField::Header;
                h.label = section;
                h.b = vb;
                h.e = h.me = i;
                out.push_back(h);
            }
            out.insert(out.end(), own.begin(), own.end());
            out.insert(out.end(), subs.begin(), subs.end());
            out.push_back(add);
            return true;
        }
        if (c == '[') {
            size_t open = i++;
            std::vector<CfgField> items;  // rows of every item
            std::vector<CfgField> simpleItems;
            bool allSimple = true, allGroups = true, anyString = false;
            int n = 0;
            CfgField add;
            add.kind = CfgField::Add;
            add.json = true;
            add.addToArray = true;
            add.depth = depth + 1;
            add.co = open;
            add.label = L"+ Add item";
            for (;;) {
                Skip();
                if (i >= t.size()) return Fail(L"a [ has no closing ]");
                if (t[i] == ']') break;
                size_t es = i;
                if (t[i] == '{') allSimple = false;
                else allGroups = false;
                if (t[i] == '[') allSimple = false;
                if (t[i] == '"') anyString = true;
                std::wstring itemName = section + L"  \u203A  " + std::to_wstring(++n);
                std::vector<CfgField> rows;
                if (!Value(rows, itemName, itemName, es, open, depth + 1)) return false;
                if (t[es] != '{' && t[es] != '[' && !rows.empty()) simpleItems.push_back(rows.front());
                items.insert(items.end(), rows.begin(), rows.end());
                add.lastMs = es;
                add.lastMe = i;
                Skip();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == ']') break;
                return Fail(L"expected , or ]");
            }
            add.cc = i++;  // the closing ]
            f.b = vb;
            f.e = f.me = i;
            f.hint = CommentAfter(i);
            if (n == 0 || allSimple) {  // one field: items separated by commas
                f.kind = CfgField::List;
                f.listOfStrings = anyString || n == 0;
                for (auto& it : simpleItems)
                    f.value += (f.value.empty() ? L"" : L", ") + (it.kind == CfgField::Bool ? (it.value == L"1" ? L"true" : L"false") : it.value);
                out.push_back(f);
            } else if (allGroups) {  // a list of groups: every item is its own group, "+ Add item" copies the last
                CfgField h = f;
                h.kind = CfgField::Header;
                h.label = section;
                out.push_back(h);
                out.insert(out.end(), items.begin(), items.end());
                out.push_back(add);
            } else {
                f.kind = CfgField::ReadOnly;
                f.value = L"A mixed list. Use Open File to edit it.";
                out.push_back(f);
            }
            return true;
        }
        f.b = i;
        if (c == '"') {
            std::string s;
            if (!String(s)) return false;
            f.kind = CfgField::Text;
            f.value = W(s);
        } else if (t.compare(i, 4, "true") == 0 || t.compare(i, 5, "false") == 0) {
            f.kind = CfgField::Bool;
            f.value = t[i] == 't' ? L"1" : L"0";
            i += t[i] == 't' ? 4 : 5;
        } else if (t.compare(i, 4, "null") == 0) {
            f.kind = CfgField::ReadOnly;
            f.value = L"(empty)";
            i += 4;
        } else if (c == '-' || isdigit((unsigned char)c)) {
            while (i < t.size() && (isdigit((unsigned char)t[i]) || strchr("+-.eE", t[i]))) ++i;
            f.kind = CfgField::Number;
            f.value = W(t.substr(f.b, i - f.b));
        } else {
            return Fail(L"unexpected character");
        }
        f.e = f.me = i;
        f.hint = CommentAfter(i);
        out.push_back(f);
        return true;
    }
};
}  // namespace

bool ConfigDoc::ParseJson(std::wstring& err) {
    JsonReader r(text, &intro);
    r.Skip();
    if (r.i >= text.size() || text[r.i] != '{') { err = L"the file does not start with {"; return false; }
    if (!r.Value(fields, L"", L"", 0, std::string::npos, 0)) { err = r.err; return false; }
    return true;
}

// ---------------------------------------------------------------- ConfigDoc: adding and removing (JSON)
// The text is edited in place, so comments and layout around the change stay as they were.
namespace {
size_t LineStart(const std::string& t, size_t pos) {
    size_t p = pos == 0 ? std::string::npos : t.rfind('\n', pos - 1);
    return p == std::string::npos ? 0 : p + 1;
}
size_t LineEnd(const std::string& t, size_t pos) {  // the '\n' (or '\r' of "\r\n") ending pos's line, or the end
    size_t p = t.find('\n', pos);
    if (p == std::string::npos) return t.size();
    return p > 0 && t[p - 1] == '\r' ? p - 1 : p;
}
std::string IndentOf(const std::string& t, size_t pos) {
    size_t s = LineStart(t, pos), e = s;
    while (e < t.size() && (t[e] == ' ' || t[e] == '\t')) ++e;
    return t.substr(s, e - s);
}
// Skips spaces, line breaks and comments from pos.
size_t SkipBlank(const std::string& t, size_t pos) {
    while (pos < t.size()) {
        if (Space(t[pos])) { ++pos; continue; }
        if (t.compare(pos, 2, "//") == 0) { pos = LineEnd(t, pos); continue; }
        if (t.compare(pos, 2, "/*") == 0) {
            size_t e = t.find("*/", pos + 2);
            pos = e == std::string::npos ? t.size() : e + 2;
            continue;
        }
        break;
    }
    return pos;
}
// Position of the last character in [from, to) that is not blank or a comment (strings skipped whole).
size_t LastToken(const std::string& t, size_t from, size_t to) {
    size_t last = std::string::npos;
    for (size_t p = from; p < to;) {
        size_t q = SkipBlank(t, p);
        if (q >= to) break;
        if (t[q] == '"') {
            size_t e = q + 1;
            while (e < t.size() && t[e] != '"') e += t[e] == '\\' ? 2 : 1;
            last = (std::min)(e, to - 1);
            p = e + 1;
        } else {
            last = q;
            p = q + 1;
        }
    }
    return last;
}
}  // namespace

std::string ConfigDoc::NewLine() const { return text.find("\r\n") != std::string::npos ? "\r\n" : "\n"; }

// Puts entry ("name": value, or a list item) at the end of the { } or [ ] that add row a belongs to.
bool ConfigDoc::Insert(const CfgField& a, const std::string& entry, std::wstring& err) {
    std::string t = text;
    const std::string nl = NewLine();
    if (a.lastMe != std::string::npos) {
        size_t le = LineEnd(t, a.lastMe);
        if (a.cc < le) {  // all on one line: { "a": 1 }
            t.insert(a.lastMe, ", " + entry);
        } else {           // after the last entry's line (and its // comment), with the same indent
            t.insert(le, nl + IndentOf(t, a.lastMs) + entry);
            t.insert(a.lastMe, ",");
        }
    } else {
        std::string ind = IndentOf(t, a.co), child = ind + "  ";
        bool oneLine = LineEnd(t, a.co) > a.cc;  // {} or []
        t.insert(a.co + 1, nl + child + entry + (oneLine ? nl + ind : std::string()));
    }
    const std::string before = text;
    std::wstring perr;
    if (!Parse(t, json, perr)) { err = L"the change could not be made: " + perr; Parse(before, json, perr); return false; }
    return true;
}

bool ConfigDoc::AddSetting(size_t k, const std::wstring& name, int type, std::wstring& err) {
    if (k >= fields.size() || fields[k].kind != CfgField::Add) return false;
    const CfgField a = fields[k];
    std::wstring n = TrimW(name);
    if (n.empty()) { err = L"type a name first"; return false; }
    if (std::find(a.keys.begin(), a.keys.end(), n) != a.keys.end()) { err = L"\"" + n + L"\" is already in this group"; return false; }
    static const char* values[] = {"\"\"", "0", "false", "[]", "{}"};
    std::string value = type >= 0 && type < 5 ? values[type] : text.substr(a.cloneB, a.cloneE - a.cloneB);  // 5 = copy of the last group
    if (type >= 5 && a.cloneB == std::string::npos) return false;
    return Insert(a, nlohmann::json(U(n)).dump() + ": " + value, err);
}

bool ConfigDoc::AddItem(size_t k, std::wstring& err) {
    if (k >= fields.size() || fields[k].kind != CfgField::Add || fields[k].lastMs == std::string::npos) return false;
    const CfgField a = fields[k];
    return Insert(a, text.substr(a.lastMs, a.lastMe - a.lastMs), err);  // a copy of the last item
}

bool ConfigDoc::Remove(size_t k, std::wstring& err) {
    if (k >= fields.size() || !fields[k].removable) return false;
    const CfgField& f = fields[k];
    std::string t = text;
    size_t b = f.ms, e = f.me, commaBefore = std::string::npos;
    size_t next = SkipBlank(t, e);
    if (next < t.size() && t[next] == ',') e = next + 1;  // "a": 1,   -> remove its comma too
    else {                                                // the last one: remove the comma before it
        size_t p = LastToken(t, f.pco + 1, b);
        if (p != std::string::npos && t[p] == ',') commaBefore = p;
    }
    // On its own line(s)? Then remove the whole lines, its // comment and the comment lines above it.
    size_t ls = LineStart(t, b);
    bool blankBefore = TrimA(t.substr(ls, b - ls)).empty();
    size_t j = e;
    while (j < t.size() && (t[j] == ' ' || t[j] == '\t')) ++j;
    if (t.compare(j, 2, "//") == 0) j = LineEnd(t, j);
    bool endOfLine = j >= t.size() || t[j] == '\n' || t[j] == '\r';
    if (blankBefore && endOfLine) {
        b = ls;
        size_t nlPos = t.find('\n', j);
        e = nlPos == std::string::npos ? t.size() : nlPos + 1;
        while (b > 0) {
            size_t pls = LineStart(t, b - 1);
            if (TrimA(t.substr(pls, b - pls)).rfind("//", 0) != 0) break;
            b = pls;
        }
        if (commaBefore != std::string::npos && commaBefore >= b) commaBefore = std::string::npos;
    }
    t.erase(b, e - b);
    if (commaBefore != std::string::npos) t.erase(commaBefore, 1);
    const std::string before = text;
    std::wstring perr;
    if (!Parse(t, json, perr)) { err = L"the change could not be made: " + perr; Parse(before, json, perr); return false; }
    return true;
}

bool ConfigDoc::Parse(const std::string& t, bool isJson, std::wstring& err) {
    text = t;
    json = isJson;
    fields.clear();
    intro.clear();
    return json ? ParseJson(err) : ParseIni();
}

bool ConfigDoc::Compose(std::string& out, std::wstring& err, size_t& bad) const {
    out = text;
    std::vector<size_t> order;
    for (size_t k = 0; k < fields.size(); ++k)
        if (fields[k].kind != CfgField::Header && fields[k].kind != CfgField::ReadOnly && fields[k].kind != CfgField::Add) order.push_back(k);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return fields[a].b > fields[b].b; });  // back to front
    for (size_t k : order) {
        const CfgField& f = fields[k];
        std::string rep, v = TrimA(U(f.value));
        auto fail = [&](const std::wstring& why) {
            err = f.label + L": " + why;
            bad = k;
            return false;
        };
        switch (f.kind) {
        case CfgField::Bool: rep = f.value == L"1" ? f.yes : f.no; break;
        case CfgField::Key: {
            char b[16];
            sprintf_s(b, "0x%02X", (unsigned)std::wcstol(f.value.c_str(), nullptr, 10));
            rep = b;
            break;
        }
        case CfgField::Number:
            if (!IsNumber(v)) return fail(L"must be a number, like 2 or 1.5");
            if (f.json && !nlohmann::json::parse(v, nullptr, false).is_number()) return fail(L"must be a number, like 2 or 1.5");
            rep = v;
            break;
        case CfgField::Text:
            if (f.json) rep = nlohmann::json(U(f.value)).dump();
            else {
                if (v.find('\n') != std::string::npos) return fail(L"must be one line");
                rep = v;
            }
            break;
        case CfgField::List: {
            std::vector<std::string> parts;
            for (size_t s = 0;;) {
                size_t c = v.find(',', s);
                std::string p = TrimA(v.substr(s, c == std::string::npos ? std::string::npos : c - s));
                if (!p.empty()) parts.push_back(p);
                if (c == std::string::npos) break;
                s = c + 1;
            }
            rep = "[";
            for (size_t p = 0; p < parts.size(); ++p) {
                std::string item = parts[p];
                if (f.listOfStrings) item = nlohmann::json(item).dump();
                else if (nlohmann::json::parse(item, nullptr, false).is_discarded()) return fail(L"every item must be a number, true or false");
                rep += (p ? ", " : "") + item;
            }
            rep += "]";
            if (rep == "[" + std::string("]") && f.e - f.b > 2 && TrimA(text.substr(f.b + 1, f.e - f.b - 2)).empty()) rep = text.substr(f.b, f.e - f.b);
            break;
        }
        default: continue;
        }
        if (text.compare(f.b, f.e - f.b, rep) != 0) out.replace(f.b, f.e - f.b, rep);
    }
    if (json && nlohmann::json::parse(out, nullptr, false, true).is_discarded()) {
        err = L"the result is not valid JSON, so nothing was saved";
        bad = (size_t)-1;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- key names
std::wstring VkName(int vk) {
    switch (vk) {
    case 0: return L"Off";
    case VK_LBUTTON: return L"Left mouse";
    case VK_RBUTTON: return L"Right mouse";
    case VK_MBUTTON: return L"Middle mouse";
    case VK_XBUTTON1: return L"Mouse 4";
    case VK_XBUTTON2: return L"Mouse 5";
    case VK_LSHIFT: return L"Left Shift";
    case VK_RSHIFT: return L"Right Shift";
    case VK_LCONTROL: return L"Left Ctrl";
    case VK_RCONTROL: return L"Right Ctrl";
    case VK_LMENU: return L"Left Alt";
    case VK_RMENU: return L"Right Alt";
    case VK_SPACE: return L"Space";
    }
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::wstring(1, (wchar_t)vk);
    UINT scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    static const int ext[] = {VK_INSERT, VK_DELETE, VK_HOME, VK_END, VK_PRIOR, VK_NEXT, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_DIVIDE, VK_NUMLOCK};
    LONG lp = (LONG)(scan << 16);
    if (std::find(std::begin(ext), std::end(ext), vk) != std::end(ext)) lp |= 1 << 24;
    wchar_t name[64] = L"";
    if (scan && GetKeyNameTextW(lp, name, 64) > 0) return name;
    wchar_t b[16];
    swprintf_s(b, L"Key 0x%02X", vk);
    return b;
}

// ---------------------------------------------------------------- SettingsForm
static const wchar_t* kFormClass = L"PumpkinLoaderSettingsForm";
static WNDPROC g_buttonProc = nullptr;  // the normal BUTTON window procedure (key buttons are subclassed)
enum { kAddName = 900, kAddType, kAddOk, kAddCancel, kId = 1000, kRemove = 30000, kTagHead = 1, kTagSoft = 2 };
constexpr UINT WM_FORM_ACTION = WM_APP + 40;  // buttons act after their click finishes (the form is rebuilt)
enum { kActAdd = 1, kActRemove, kActFinish, kActCancel };

bool SettingsForm::Create(HWND parent, HINSTANCE inst) {
    inst_ = inst;
    WNDCLASSEXW wc{sizeof(wc)};
    if (!GetClassInfoExW(inst, kFormClass, &wc)) {
        wc = {sizeof(wc)};
        wc.lpfnWndProc = Proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kFormClass;
        RegisterClassExW(&wc);
    }
    bg_ = CreateSolidBrush(RGB(255, 250, 238));
    edit_ = CreateSolidBrush(RGB(255, 255, 252));
    ro_ = CreateSolidBrush(RGB(236, 226, 212));
    hwnd_ = CreateWindowExW(WS_EX_CONTROLPARENT, kFormClass, L"", WS_CHILD | WS_VSCROLL | WS_CLIPCHILDREN, 0, 0, 10, 10, parent,
                            nullptr, inst, this);
    return hwnd_ != nullptr;
}

void SettingsForm::MakeFonts() {
    if (std::fabs(fontScale_ - scale_) < 0.01f && font_) return;
    fontScale_ = scale_;
    auto make = [&](HFONT& f, int px, int weight) {
        if (f) DeleteObject(f);
        f = CreateFontW(-(int)std::lround(px * scale_), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                        L"Segoe UI");
    };
    make(font_, 15, FW_NORMAL);
    make(small_, 13, FW_NORMAL);
    make(head_, 19, FW_SEMIBOLD);
    make(sub_, 16, FW_SEMIBOLD);
}

void SettingsForm::SetBounds(const RECT& r, float scale) {
    scale_ = scale;
    bool fontsChanged = std::fabs(fontScale_ - scale_) >= 0.01f;
    MakeFonts();
    MoveWindow(hwnd_, r.left, r.top, r.right - r.left, r.bottom - r.top, TRUE);
    if (fontsChanged) Build();  // controls get the new fonts
    else Layout();
}

void SettingsForm::Show(bool on) {
    StopCapture(false);
    ShowWindow(hwnd_, on ? SW_SHOW : SW_HIDE);
}

void SettingsForm::Clear() {
    capture_ = -1;
    for (HWND c = GetWindow(hwnd_, GW_CHILD); c;) {
        HWND next = GetWindow(c, GW_HWNDNEXT);
        DestroyWindow(c);
        c = next;
    }
    introW_ = addName_ = addType_ = addOk_ = addCancel_ = nullptr;
    for (auto& f : doc_.fields) f.ctl = f.lbl = f.hintW = f.descW = f.rm = nullptr;
}

bool SettingsForm::Load(const std::wstring& path, std::wstring& err) {
    path_ = path;
    std::ifstream in(path, std::ios::binary);
    std::string t((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    bom_ = t.size() >= 3 && (uint8_t)t[0] == 0xEF && (uint8_t)t[1] == 0xBB && (uint8_t)t[2] == 0xBF;
    if (bom_) t.erase(0, 3);
    size_t dot = path.find_last_of(L'.');
    bool json = dot != std::wstring::npos && _wcsicmp(path.c_str() + dot, L".json") == 0;
    Clear();
    doc_ = ConfigDoc();
    std::wstring perr;
    bool ok = in.good() || in.eof();
    if (!ok) perr = L"the file could not be opened";
    else ok = doc_.Parse(t, json, perr);
    if (!ok) {
        doc_.fields.clear();
        doc_.intro.clear();
        CfgField f;
        f.kind = CfgField::ReadOnly;
        f.label = L"Can't show this file";
        f.value = L"It could not be read as settings: " + perr + L". Use Open File to edit it as text.";
        doc_.fields.push_back(f);
        err = L"Could not read the settings file: " + perr + L".";
    }
    scroll_ = 0;
    dirty_ = false;
    adding_ = -1;
    Build();
    return ok;
}

void SettingsForm::Build() {
    ReadControls();  // keep values typed into the old controls
    loading_ = true;
    Clear();
    MakeFonts();
    auto stat = [&](const std::wstring& s, HFONT f, DWORD extra, LONG_PTR tag) {
        HWND h = CreateWindowExW(0, L"STATIC", s.c_str(), WS_CHILD | WS_VISIBLE | SS_NOPREFIX | extra, 0, 0, 10, 10, hwnd_, nullptr, inst_, nullptr);
        SendMessageW(h, WM_SETFONT, (WPARAM)f, FALSE);
        SetWindowLongPtrW(h, GWLP_USERDATA, tag);
        return h;
    };
    auto button = [&](const wchar_t* text, int id, HFONT f) {
        HWND h = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_,
                                 (HMENU)(INT_PTR)id, inst_, nullptr);
        SendMessageW(h, WM_SETFONT, (WPARAM)f, FALSE);
        return h;
    };
    if (!doc_.intro.empty()) introW_ = stat(doc_.intro, small_, SS_LEFT, kTagSoft);
    for (size_t k = 0; k < doc_.fields.size(); ++k) {
        CfgField& f = doc_.fields[k];
        if (f.removable) {
            f.rm = button(L"\u2715", kRemove + (int)k, small_);  // the x that removes this row
            SetWindowLongPtrW(f.rm, GWLP_USERDATA, kTagSoft);
        }
        if (!f.desc.empty()) f.descW = stat(f.desc, small_, SS_LEFT, kTagSoft);
        if (f.kind == CfgField::Header) {
            f.lbl = stat(f.label, f.depth == 0 ? head_ : sub_, SS_LEFT | SS_ENDELLIPSIS, kTagHead);
            continue;
        }
        if (f.kind == CfgField::Add) {
            if (adding_ != (int)k) {
                f.ctl = button(f.label.c_str(), kId + (int)k, font_);
                continue;
            }
            // name + type + Add / Cancel, in place of the + button
            addName_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10, 10,
                                       hwnd_, (HMENU)(INT_PTR)kAddName, inst_, nullptr);
            SendMessageW(addName_, WM_SETFONT, (WPARAM)font_, FALSE);
            SendMessageW(addName_, EM_SETCUEBANNER, TRUE, (LPARAM)L"name");
            addType_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 0, 10,
                                       10, hwnd_, (HMENU)(INT_PTR)kAddType, inst_, nullptr);
            SendMessageW(addType_, WM_SETFONT, (WPARAM)font_, FALSE);
            for (const wchar_t* t : {L"Text", L"Number", L"On / Off", L"List", L"Group"}) SendMessageW(addType_, CB_ADDSTRING, 0, (LPARAM)t);
            if (f.cloneB != CfgField::npos)
                SendMessageW(addType_, CB_ADDSTRING, 0, (LPARAM)(L"Copy of \"" + f.cloneName + L"\"").c_str());
            // default: copy when the group holds groups, otherwise the type of the setting above
            int sel = 0;
            if (f.cloneB != CfgField::npos) sel = 5;
            else
                for (size_t j = k; j-- > 0 && doc_.fields[j].depth >= f.depth;) {
                    const CfgField& s = doc_.fields[j];
                    if (s.depth != f.depth) continue;
                    if (s.kind == CfgField::Number) sel = 1;
                    else if (s.kind == CfgField::Bool) sel = 2;
                    else if (s.kind == CfgField::List) sel = 3;
                    else if (s.kind != CfgField::Text) continue;
                    break;
                }
            SendMessageW(addType_, CB_SETCURSEL, sel, 0);
            addOk_ = button(L"Add", kAddOk, font_);
            addCancel_ = button(L"Cancel", kAddCancel, font_);
            continue;
        }
        f.lbl = stat(f.label, font_, SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0);
        HMENU id = (HMENU)(INT_PTR)(kId + k);
        DWORD tab = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
        switch (f.kind) {
        case CfgField::Bool:
            f.ctl = CreateWindowExW(0, L"BUTTON", L"", tab | BS_AUTOCHECKBOX, 0, 0, 10, 10, hwnd_, id, inst_, nullptr);
            SendMessageW(f.ctl, BM_SETCHECK, f.value == L"1" ? BST_CHECKED : BST_UNCHECKED, 0);
            break;
        case CfgField::Key: {
            f.ctl = CreateWindowExW(0, L"BUTTON", VkName(_wtoi(f.value.c_str())).c_str(), tab | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd_, id, inst_, nullptr);
            WNDPROC old = (WNDPROC)SetWindowLongPtrW(f.ctl, GWLP_WNDPROC, (LONG_PTR)KeyButtonProc);
            if (!g_buttonProc) g_buttonProc = old;
            break;
        }
        case CfgField::Number:
        case CfgField::Text:
        case CfgField::List:
            f.ctl = CreateWindowExW(0, L"EDIT", f.value.c_str(), tab | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd_, id, inst_, nullptr);
            if (f.kind == CfgField::List) SendMessageW(f.ctl, EM_SETCUEBANNER, TRUE, (LPARAM)L"items, separated by commas");
            break;
        case CfgField::ReadOnly:
            f.ctl = stat(f.value, small_, SS_LEFT, kTagSoft);
            break;
        default: break;
        }
        if (f.ctl && f.kind != CfgField::ReadOnly) SendMessageW(f.ctl, WM_SETFONT, (WPARAM)font_, FALSE);
        std::wstring hint = f.hint;
        if (f.kind == CfgField::Key) hint = hint.empty() ? L"click, then press the new key (Delete = off)" : hint;
        if (f.kind == CfgField::List && hint.empty()) hint = L"separate items with commas";
        if (!hint.empty()) f.hintW = stat(hint, small_, SS_LEFT, kTagSoft);
    }
    if (doc_.fields.empty()) {
        CfgField f;
        f.kind = CfgField::ReadOnly;
        f.label = L"No settings";
        f.value = L"This file has no values to change.";
        doc_.fields.push_back(f);
        doc_.fields.back().lbl = stat(f.label, font_, SS_LEFT | SS_CENTERIMAGE, 0);
        doc_.fields.back().ctl = stat(f.value, small_, SS_LEFT, kTagSoft);
    }
    SetLocked(locked_);
    loading_ = false;
    Layout();
}

int SettingsForm::TextHeight(const std::wstring& s, HFONT f, int width) const {
    HDC dc = GetDC(hwnd_);
    HGDIOBJ old = SelectObject(dc, f);
    RECT r{0, 0, (std::max)(width, 10), 0};
    DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(hwnd_, dc);
    return r.bottom;
}

void SettingsForm::Layout() {
    if (!hwnd_ || inLayout_) return;
    inLayout_ = true;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float u = scale_;
    auto px = [&](float v) { return (int)std::lround(v * u); };
    bool anyRemovable = false;
    for (auto& f : doc_.fields) anyRemovable = anyRemovable || f.removable;
    const int Wd = rc.right, pad = px(18), labelW = px(200), ctlX = pad + labelW + px(12), rowH = px(30);
    const int rmW = px(26), reserve = anyRemovable ? rmW + px(10) : 0, right = Wd - pad - reserve, step = px(18);
    const bool visible = IsWindowVisible(hwnd_) != FALSE;  // WM_SETREDRAW TRUE would show a hidden window
    if (visible) SendMessageW(hwnd_, WM_SETREDRAW, FALSE, 0);
    for (int pass = 0; pass < 2; ++pass) {
        int y = pad - scroll_;
        auto place = [&](HWND h, int x, int yy, int w, int hh) { if (h) MoveWindow(h, x, yy, (std::max)(w, 1), (std::max)(hh, 1), FALSE); };
        if (introW_) {
            int h = TextHeight(doc_.intro, small_, Wd - 2 * pad);
            place(introW_, pad, y, Wd - 2 * pad, h);
            y += h + px(8);
        }
        bool first = true;
        for (size_t k = 0; k < doc_.fields.size(); ++k) {
            CfgField& f = doc_.fields[k];
            const int x0 = pad + f.depth * step;
            if (f.kind == CfgField::Header) {
                if (!first) y += f.depth == 0 ? px(14) : px(6);
                place(f.lbl, x0, y, right - x0, px(28));
                place(f.rm, Wd - pad - rmW, y + px(2), rmW, px(24));
                y += px(30);
                if (f.descW) {
                    int h = TextHeight(f.desc, small_, right - x0);
                    place(f.descW, x0, y, right - x0, h);
                    y += h + px(6);
                }
                first = false;
                continue;
            }
            first = false;
            if (f.kind == CfgField::Add) {
                if (adding_ == (int)k) {
                    place(addName_, x0, y + px(2), px(180), px(26));
                    place(addType_, x0 + px(188), y + px(2), px(200), px(220));  // height includes the open list
                    place(addOk_, x0 + px(396), y + px(1), px(70), px(28));
                    place(addCancel_, x0 + px(472), y + px(1), px(80), px(28));
                } else {
                    place(f.ctl, x0, y + px(2), px(150), px(26));
                }
                y += px(36);
                continue;
            }
            if (f.descW) {
                int h = TextHeight(f.desc, small_, right - x0);
                place(f.descW, x0, y + px(4), right - x0, h);
                y += h + px(6);
            }
            int full = right - ctlX, ctlW = full;
            if (f.kind == CfgField::Bool) ctlW = px(22);
            if (f.kind == CfgField::Key) ctlW = px(170);
            if (f.kind == CfgField::Number) ctlW = px(150);
            int row = rowH;
            place(f.lbl, x0, y, (std::max)(px(70), ctlX - px(12) - x0), rowH);
            place(f.rm, Wd - pad - rmW, y + px(2), rmW, px(26));
            if (f.kind == CfgField::ReadOnly) {
                int h = TextHeight(f.value, small_, full);
                place(f.ctl, ctlX, y + px(7), full, h);
                row = (std::max)(rowH, h + px(10));
            } else if (f.kind == CfgField::Bool) {
                place(f.ctl, ctlX, y + (rowH - px(22)) / 2, ctlW, px(22));
            } else if (f.kind == CfgField::Key) {
                place(f.ctl, ctlX, y + px(1), ctlW, px(28));
            } else {
                place(f.ctl, ctlX, y + px(2), ctlW, px(26));
            }
            if (f.hintW) {
                std::wstring hint;
                int len = GetWindowTextLengthW(f.hintW);
                hint.resize(len + 1);
                GetWindowTextW(f.hintW, hint.data(), len + 1);
                hint.resize(len);
                int hx = ctlX + ctlW + px(14), hw = right - hx;
                if (ctlW == full || hw < px(150)) {  // no room on the right: below the control
                    int h = TextHeight(hint, small_, full);
                    place(f.hintW, ctlX, y + row, full, h);
                    row += h + px(2);
                } else {
                    int h = TextHeight(hint, small_, hw);
                    place(f.hintW, hx, y + (std::max)(px(7), (rowH - h) / 2), hw, h);
                    row = (std::max)(row, h + px(12));
                }
            }
            y += row + px(6);
        }
        contentH_ = y + scroll_ + pad;
        int maxScroll = (std::max)(0, contentH_ - (int)rc.bottom);
        if (scroll_ <= maxScroll || pass == 1) break;
        scroll_ = maxScroll;  // content got shorter: place everything again
    }
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
    si.nMin = 0;
    si.nMax = contentH_ - 1;
    si.nPage = (UINT)rc.bottom;
    si.nPos = scroll_;
    SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);
    if (visible) SendMessageW(hwnd_, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
    inLayout_ = false;
}

// ---- adding and removing (JSON files)
bool SettingsForm::Mutate(const std::function<bool(std::wstring& err)>& op) {
    StopCapture(false);
    ReadControls();
    std::string cur;
    std::wstring err, perr;
    size_t bad = (size_t)-1;
    HWND top = GetAncestor(hwnd_, GA_ROOT);
    if (!doc_.Compose(cur, err, bad)) {  // the typed values go into the text first
        MessageBoxW(top, (L"Fix this value first:\n\n" + err).c_str(), L"PumpkinLoader", MB_OK | MB_ICONWARNING);
        if (bad < doc_.fields.size() && doc_.fields[bad].ctl) SetFocus(doc_.fields[bad].ctl);
        return false;
    }
    doc_.Parse(cur, doc_.json, perr);  // same rows as before, now with spans that match the new text
    bool ok = op(err);
    if (!ok && !err.empty()) MessageBoxW(top, err.c_str(), L"PumpkinLoader", MB_OK | MB_ICONWARNING);
    if (ok) adding_ = -1;
    Build();
    if (ok) Changed();
    return ok;
}

void SettingsForm::ClickAdd(size_t i) {
    if (i >= doc_.fields.size()) return;
    if (doc_.fields[i].addToArray) {  // a list of groups: add a copy of the last item
        Mutate([&](std::wstring& err) { return doc_.AddItem(i, err); });
        return;
    }
    adding_ = (int)i;
    Build();
    SetFocus(addName_);
}

void SettingsForm::FinishAdd() {
    if (adding_ < 0 || adding_ >= (int)doc_.fields.size() || !addName_) return;
    int len = GetWindowTextLengthW(addName_);
    std::wstring name(len + 1, L'\0');
    GetWindowTextW(addName_, name.data(), len + 1);
    name.resize(len);
    name = TrimW(name);
    const CfgField& a = doc_.fields[adding_];
    std::wstring problem = name.empty() ? L"Type a name for the new setting first."
                         : std::find(a.keys.begin(), a.keys.end(), name) != a.keys.end() ? L"\"" + name + L"\" is already in this group."
                                                                                            : L"";
    if (!problem.empty()) {
        MessageBoxW(GetAncestor(hwnd_, GA_ROOT), problem.c_str(), L"PumpkinLoader", MB_OK | MB_ICONINFORMATION);
        SetFocus(addName_);
        return;
    }
    int type = (int)SendMessageW(addType_, CB_GETCURSEL, 0, 0);
    size_t k = (size_t)adding_;
    Mutate([&](std::wstring& err) { return doc_.AddSetting(k, name, type < 0 ? 0 : type, err); });
}

void SettingsForm::ClickRemove(size_t i) {
    if (i >= doc_.fields.size() || !doc_.fields[i].removable) return;
    const CfgField& f = doc_.fields[i];
    if (f.kind == CfgField::Header &&
        MessageBoxW(GetAncestor(hwnd_, GA_ROOT), (L"Remove \"" + f.label + L"\" and everything in it?").c_str(), L"PumpkinLoader",
                    MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    Mutate([&](std::wstring& err) { return doc_.Remove(i, err); });
}

void SettingsForm::Scroll(int wheelDelta) {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    int maxScroll = (std::max)(0, contentH_ - (int)rc.bottom);
    int next = (std::max)(0, (std::min)(maxScroll, scroll_ - (int)std::lround(wheelDelta / 120.f * 72 * scale_)));
    if (next != scroll_) { scroll_ = next; Layout(); }
}

void SettingsForm::SetLocked(bool locked) {
    locked_ = locked;
    StopCapture(false);
    for (auto& f : doc_.fields) {
        if (f.ctl && f.kind != CfgField::ReadOnly && f.kind != CfgField::Header) EnableWindow(f.ctl, !locked);
        if (f.rm) EnableWindow(f.rm, !locked);
    }
    for (HWND h : {addName_, addType_, addOk_, addCancel_}) if (h) EnableWindow(h, !locked);
}

void SettingsForm::Changed() {
    if (loading_) return;
    dirty_ = true;
    if (onChange) onChange();
}

void SettingsForm::ReadControls() {
    for (auto& f : doc_.fields) {
        if (!f.ctl) continue;
        if (f.kind == CfgField::Bool) f.value = SendMessageW(f.ctl, BM_GETCHECK, 0, 0) == BST_CHECKED ? L"1" : L"0";
        if (f.kind == CfgField::Number || f.kind == CfgField::Text || f.kind == CfgField::List) {
            int len = GetWindowTextLengthW(f.ctl);
            std::wstring s(len + 1, L'\0');
            GetWindowTextW(f.ctl, s.data(), len + 1);
            s.resize(len);
            f.value = f.kind == CfgField::Text ? s : TrimW(s);
        }
    }
}

bool SettingsForm::Save(std::wstring& err) {
    StopCapture(false);
    ReadControls();
    std::string out;
    size_t bad = (size_t)-1;
    if (!doc_.Compose(out, err, bad)) {
        if (bad < doc_.fields.size() && doc_.fields[bad].ctl) SetFocus(doc_.fields[bad].ctl);
        return false;
    }
    CopyFileW(path_.c_str(), (path_ + L".bak").c_str(), FALSE);  // the version before this save
    {
        std::ofstream o(path_, std::ios::binary | std::ios::trunc);
        if (bom_) o.write("\xEF\xBB\xBF", 3);
        o.write(out.data(), (std::streamsize)out.size());
        if (!o) { err = L"could not write the file"; return false; }
    }
    int keep = scroll_;  // read it again: the values moved inside the file
    std::wstring e2;
    Load(path_, e2);
    scroll_ = keep;
    Layout();
    return true;
}

void SettingsForm::SetKey(size_t i, int vk) {
    if (i >= doc_.fields.size()) return;
    doc_.fields[i].value = std::to_wstring(vk);
    StopCapture(true);
    Changed();
}

void SettingsForm::StopCapture(bool) {
    if (capture_ < 0 || capture_ >= (int)doc_.fields.size()) { capture_ = -1; return; }
    CfgField& f = doc_.fields[capture_];
    capture_ = -1;
    if (f.ctl) SetWindowTextW(f.ctl, VkName(_wtoi(f.value.c_str())).c_str());
}

LRESULT CALLBACK SettingsForm::KeyButtonProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<SettingsForm*>(GetWindowLongPtrW(GetParent(h), GWLP_USERDATA));
    int idx = GetDlgCtrlID(h) - kId;
    bool waiting = self && self->capture_ == idx;
    switch (m) {
    case WM_GETDLGCODE:
        if (waiting) return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (waiting) {
            int vk = (int)wp;
            bool ext = (lp >> 24) & 1;
            if (vk == VK_SHIFT) vk = (int)MapVirtualKeyW((UINT)((lp >> 16) & 0xFF), MAPVK_VSC_TO_VK_EX);
            if (vk == VK_CONTROL) vk = ext ? VK_RCONTROL : VK_LCONTROL;
            if (vk == VK_MENU) vk = ext ? VK_RMENU : VK_LMENU;
            if (vk == VK_ESCAPE) self->StopCapture(false);
            else self->SetKey((size_t)idx, vk == VK_DELETE || vk == VK_BACK ? 0 : vk);
            return 0;
        }
        break;
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_SYSKEYUP:  // no window menu when Alt was the key
        if (waiting || m != WM_CHAR) return 0;
        break;
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
        if (waiting) {
            int vk = m == WM_RBUTTONDOWN ? VK_RBUTTON : m == WM_MBUTTONDOWN ? VK_MBUTTON : HIWORD(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
            self->SetKey((size_t)idx, vk);
            return m == WM_XBUTTONDOWN ? TRUE : 0;
        }
        break;
    case WM_KILLFOCUS:
        if (waiting) self->StopCapture(false);
        break;
    }
    return CallWindowProcW(g_buttonProc, h, m, wp, lp);
}

LRESULT CALLBACK SettingsForm::Proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        reinterpret_cast<SettingsForm*>(cs->lpCreateParams)->hwnd_ = h;
    }
    auto* self = reinterpret_cast<SettingsForm*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    return self ? self->Handle(m, wp, lp) : DefWindowProcW(h, m, wp, lp);
}

LRESULT SettingsForm::Handle(UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_SIZE: Layout(); return 0;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        FillRect((HDC)wp, &rc, bg_);
        return 1;
    }
    case WM_MOUSEWHEEL: Scroll(GET_WHEEL_DELTA_WPARAM(wp)); return 0;
    case WM_VSCROLL: {
        SCROLLINFO si{sizeof(si), SIF_ALL};
        GetScrollInfo(hwnd_, SB_VERT, &si);
        int pos = scroll_, line = (int)std::lround(36 * scale_);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= line; break;
        case SB_LINEDOWN: pos += line; break;
        case SB_PAGEUP: pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: pos += (int)si.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
        }
        RECT rc;
        GetClientRect(hwnd_, &rc);
        pos = (std::max)(0, (std::min)(pos, (std::max)(0, contentH_ - (int)rc.bottom)));
        if (pos != scroll_) { scroll_ = pos; Layout(); }
        return 0;
    }
    case WM_FORM_ACTION:
        if (locked_) return 0;
        if (wp == kActAdd) ClickAdd((size_t)lp);
        if (wp == kActRemove) ClickRemove((size_t)lp);
        if (wp == kActFinish) FinishAdd();
        if (wp == kActCancel) { adding_ = -1; Build(); }
        return 0;
    case WM_COMMAND: {
        const int cid = LOWORD(wp);
        if (HIWORD(wp) == BN_CLICKED && cid == kAddOk) { PostMessageW(hwnd_, WM_FORM_ACTION, kActFinish, 0); return 0; }
        if (HIWORD(wp) == BN_CLICKED && cid == kAddCancel) { PostMessageW(hwnd_, WM_FORM_ACTION, kActCancel, 0); return 0; }
        if (cid >= kRemove) {
            if (HIWORD(wp) == BN_CLICKED) PostMessageW(hwnd_, WM_FORM_ACTION, kActRemove, cid - kRemove);
            return 0;
        }
        int id = cid - kId;
        if (id < 0 || id >= (int)doc_.fields.size()) break;
        CfgField& f = doc_.fields[id];
        if (f.kind == CfgField::Add) {
            if (HIWORD(wp) == BN_CLICKED) PostMessageW(hwnd_, WM_FORM_ACTION, kActAdd, id);
            return 0;
        }
        if (f.kind == CfgField::Key && HIWORD(wp) == BN_CLICKED) {
            StopCapture(false);
            capture_ = id;
            SetWindowTextW(f.ctl, L"Press a key...");
            SetFocus(f.ctl);
            return 0;
        }
        if ((f.kind == CfgField::Bool && HIWORD(wp) == BN_CLICKED) || HIWORD(wp) == EN_CHANGE) Changed();
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        HWND c = (HWND)lp;
        wchar_t cls[16] = L"";
        GetClassNameW(c, cls, 16);
        if (_wcsicmp(cls, L"Edit") == 0) {  // disabled edit box (game running)
            SetBkColor(dc, RGB(236, 226, 212));
            SetTextColor(dc, RGB(130, 100, 80));
            return (LRESULT)ro_;
        }
        LONG_PTR tag = GetWindowLongPtrW(c, GWLP_USERDATA);
        SetBkColor(dc, RGB(255, 250, 238));
        SetTextColor(dc, tag == kTagHead ? RGB(72, 132, 40) : tag == kTagSoft ? RGB(146, 108, 86) : RGB(92, 44, 34));
        return (LRESULT)bg_;
    }
    case WM_CTLCOLOREDIT:
        SetBkColor((HDC)wp, RGB(255, 255, 252));
        SetTextColor((HDC)wp, RGB(92, 44, 34));
        return (LRESULT)edit_;
    case WM_CTLCOLORBTN: return (LRESULT)bg_;
    case WM_LBUTTONDOWN: SetFocus(hwnd_); return 0;
    case WM_DESTROY:
        for (HFONT f : {font_, small_, head_, sub_}) if (f) DeleteObject(f);
        for (HBRUSH b : {bg_, edit_, ro_}) if (b) DeleteObject(b);
        font_ = small_ = head_ = sub_ = nullptr;
        bg_ = edit_ = ro_ = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd_, m, wp, lp);
}
