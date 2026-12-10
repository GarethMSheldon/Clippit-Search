// Clippit Search: an Everything-style instant file search with an XP-style Clippy.
// Implements a large subset of Everything's search syntax (see :syntax in the app).
//
// Build:  g++ -std=c++17 -O2 -Wall -Wextra -o clippy_everything main.cpp
// Run:    ./clippy_everything [folder]

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using SysClock = std::chrono::system_clock;
using TimePoint = SysClock::time_point;

// ---------------------------------------------------------------------------
// Index
// ---------------------------------------------------------------------------

struct Entry {
    std::string name, lowerName;
    std::string path, lowerPath;
    std::string stem, lowerStem;
    std::string ext, lowerExt;
    bool isDir = false;
    std::uintmax_t size = 0;
    TimePoint mtime{};
};

static std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

static std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    const auto b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

static std::vector<std::string> splitOn(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

static std::string humanSize(std::uintmax_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    std::ostringstream out;
    out << std::fixed << std::setprecision(u == 0 ? 0 : 1) << v << ' ' << units[u];
    return out.str();
}

static std::string formatTime(TimePoint tp) {
    const std::time_t t = SysClock::to_time_t(tp);
    const std::tm tm = *std::localtime(&t);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm);
    return buf;
}

static std::string truncate(const std::string& s, std::size_t n) {
    return s.size() <= n ? s : s.substr(0, n - 3) + "...";
}

// Map a file_time_type onto the system clock, using one offset sampled per scan.
static TimePoint toSystemTime(fs::file_time_type ft, fs::file_time_type fileNow, TimePoint sysNow) {
    return sysNow + std::chrono::duration_cast<SysClock::duration>(ft - fileNow);
}

static std::vector<Entry> buildIndex(const fs::path& root, std::size_t& skipped) {
    std::vector<Entry> index;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    if (ec) return index;

    const auto fileNow = fs::file_time_type::clock::now();
    const TimePoint sysNow = SysClock::now();

    for (; it != end; it.increment(ec)) {
        if (ec) { ++skipped; ec.clear(); continue; }
        const fs::directory_entry& de = *it;
        const fs::path p = de.path();

        Entry e;
        e.path = p.string();
        e.name = p.filename().string();
        e.stem = p.stem().string();
        e.ext = p.extension().string();
        if (!e.ext.empty()) e.ext.erase(0, 1);
        e.lowerPath = lower(e.path);
        e.lowerName = lower(e.name);
        e.lowerStem = lower(e.stem);
        e.lowerExt = lower(e.ext);

        std::error_code sub;
        e.isDir = de.is_directory(sub);
        if (!e.isDir) {
            std::error_code szEc;
            e.size = de.file_size(szEc);
            if (szEc) e.size = 0;
        }
        std::error_code tmEc;
        const auto ft = de.last_write_time(tmEc);
        if (!tmEc) e.mtime = toSystemTime(ft, fileNow, sysNow);

        index.push_back(std::move(e));
    }
    return index;
}

// ---------------------------------------------------------------------------
// Predicates
// ---------------------------------------------------------------------------

using Pred = std::function<bool(const Entry&)>;

static Pred matchAll() {
    return [](const Entry&) { return true; };
}

static Pred both(Pred a, Pred b) {
    return [a, b](const Entry& e) { return a(e) && b(e); };
}

static bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

// '*' matches zero or more characters, '?' exactly one; the whole string must match.
static bool globMatch(const char* p, const char* s) {
    if (*p == '\0') return *s == '\0';
    if (*p == '*') {
        for (const char* t = s;; ++t) {
            if (globMatch(p + 1, t)) return true;
            if (*t == '\0') return false;
        }
    }
    if (*s == '\0') return false;
    if (*p == '?' || *p == *s) return globMatch(p + 1, s + 1);
    return false;
}

struct Mods {
    bool caseSens = false;
    bool path = false;
    bool wholeWord = false;
    bool regex = false;
};

enum class Field { Name, Stem, Path };

static const std::string& fieldOf(const Entry& e, Field f, bool cs) {
    switch (f) {
        case Field::Path: return cs ? e.path : e.lowerPath;
        case Field::Stem: return cs ? e.stem : e.lowerStem;
        default:          return cs ? e.name : e.lowerName;
    }
}

static Pred makeTextPred(const std::string& text, const Mods& m, Field field, bool literal) {
    if (text.empty()) return matchAll();
    const bool cs = m.caseSens;

    if (m.regex) {
        std::regex::flag_type flags = std::regex::ECMAScript;
        if (!cs) flags |= std::regex::icase;
        std::shared_ptr<std::regex> re;
        try {
            re = std::make_shared<std::regex>(text, flags);
        } catch (const std::regex_error&) {
            throw std::runtime_error("that regex didn't compile.");
        }
        return [re, field, cs](const Entry& e) { return std::regex_search(fieldOf(e, field, cs), *re); };
    }

    const std::string pat = cs ? text : lower(text);
    const bool wild = !literal && pat.find_first_of("*?") != std::string::npos;
    const bool word = m.wholeWord;

    return [pat, field, cs, wild, word](const Entry& e) -> bool {
        const std::string& t = fieldOf(e, field, cs);
        if (wild) return globMatch(pat.c_str(), t.c_str());
        if (!word) return t.find(pat) != std::string::npos;
        for (auto pos = t.find(pat); pos != std::string::npos; pos = t.find(pat, pos + 1)) {
            const bool leftOk = pos == 0 || !isWordChar(t[pos - 1]);
            const auto end = pos + pat.size();
            const bool rightOk = end >= t.size() || !isWordChar(t[end]);
            if (leftOk && rightOk) return true;
        }
        return false;
    };
}

static Pred makeExtPred(const std::string& raw, const Mods& m) {
    std::vector<std::string> exts;
    for (auto part : splitOn(trim(raw), ';')) {
        part = trim(part);
        if (!part.empty() && part[0] == '.') part.erase(0, 1);
        if (!m.caseSens) part = lower(part);
        if (!part.empty()) exts.push_back(part);
    }
    if (exts.empty()) return matchAll();
    const bool cs = m.caseSens;
    return [exts, cs](const Entry& e) -> bool {
        if (e.isDir) return false;
        const std::string& x = cs ? e.ext : e.lowerExt;
        for (const auto& v : exts) if (x == v) return true;
        return false;
    };
}

static Pred isDirPred(bool wantDir) {
    return [wantDir](const Entry& e) { return e.isDir == wantDir; };
}

static std::vector<std::string> macroExts(const std::string& name) {
    if (name == "audio") return {"mp3", "wav", "flac", "aac", "ogg", "m4a", "wma"};
    if (name == "video") return {"mp4", "mkv", "avi", "mov", "wmv", "webm", "flv"};
    if (name == "image") return {"jpg", "jpeg", "png", "gif", "bmp", "webp", "svg", "tif", "tiff", "heic"};
    if (name == "doc")   return {"doc", "docx", "pdf", "txt", "rtf", "odt", "xls", "xlsx", "ppt", "pptx", "md", "csv"};
    if (name == "exe")   return {"exe", "msi", "bat", "cmd", "ps1"};
    if (name == "zip")   return {"zip", "rar", "7z", "tar", "gz", "bz2", "xz"};
    return {};
}

// ---------------------------------------------------------------------------
// size: and dm: functions
// ---------------------------------------------------------------------------

static std::uintmax_t parseSize(const std::string& s) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str()) throw std::runtime_error("that size doesn't look like a number.");
    const std::string unit = lower(trim(end));
    double mult = 1;
    if (unit.empty() || unit == "b") mult = 1;
    else if (unit == "k" || unit == "kb") mult = 1024.0;
    else if (unit == "m" || unit == "mb") mult = 1024.0 * 1024;
    else if (unit == "g" || unit == "gb") mult = 1024.0 * 1024 * 1024;
    else if (unit == "t" || unit == "tb") mult = 1024.0 * 1024 * 1024 * 1024;
    else throw std::runtime_error("I don't know that size unit.");
    return static_cast<std::uintmax_t>(v * mult);
}

static Pred makeSizePred(const std::string& raw) {
    const std::string v = lower(trim(raw));
    if (v.empty()) return matchAll();
    if (v == "empty") return [](const Entry& e) { return !e.isDir && e.size == 0; };

    const auto dots = v.find("..");
    if (dots != std::string::npos) {
        const auto lo = parseSize(v.substr(0, dots));
        const auto hi = parseSize(v.substr(dots + 2));
        return [lo, hi](const Entry& e) { return !e.isDir && e.size >= lo && e.size <= hi; };
    }

    static const char* const ops[] = {">=", "<=", ">", "<", "="};
    std::string op;
    for (const char* o : ops) {
        if (v.rfind(o, 0) == 0) { op = o; break; }
    }
    if (op.empty()) op = "=";
    const auto n = parseSize(v.substr(op.size()));

    if (op == ">=") return [n](const Entry& e) { return !e.isDir && e.size >= n; };
    if (op == "<=") return [n](const Entry& e) { return !e.isDir && e.size <= n; };
    if (op == ">")  return [n](const Entry& e) { return !e.isDir && e.size > n; };
    if (op == "<")  return [n](const Entry& e) { return !e.isDir && e.size < n; };
    return [n](const Entry& e) { return !e.isDir && e.size == n; };
}

struct TimeRange {
    TimePoint lo = TimePoint::min();
    TimePoint hi = TimePoint::max();  // half-open: [lo, hi)
};

static Pred inRange(TimeRange r) {
    return [r](const Entry& e) { return e.mtime >= r.lo && e.mtime < r.hi; };
}

static void currentDate(int& y, int& m, int& d, int& wday) {
    const std::time_t t = SysClock::to_time_t(SysClock::now());
    const std::tm tm = *std::localtime(&t);
    y = tm.tm_year + 1900;
    m = tm.tm_mon + 1;
    d = tm.tm_mday;
    wday = tm.tm_wday;
}

// Local midnight at the start of the given calendar day. mktime normalises overflow,
// so dayAt(y, m, d + 1) is "the day after" even at month and year boundaries.
static TimePoint dayAt(int y, int m, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return SysClock::from_time_t(std::mktime(&tm));
}

static bool parseDate(const std::string& s, int& y, int& m, int& d) {
    return std::sscanf(s.c_str(), "%d-%d-%d", &y, &m, &d) == 3;
}

static Pred makeDatePred(const std::string& raw) {
    const std::string v = lower(trim(raw));
    if (v.empty()) return matchAll();

    int y = 0, m = 0, d = 0, wday = 0;
    currentDate(y, m, d, wday);
    TimeRange r;

    if (v == "today") {
        r = {dayAt(y, m, d), dayAt(y, m, d + 1)};
    } else if (v == "yesterday") {
        r = {dayAt(y, m, d - 1), dayAt(y, m, d)};
    } else if (v == "thisweek") {
        const int back = (wday + 6) % 7;  // weeks start on Monday
        r = {dayAt(y, m, d - back), dayAt(y, m, d - back + 7)};
    } else if (v == "thismonth") {
        r = {dayAt(y, m, 1), dayAt(y, m + 1, 1)};
    } else if (v == "thisyear") {
        r = {dayAt(y, 1, 1), dayAt(y + 1, 1, 1)};
    } else {
        static const char* const ops[] = {">=", "<=", ">", "<", "="};
        std::string op;
        std::string body = v;
        for (const char* o : ops) {
            if (body.rfind(o, 0) == 0) { op = o; break; }
        }
        body = body.substr(op.size());
        const auto dots = body.find("..");

        if (op.empty() && dots != std::string::npos) {
            int y1 = 0, m1 = 0, d1 = 0, y2 = 0, m2 = 0, d2 = 0;
            if (!parseDate(body.substr(0, dots), y1, m1, d1) ||
                !parseDate(body.substr(dots + 2), y2, m2, d2))
                throw std::runtime_error("date ranges look like 2024-01-01..2024-06-30.");
            r = {dayAt(y1, m1, d1), dayAt(y2, m2, d2 + 1)};
        } else {
            int by = 0, bm = 0, bd = 0;
            if (!parseDate(body, by, bm, bd))
                throw std::runtime_error("dates look like 2024-01-31.");
            const TimePoint start = dayAt(by, bm, bd);
            const TimePoint next = dayAt(by, bm, bd + 1);
            if (op.empty() || op == "=") r = {start, next};
            else if (op == ">")  r.lo = next;
            else if (op == ">=") r.lo = start;
            else if (op == "<")  r.hi = start;
            else if (op == "<=") r.hi = next;
        }
    }
    return inRange(r);
}

// ---------------------------------------------------------------------------
// Query language: tokenizer, parser, term compiler
//   space = AND, | = OR (binds tighter than AND), ! = NOT, <...> = group, "..." = literal
// ---------------------------------------------------------------------------

enum class Tok { Word, Or, Not, Open, Close, End };
struct Token { Tok type; std::string text; };

static std::vector<Token> tokenize(const std::string& s) {
    std::vector<Token> out;
    std::size_t i = 0;
    const std::size_t n = s.size();
    while (i < n) {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (c == '|') { out.push_back({Tok::Or, "|"}); ++i; continue; }
        if (c == '!') { out.push_back({Tok::Not, "!"}); ++i; continue; }
        if (c == '<') { out.push_back({Tok::Open, "<"}); ++i; continue; }
        if (c == '>') { out.push_back({Tok::Close, ">"}); ++i; continue; }

        std::string word;
        bool quoted = false;
        while (i < n) {
            const char ch = s[i];
            if (ch == '"') { quoted = !quoted; word += ch; ++i; continue; }
            if (!quoted) {
                if (std::isspace(static_cast<unsigned char>(ch)) || ch == '|') break;
                // '<' and '>' end a word only when it's not a "function:>value" like size:>1mb
                if ((ch == '<' || ch == '>') && word.find(':') == std::string::npos) break;
            }
            word += ch;
            ++i;
        }
        out.push_back({Tok::Word, word});
    }
    out.push_back({Tok::End, ""});
    return out;
}

static bool isFunction(const std::string& p) {
    static const char* const names[] = {
        "ext", "extension", "size", "dm", "date-modified", "folder", "file", "stem",
        "audio", "video", "image", "doc", "exe", "zip"};
    for (const char* n : names) if (p == n) return true;
    return false;
}

static std::string unentity(std::string s) {
    static const std::pair<const char*, const char*> map[] = {
        {"&sp:", " "}, {"&vert:", "|"}, {"&excl:", "!"},
        {"&lt:", "<"}, {"&gt:", ">"}, {"&quot:", "\""}};
    for (const auto& [from, to] : map) {
        const std::string f(from);
        std::size_t pos;
        while ((pos = s.find(f)) != std::string::npos) s.replace(pos, f.size(), to);
    }
    return s;
}

// Compile one term such as  case:ext:JPG,  path:"C:\Program Files",  size:>1mb,  audio:
static Pred compileTerm(std::string word) {
    Mods m;
    std::string fn;
    for (;;) {
        const auto colon = word.find(':');
        if (colon == std::string::npos) break;
        const std::string pre = lower(word.substr(0, colon));
        if (pre == "case")           m.caseSens = true;
        else if (pre == "nocase")    m.caseSens = false;
        else if (pre == "path")      m.path = true;
        else if (pre == "wholeword") m.wholeWord = true;
        else if (pre == "regex")     m.regex = true;
        else if (isFunction(pre))    fn = pre;
        else break;  // not ours (e.g. "C:") - treat as literal text
        word = word.substr(colon + 1);
        if (!fn.empty()) break;
    }

    const bool literal = word.find('"') != std::string::npos;
    word.erase(std::remove(word.begin(), word.end(), '"'), word.end());
    word = unentity(word);

    if (fn.empty())           return makeTextPred(word, m, m.path ? Field::Path : Field::Name, literal);
    if (fn == "stem")         return makeTextPred(word, m, Field::Stem, literal);
    if (fn == "ext" || fn == "extension") return makeExtPred(word, m);
    if (fn == "size")         return makeSizePred(word);
    if (fn == "dm" || fn == "date-modified") return makeDatePred(word);
    if (fn == "folder")       return both(isDirPred(true),  makeTextPred(word, m, Field::Name, literal));
    if (fn == "file")         return both(isDirPred(false), makeTextPred(word, m, Field::Name, literal));

    // File-type macros: audio:, video:, image:, doc:, exe:, zip:
    const auto exts = macroExts(fn);
    Pred kind = [exts](const Entry& e) -> bool {
        if (e.isDir) return false;
        for (const auto& x : exts) if (e.lowerExt == x) return true;
        return false;
    };
    return both(kind, makeTextPred(word, m, Field::Name, literal));
}

class Parser {
public:
    explicit Parser(std::vector<Token> toks) : toks_(std::move(toks)) {}

    Pred parse() {
        Pred p = parseAnd();
        if (peek().type != Tok::End) throw std::runtime_error("there's a stray '>' in there.");
        return p;
    }

private:
    const Token& peek() const { return toks_[pos_]; }

    Pred parseAnd() {  // lowest precedence: juxtaposition is AND
        std::vector<Pred> parts{parseOr()};
        while (peek().type == Tok::Word || peek().type == Tok::Not || peek().type == Tok::Open)
            parts.push_back(parseOr());
        if (parts.size() == 1) return parts[0];
        return [parts](const Entry& e) -> bool {
            for (const auto& p : parts) if (!p(e)) return false;
            return true;
        };
    }

    Pred parseOr() {  // OR binds tighter than AND, as in Everything by default
        std::vector<Pred> parts{parseUnary()};
        while (peek().type == Tok::Or) {
            ++pos_;
            parts.push_back(parseUnary());
        }
        if (parts.size() == 1) return parts[0];
        return [parts](const Entry& e) -> bool {
            for (const auto& p : parts) if (p(e)) return true;
            return false;
        };
    }

    Pred parseUnary() {
        if (peek().type == Tok::Not) {
            ++pos_;
            Pred p = parseUnary();
            return [p](const Entry& e) { return !p(e); };
        }
        return parsePrimary();
    }

    Pred parsePrimary() {
        const Token t = peek();
        switch (t.type) {
            case Tok::Word:
                ++pos_;
                return compileTerm(t.text);
            case Tok::Open: {
                ++pos_;
                Pred p = parseAnd();
                if (peek().type != Tok::Close)
                    throw std::runtime_error("you opened a '<' group but never closed it with '>'.");
                ++pos_;
                return p;
            }
            case Tok::Or:
                throw std::runtime_error("'|' needs a search term on both sides.");
            case Tok::Close:
                throw std::runtime_error("there's a '>' without a matching '<'.");
            case Tok::End:
                throw std::runtime_error("the search ended too early.");
            default:
                break;
        }
        throw std::runtime_error("I couldn't understand that part of the search.");
    }

    std::vector<Token> toks_;
    std::size_t pos_ = 0;
};

static Pred compileQuery(const std::string& q) {
    return Parser(tokenize(q)).parse();
}

// ---------------------------------------------------------------------------
// Sorting and running queries
// ---------------------------------------------------------------------------

enum class SortKey { Name, Path, Size, Date };
struct SortSpec {
    SortKey key = SortKey::Name;
    bool desc = false;
};

static std::vector<const Entry*> runSearch(const std::vector<Entry>& index, const Pred& pred, SortSpec spec) {
    std::vector<const Entry*> hits;
    for (const auto& e : index) if (pred(e)) hits.push_back(&e);

    auto less = [spec](const Entry* a, const Entry* b) -> bool {
        switch (spec.key) {
            case SortKey::Path:
                return a->lowerPath < b->lowerPath;
            case SortKey::Size:
                return a->size != b->size ? a->size < b->size : a->lowerName < b->lowerName;
            case SortKey::Date:
                return a->mtime != b->mtime ? a->mtime < b->mtime : a->lowerName < b->lowerName;
            default:
                return a->lowerName != b->lowerName ? a->lowerName < b->lowerName : a->lowerPath < b->lowerPath;
        }
    };
    if (spec.desc) std::sort(hits.begin(), hits.end(), [&](const Entry* a, const Entry* b) { return less(b, a); });
    else           std::sort(hits.begin(), hits.end(), less);
    return hits;
}

static bool parseSortSpec(std::string arg, SortSpec& out) {
    arg = lower(trim(arg));
    out.desc = false;
    if (arg.size() >= 5 && arg.compare(arg.size() - 5, 5, "-desc") == 0) {
        out.desc = true;
        arg.erase(arg.size() - 5);
    }
    if (arg == "name")                       out.key = SortKey::Name;
    else if (arg == "path")                  out.key = SortKey::Path;
    else if (arg == "size")                  out.key = SortKey::Size;
    else if (arg == "date" || arg == "modified") out.key = SortKey::Date;
    else return false;
    return true;
}

// ---------------------------------------------------------------------------
// Clippy
// ---------------------------------------------------------------------------

static const char* const CLIPPY_ART[] = {
    "        __",
    "       /  \\",
    "       |  |",
    "       @  @",
    "       |  |",
    "       || ||",
    "       |\\_/|",
    "       \\___/",
};

static void clippySay(const std::string& text) {
    constexpr std::size_t kWidth = 42;

    std::vector<std::string> lines;
    std::istringstream words(text);
    std::string word, line;
    while (words >> word) {
        if (!line.empty() && line.size() + 1 + word.size() > kWidth) {
            lines.push_back(line);
            line.clear();
        }
        if (!line.empty()) line += ' ';
        line += word;
    }
    if (!line.empty()) lines.push_back(line);

    std::size_t w = 0;
    for (const auto& l : lines) w = std::max(w, l.size());

    std::cout << "\n  ." << std::string(w + 2, '-') << ".\n";
    for (const auto& l : lines)
        std::cout << "  | " << std::left << std::setw(static_cast<int>(w)) << l << " |\n";
    std::cout << "  '" << std::string(w + 2, '-') << "'\n";
    for (const char* art : CLIPPY_ART) std::cout << art << '\n';
    std::cout << std::endl;
}

static std::string randomTip() {
    static const std::vector<std::string> tips = {
        "Tip: type  *.pdf  to show only PDF files.",
        "Tip: type  report | notes  to match either word.",
        "Tip: type  !draft  to leave out anything with 'draft'.",
        "Tip: type  size:>10mb  or  dm:thisweek  to filter results.",
        "Tip: type  :sort date-desc  to see the newest files first.",
        "Tip: type  audio:  to list every music file.",
        "Tip: type  open 3  to launch result number 3.",
    };
    static std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<std::size_t> dist(0, tips.size() - 1);
    return tips[dist(rng)];
}

static void showHelp() {
    std::cout << "\nCommands:\n"
              << "  <query>             search (see :syntax)\n"
              << "  N                   show details for result N\n"
              << "  open N              open result N with the default app\n"
              << "  :sort KEY[-desc]    KEY = name | path | size | date\n"
              << "  :limit N            how many results to list (default 50)\n"
              << "  :reindex [dir]      rebuild the index\n"
              << "  :syntax             search syntax reference\n"
              << "  :help               this help\n"
              << "  :quit               exit\n\n";
}

static void showSyntax() {
    std::cout << R"(
Search syntax (Everything-compatible subset)

  abc 123                 both words (AND)
  abc | 123               either word (OR)
  !abc                    NOT
  <abc 123> | xyz         grouping
  "C:\Program Files"      literal text, no operators or wildcards
  *.mp3   foo*   ?oo      wildcards; match the whole file name

Modifiers (put before the text):
  case:Abc                case-sensitive
  nocase:abc              case-insensitive (the default)
  path:abc                match the full path, not just the name
  wholeword:abc           match only whole words
  regex:^report_\d+       regular expression

Functions:
  ext:jpg;png             extension (several separated by ;)
  stem:*bar               file name without its extension
  size:>1mb   size:<10kb  size:=500kb   size:1mb..10mb   size:empty
  dm:today  dm:yesterday  dm:thisweek  dm:thismonth  dm:thisyear
  dm:2024-01-31           a single day        dm:>2024-01-31
  dm:2024-01-01..2024-06-30
  folder:  file:          directories or files only
  folder:docs             directories whose name matches

Macros:
  audio:  video:  image:  doc:  exe:  zip:

)";
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

static fs::path defaultRoot() {
    if (const char* home = std::getenv("USERPROFILE")) return home;  // Windows
    if (const char* home = std::getenv("HOME")) return home;         // macOS / Linux
    return fs::current_path();
}

static std::size_t resultLimit = 50;

static void printResults(const std::vector<const Entry*>& hits) {
    const std::size_t shown = std::min(hits.size(), resultLimit);
    for (std::size_t i = 0; i < shown; ++i) {
        const Entry& e = *hits[i];
        std::cout << std::setw(5) << (i + 1) << "  "
                  << (e.isDir ? "[DIR] " : "      ")
                  << std::left << std::setw(36) << truncate(e.name, 36)
                  << std::right << std::setw(10) << (e.isDir ? std::string() : humanSize(e.size))
                  << "  " << formatTime(e.mtime) << "  " << e.path << '\n';
    }
    if (hits.size() > shown)
        std::cout << "  ... and " << (hits.size() - shown) << " more (use :limit N to show more)\n";
    std::cout << "\n  " << hits.size() << " object(s) found.\n";
}

static void openPath(const std::string& path) {
#ifdef _WIN32
    const std::string cmd = "start \"\" \"" + path + "\"";
#elif defined(__APPLE__)
    const std::string cmd = "open \"" + path + "\"";
#else
    const std::string cmd = "xdg-open \"" + path + "\" >/dev/null 2>&1";
#endif
    if (std::system(cmd.c_str()) != 0) clippySay("Hmm, I couldn't open that one. Try it manually.");
}

int main(int argc, char** argv) {
    const fs::path initialRoot = (argc > 1) ? fs::path(argv[1]) : defaultRoot();

    std::cout << "=====================================================\n"
              << "  Clippit Search - Everything, but with a helper!\n"
              << "=====================================================\n";

    clippySay("It looks like you're trying to find a file. Would you like help?\n"
              "[1] Yes   [2] No");
    std::cout << "Your choice: " << std::flush;
    std::string choice;
    if (!std::getline(std::cin, choice)) return 0;
    if (choice == "1") {
        showSyntax();
    } else {
        clippySay("No problem! Type a name and I'll get searching.");
    }

    std::vector<Entry> index;
    std::vector<const Entry*> lastHits;
    std::string lastQuery;
    SortSpec sortSpec;

    auto reindex = [&](const fs::path& dir) {
        clippySay("Give me a moment while I read your hard drive...");
        std::size_t skipped = 0;
        index = buildIndex(dir, skipped);
        std::cout << "Indexed " << index.size() << " items under " << dir.string();
        if (skipped) std::cout << " (" << skipped << " unreadable skipped)";
        std::cout << "\n\n";
        lastHits.clear();
        lastQuery.clear();
    };

    auto runQuery = [&](const std::string& q) -> bool {
        try {
            lastHits = runSearch(index, compileQuery(q), sortSpec);
            lastQuery = q;
            return true;
        } catch (const std::runtime_error& ex) {
            clippySay(std::string("Oops! ") + ex.what() + " Type :syntax for help.");
            return false;
        }
    };

    reindex(initialRoot);
    int searchCount = 0;
    bool hintedOperators = false;

    while (true) {
        std::cout << "Search> " << std::flush;
        std::string input;
        if (!std::getline(std::cin, input)) break;
        input = trim(input);
        if (input.empty()) continue;

        if (input == ":quit" || input == ":exit") {
            clippySay("Goodbye! I'll be right here if you need me.");
            break;
        }
        if (input == ":help") { showHelp(); continue; }
        if (input == ":syntax") { showSyntax(); continue; }

        if (input.rfind(":reindex", 0) == 0) {
            std::string dir = trim(input.substr(8));
            reindex(dir.empty() ? initialRoot : fs::path(dir));
            continue;
        }

        if (input.rfind(":sort", 0) == 0) {
            SortSpec spec;
            if (!parseSortSpec(input.substr(5), spec)) {
                clippySay("Sort by name, path, size or date. Add -desc to reverse, e.g. :sort size-desc");
                continue;
            }
            sortSpec = spec;
            if (!lastQuery.empty() && runQuery(lastQuery)) printResults(lastHits);
            continue;
        }

        if (input.rfind(":limit", 0) == 0) {
            try {
                resultLimit = std::stoul(trim(input.substr(6)));
                std::cout << "Showing up to " << resultLimit << " results.\n";
                if (!lastHits.empty()) printResults(lastHits);
            } catch (...) {
                clippySay("Give me a number, like :limit 100");
            }
            continue;
        }

        if (input.rfind("open ", 0) == 0) {
            try {
                const std::size_t n = std::stoul(input.substr(5));
                if (n >= 1 && n <= lastHits.size()) {
                    clippySay("Opening that for you!");
                    openPath(lastHits[n - 1]->path);
                } else {
                    clippySay("I don't see a result with that number.");
                }
            } catch (...) {
                clippySay("Give me a result number, like: open 3");
            }
            continue;
        }

        if (std::all_of(input.begin(), input.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            const std::size_t n = std::stoul(input);
            if (n >= 1 && n <= lastHits.size()) {
                const Entry& e = *lastHits[n - 1];
                std::cout << "\n  Name: " << e.name
                          << "\n  Type: " << (e.isDir ? "Folder" : "File")
                          << "\n  Size: " << (e.isDir ? std::string("-") : humanSize(e.size))
                          << "\n  Modified: " << formatTime(e.mtime)
                          << "\n  Path: " << e.path << "\n\n";
            } else {
                std::cout << "  No result #" << n << ".\n";
            }
            continue;
        }

        // Anything else is a search.
        ++searchCount;
        if (!runQuery(input)) continue;

        std::cout << '\n';
        if (lastHits.empty()) {
            clippySay("It looks like you're searching for \"" + input +
                      "\". I couldn't find anything. Try :syntax for more ways to search.");
            continue;
        }
        printResults(lastHits);

        if (!hintedOperators &&
            (input.find('|') != std::string::npos || input.find('!') != std::string::npos ||
             input.find('*') != std::string::npos)) {
            clippySay("Ooh, advanced search! I'll keep up. Type :syntax for everything I know.");
            hintedOperators = true;
        } else if (searchCount == 1) {
            clippySay("I found " + std::to_string(lastHits.size()) +
                      " matches! Type a number for details, or 'open N' to launch one.");
        } else if (searchCount % 5 == 0) {
            clippySay(randomTip());
        }
        std::cout << std::endl;
    }
    return 0;
}
