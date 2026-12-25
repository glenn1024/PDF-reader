#include "outline.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

const wchar_t* const kBookmarkGroup = L"我的書籤";

namespace {

struct Fail {};
using Dict = std::vector<std::pair<std::string, std::string>>;  // 鍵(不含斜線) -> 原始內容

const std::string* find(const Dict& d, const char* key) {
    for (auto& kv : d)
        if (kv.first == key) return &kv.second;
    return nullptr;
}
void put(Dict& d, const char* key, const std::string& value) {
    for (auto& kv : d)
        if (kv.first == key) {
            kv.second = value;
            return;
        }
    d.emplace_back(key, value);
}
void drop(Dict& d, const char* key) {
    d.erase(std::remove_if(d.begin(), d.end(), [&](auto& kv) { return kv.first == key; }), d.end());
}
std::string ref(int n, int gen = 0) { return std::to_string(n) + " " + std::to_string(gen) + " R"; }

// 只掃描記憶體範圍內的 PDF 語法;遇到不合預期的內容一律丟出 Fail
class Scanner {
public:
    Scanner(const char* p, const char* end) : p_(p), end_(end) {}

    static bool space(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f' || c == 0; }
    static bool delim(char c) { return space(c) || strchr("()<>[]{}/%", c); }
    char peek(int i = 0) const { return end_ - p_ > i ? p_[i] : '\0'; }
    const char* pos() const { return p_; }

    void skip() {
        while (p_ < end_ && (space(*p_) || *p_ == '%')) {
            if (*p_ == '%')
                while (p_ < end_ && *p_ != '\r' && *p_ != '\n') p_++;
            else
                p_++;
        }
    }
    bool word(const char* w) {
        skip();
        size_t n = strlen(w);
        if ((size_t)(end_ - p_) < n || memcmp(p_, w, n)) return false;
        p_ += n;
        return true;
    }
    bool integer(long long& v) {
        skip();
        const char* q = p_;
        v = 0;
        while (q < end_ && *q >= '0' && *q <= '9' && q - p_ < 12) v = v * 10 + (*q++ - '0');
        if (q == p_ || (q < end_ && !delim(*q))) return false;
        p_ = q;
        return true;
    }
    long long number() {
        long long v;
        if (!integer(v)) throw Fail();
        return v;
    }
    Dict dict(int depth = 0) {
        if (!word("<<")) throw Fail();
        Dict d;
        for (;;) {
            if (word(">>")) return d;
            if (peek() != '/') throw Fail();
            std::string key = value(depth + 1).substr(1);
            d.emplace_back(key, value(depth + 1));
        }
    }
    std::string value(int depth) {
        skip();
        if (p_ >= end_ || depth > 64) throw Fail();
        const char* s = p_;
        if (peek() == '<' && peek(1) == '<') {
            dict(depth + 1);
        } else if (*p_ == '<') {
            while (p_ < end_ && *p_ != '>') p_++;
            if (p_ >= end_) throw Fail();
            p_++;
        } else if (*p_ == '(') {
            int level = 0;
            do {
                if (p_ >= end_) throw Fail();
                if (*p_ == '\\') p_++;
                else if (*p_ == '(') level++;
                else if (*p_ == ')') level--;
                p_++;
            } while (level);
        } else if (*p_ == '[') {
            p_++;
            while (!word("]")) value(depth + 1);
        } else {
            long long a, b;
            Scanner t = *this;
            if (t.integer(a) && t.integer(b) && t.word("R") && (t.p_ >= end_ || delim(*t.p_))) {
                p_ = t.p_;
            } else {
                p_++;
                while (p_ < end_ && !delim(*p_)) p_++;
            }
        }
        if (p_ > end_) throw Fail();
        return std::string(s, p_);
    }

private:
    const char *p_, *end_;
};

int refNumber(const std::string* raw) {  // 不是間接參照時回傳 -1
    if (!raw) return -1;
    Scanner s(raw->data(), raw->data() + raw->size());
    long long n, g;
    return s.integer(n) && s.integer(g) && s.word("R") ? (int)n : -1;
}

class Editor {
public:
    Editor(const char* data, size_t size) : data_(data), size_(size) {
        // 由檔尾的 startxref 往回讀取所有交叉參照區段,較新的優先
        size_t from = size > 1500 ? size - 1500 : 0, at = std::string::npos;
        std::string tail(data + from, size - from);
        at = tail.rfind("startxref");
        if (at == std::string::npos) throw Fail();
        start_ = Scanner(data + from + at + 9, data + size).number();
        std::set<long long> seen;
        for (long long pos = start_; pos >= 0;) {
            if (!seen.insert(pos).second) throw Fail();
            Scanner s = scan(pos);
            if (!s.word("xref")) throw Fail();
            while (!s.word("trailer")) {
                long long first = s.number(), count = s.number();
                for (long long i = 0; i < count; i++) {
                    long long off = s.number(), gen = s.number();
                    bool used = s.word("n");
                    if (!used && !s.word("f")) throw Fail();
                    xref_.emplace((int)(first + i), Entry{used ? off : -1, (int)gen});
                }
            }
            Dict t = s.dict();
            if (find(t, "XRefStm") || find(t, "Encrypt")) throw Fail();
            if (trailer_.empty()) trailer_ = t;
            const std::string* prev = find(t, "Prev");
            pos = prev ? toInt(*prev) : -1;
        }
        const std::string* n = find(trailer_, "Size");
        if (!n) throw Fail();
        next_ = (int)toInt(*n);
        if (!xref_.empty()) next_ = std::max(next_, xref_.rbegin()->first + 1);
    }

    // 讀取物件(已修改者回傳修改後的內容)
    Dict& object(int n) {
        auto it = changed_.find(n);
        if (it != changed_.end()) return it->second;
        return cache_.count(n) ? cache_[n] : cache_[n] = read(n);
    }
    void set(int n, const Dict& d) { changed_[n] = d; }
    int create(const Dict& d) {
        changed_[next_] = d;
        return next_++;
    }
    int root() const { return refNumber(find(trailer_, "Root")); }
    int generation(int n) const {
        auto it = xref_.find(n);
        return it == xref_.end() ? 0 : it->second.gen;
    }
    std::string refTo(int n) const { return ref(n, generation(n)); }

    std::string output() const {
        std::string o = "\r\n";
        std::map<int, size_t> offsets;
        for (auto& kv : changed_) {
            offsets[kv.first] = size_ + o.size();
            o += std::to_string(kv.first) + " " + std::to_string(generation(kv.first)) + " obj\r\n" + text(kv.second) + "\r\nendobj\r\n";
        }
        size_t xref = size_ + o.size();
        o += "xref\r\n";
        for (auto& kv : offsets) {
            char line[64];
            snprintf(line, sizeof line, "%d 1\r\n%010llu %05d n\r\n", kv.first, (unsigned long long)kv.second, generation(kv.first));
            o += line;
        }
        Dict t = trailer_;
        put(t, "Size", std::to_string(next_));
        put(t, "Prev", std::to_string(start_));
        return o + "trailer\r\n" + text(t) + "\r\nstartxref\r\n" + std::to_string(xref) + "\r\n%%EOF\r\n";
    }

    long long intValue(const Dict& d, const char* key) {
        const std::string* v = find(d, key);
        if (!v) return 0;
        int n = refNumber(v);
        if (n >= 0) return Scanner(at(n), data_ + size_).number();
        return toInt(*v);
    }

    static long long toInt(const std::string& s) {
        char* e;
        long long v = strtoll(s.c_str(), &e, 10);
        if (e == s.c_str()) throw Fail();
        return v;
    }

private:
    struct Entry { long long offset; int gen; };

    Scanner scan(long long pos) const {
        if (pos < 0 || pos >= (long long)size_) throw Fail();
        return Scanner(data_ + pos, data_ + size_);
    }
    const char* at(int n) const {
        auto it = xref_.find(n);
        if (it == xref_.end() || it->second.offset < 0) throw Fail();
        Scanner s = scan(it->second.offset);
        if (s.number() != n) throw Fail();
        s.number();
        if (!s.word("obj")) throw Fail();
        return s.pos();
    }
    Dict read(int n) const { return Scanner(at(n), data_ + size_).dict(); }
    static std::string text(const Dict& d) {
        std::string s = "<<";
        for (auto& kv : d) s += "/" + kv.first + " " + kv.second + "\r\n";
        return s + ">>";
    }

    const char* data_;
    size_t size_;
    long long start_ = 0;
    int next_ = 0;
    Dict trailer_;
    std::map<int, Entry> xref_;
    std::map<int, Dict> cache_, changed_;
};

// 找出指定頁碼對應的頁面物件
void findPages(Editor& e, int node, int& index, const std::set<int>& wanted, std::map<int, int>& out, int depth) {
    if (depth > 64) throw Fail();
    Dict d = e.object(node);
    const std::string* kids = find(d, "Kids");
    if (!kids) {
        if (wanted.count(index)) out[index] = node;
        index++;
        return;
    }
    int count = (int)e.intValue(d, "Count");
    auto it = wanted.lower_bound(index);
    if (count > 0 && (it == wanted.end() || *it >= index + count)) {  // 這個分支沒有需要的頁
        index += count;
        return;
    }
    Scanner s(kids->data(), kids->data() + kids->size());
    if (!s.word("[")) throw Fail();
    while (!s.word("]")) {
        std::string v = s.value(0);
        int n = refNumber(&v);
        if (n < 0) throw Fail();
        findPages(e, n, index, wanted, out, depth + 1);
    }
}

std::string hexTitle(const std::wstring& t) {
    std::string s = "<FEFF";
    char b[8];
    for (wchar_t c : t) {
        snprintf(b, sizeof b, "%04X", (unsigned)c & 0xFFFF);
        s += b;
    }
    return s + ">";
}

std::string build(const char* data, size_t size, const std::vector<Bookmark>& marks, int groupIndex) {
    Editor e(data, size);
    int root = e.root();
    if (root < 0) throw Fail();
    Dict catalog = e.object(root);

    std::set<int> wanted;
    for (auto& m : marks) wanted.insert(m.page);
    std::map<int, int> pages;
    int index = 0, tree = refNumber(find(catalog, "Pages"));
    if (tree < 0) throw Fail();
    findPages(e, tree, index, wanted, pages, 0);
    if (pages.size() != wanted.size()) throw Fail();

    const std::string* raw = find(catalog, "Outlines");
    int outlines = refNumber(raw);
    if (raw && *raw != "null" && outlines < 0) throw Fail();
    if (outlines < 0) {
        outlines = e.create({{"Type", "/Outlines"}});
        put(catalog, "Outlines", ref(outlines));
        e.set(root, catalog);
    }
    Dict top = e.object(outlines);

    int group = -1;
    if (groupIndex >= 0) {
        group = refNumber(find(top, "First"));
        for (int i = 0; i < groupIndex && group >= 0; i++) group = refNumber(find(e.object(group), "Next"));
        if (group < 0) throw Fail();
    }
    long long visible = std::max(0LL, e.intValue(top, "Count"));
    if (group >= 0) visible -= 1 + std::max(0LL, e.intValue(e.object(group), "Count"));

    if (marks.empty()) {
        if (group < 0) return {};
        Dict g = e.object(group);
        int prev = refNumber(find(g, "Prev")), next = refNumber(find(g, "Next"));
        auto link = [&](int item, const char* key, const char* topKey, int target) {
            Dict d = item >= 0 ? e.object(item) : top;
            const char* k = item >= 0 ? key : topKey;
            if (target >= 0) put(d, k, e.refTo(target));
            else drop(d, k);
            if (item >= 0) e.set(item, d);
            else top = d;
        };
        link(prev, "Next", "First", next);
        link(next, "Prev", "Last", prev);
    } else {
        Dict g;
        if (group >= 0) {
            g = e.object(group);
        } else {
            g = {{"Title", hexTitle(kBookmarkGroup)}, {"Parent", e.refTo(outlines)}};
            int last = refNumber(find(top, "Last"));
            if (last >= 0) put(g, "Prev", e.refTo(last));
            group = e.create(g);
            if (last >= 0) {
                Dict l = e.object(last);
                put(l, "Next", ref(group));
                e.set(last, l);
            } else {
                put(top, "First", ref(group));
            }
            put(top, "Last", ref(group));
        }
        std::vector<int> ids;
        for (size_t i = 0; i < marks.size(); i++) ids.push_back(e.create({}));
        for (size_t i = 0; i < marks.size(); i++) {
            Dict d{{"Title", hexTitle(marks[i].title)},
                   {"Parent", e.refTo(group)},
                   {"Dest", "[" + e.refTo(pages[marks[i].page]) + " /Fit]"}};
            if (i) put(d, "Prev", ref(ids[i - 1]));
            if (i + 1 < ids.size()) put(d, "Next", ref(ids[i + 1]));
            e.set(ids[i], d);
        }
        put(g, "First", ref(ids.front()));
        put(g, "Last", ref(ids.back()));
        put(g, "Count", std::to_string(ids.size()));
        e.set(group, g);
        visible += 1 + (long long)ids.size();
    }
    if (visible > 0) put(top, "Count", std::to_string(visible));
    else drop(top, "Count");
    e.set(outlines, top);
    return e.output();
}

}  // namespace

bool writeBookmarks(const std::wstring& file, const std::vector<Bookmark>& marks, int groupIndex) {
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    std::string extra;
    bool ok = false;
    HANDLE map = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (map) {
        if (auto* data = (const char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) {
            try {
                extra = build(data, (size_t)size.QuadPart, marks, groupIndex);
                ok = true;
            } catch (const Fail&) {
            }
            UnmapViewOfFile(data);
        }
        CloseHandle(map);
    }
    if (ok && !extra.empty()) {
        DWORD n = 0;
        LARGE_INTEGER zero{};
        ok = SetFilePointerEx(f, zero, nullptr, FILE_END) && WriteFile(f, extra.data(), (DWORD)extra.size(), &n, nullptr) &&
             n == extra.size() && FlushFileBuffers(f);
    }
    CloseHandle(f);
    return ok;
}
