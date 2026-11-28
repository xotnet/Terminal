// vlad_terminal.cpp - Vlad Terminal using SFML 2.5/2.6
//
// Build:
//   g++ -std=c++11 -O2 vlad_terminal.cpp -o vlad-terminal -lsfml-graphics -lsfml-window -lsfml-system -lutil
//
// Mouse:
//   Left-click and drag    - select text
//   Mouse wheel            - scrollback (arrow keys in less/vim)
//   Click a tab to switch; click its "x" or middle-click to close; "+" adds a tab
//   Click a notification   - dismiss it
//
// Keyboard shortcuts:
//   Ctrl+,                     - open shortcut settings
//   Ctrl+Shift+T               - open a new tab in the current directory
//   Ctrl+Shift+W               - close the current tab
//   Ctrl+Tab / Ctrl+PgDn       - next tab
//   Ctrl+Shift+Tab / Ctrl+PgUp - previous tab
//   Ctrl+Shift+C               - copy selection
//   Ctrl+Shift+V               - paste from clipboard
//   Ctrl+Shift+K               - SIGKILL the foreground process in the current tab
//   Shift+PgUp/PgDn            - scrollback by one page
//   Shift+Home/End             - scroll to the start of history / current output
//
// Notifications:
//   notify_term("Title", "Text");                // from code
//   printf '\e]777;notify;Title;Text\a'          // from any terminal program
//   printf '\e]9;Text\a'
//
// Settings are stored in $XDG_CONFIG_HOME/vlad-terminal/ (or ~/.config/...).
// Window position and shortcuts are stored in position.conf and macros.conf.
// The selected font and size are stored in font.conf and font-size.conf;
// the selected font takes precedence over VLAD_TERMINAL_FONT (or SFTERM_FONT).
// The terminal palette is stored in colors.conf.
// A user-scoped desktop entry and SVG icon are regenerated at startup.

#include <SFML/Graphics.hpp>
#include <SFML/Window.hpp>
#include <SFML/System.hpp>

#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <deque>
#include <algorithm>
#include <math.h>
#include <set>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Constants and colors
// ---------------------------------------------------------------------------

static const int      DEFAULT_FONT_SIZE = 16;
static const int      MIN_FONT_SIZE = 8;
static const int      MAX_FONT_SIZE = 32;
static const int      TAB_FONT_SIZE = 13;
static const int      TAB_H = 28;           // tab bar height
static const int      TAB_CLOSE_W = 22;     // width of the tab close button
static const int      THEME_COLOR_COUNT = 20;
static const unsigned DEFAULT_W = 800;
static const unsigned DEFAULT_H = 480;
static const size_t   SCROLLBACK_MAX = 5000;   // scrollback lines per tab
static const int      BLINK_MS = 530;          // cursor blink half-period

static const sf::Color DEFAULT_FG(204, 204, 204);
static const sf::Color DEFAULT_BG(18, 18, 18);
static const sf::Color DEFAULT_SEL_BG(58, 90, 150);
static const sf::Color DEFAULT_CURSOR_COLOR(220, 220, 220);

static sf::Color DEF_FG(204, 204, 204);
static sf::Color DEF_BG(18, 18, 18);
static sf::Color SEL_BG(58, 90, 150);
static sf::Color CURSOR_COLOR(220, 220, 220);

static sf::Color ANSI_COLORS[16] = {
    sf::Color(0, 0, 0),       sf::Color(205, 49, 49),
    sf::Color(13, 188, 121),  sf::Color(229, 229, 16),
    sf::Color(36, 114, 200),  sf::Color(188, 63, 188),
    sf::Color(17, 168, 205),  sf::Color(229, 229, 229),
    sf::Color(102, 102, 102), sf::Color(241, 76, 76),
    sf::Color(35, 209, 139),  sf::Color(245, 245, 67),
    sf::Color(59, 142, 234),  sf::Color(214, 112, 214),
    sf::Color(41, 184, 219),  sf::Color(255, 255, 255)
};
static const sf::Color DEFAULT_ANSI_COLORS[16] = {
    sf::Color(0, 0, 0),       sf::Color(205, 49, 49),
    sf::Color(13, 188, 121),  sf::Color(229, 229, 16),
    sf::Color(36, 114, 200),  sf::Color(188, 63, 188),
    sf::Color(17, 168, 205),  sf::Color(229, 229, 229),
    sf::Color(102, 102, 102), sf::Color(241, 76, 76),
    sf::Color(35, 209, 139),  sf::Color(245, 245, 67),
    sf::Color(59, 142, 234),  sf::Color(214, 112, 214),
    sf::Color(41, 184, 219),  sf::Color(255, 255, 255)
};

static sf::Color PaletteColor(int n)
{
    static const int lv[6] = {0, 95, 135, 175, 215, 255};
    if (n < 0) n = 0;
    if (n < 16) return ANSI_COLORS[n];
    if (n < 232) {
        n -= 16;
        return sf::Color((sf::Uint8)lv[n / 36], (sf::Uint8)lv[(n / 6) % 6],
                         (sf::Uint8)lv[n % 6]);
    }
    if (n < 256) {
        int g = 8 + (n - 232) * 10;
        return sf::Color((sf::Uint8)g, (sf::Uint8)g, (sf::Uint8)g);
    }
    return DEF_FG;
}

static sf::Color GetThemeColor(int index)
{
    if (index == 0) return DEF_FG;
    if (index == 1) return DEF_BG;
    if (index == 2) return SEL_BG;
    if (index >= 3 && index < 19) return ANSI_COLORS[index - 3];
    if (index == 19) return CURSOR_COLOR;
    return DEFAULT_FG;
}

static void SetThemeColor(int index, const sf::Color &color)
{
    if (index == 0) DEF_FG = color;
    else if (index == 1) DEF_BG = color;
    else if (index == 2) SEL_BG = color;
    else if (index >= 3 && index < 19) ANSI_COLORS[index - 3] = color;
    else if (index == 19) CURSOR_COLOR = color;
}

static void ResetThemeColors()
{
    DEF_FG = DEFAULT_FG;
    DEF_BG = DEFAULT_BG;
    SEL_BG = DEFAULT_SEL_BG;
    CURSOR_COLOR = DEFAULT_CURSOR_COLOR;
    for (int i = 0; i < 16; i++) ANSI_COLORS[i] = DEFAULT_ANSI_COLORS[i];
}

static const char *ThemeColorName(int index)
{
    static const char *names[THEME_COLOR_COUNT] = {
        "Default foreground", "Default background", "Selection",
        "ANSI 0 - Black", "ANSI 1 - Red", "ANSI 2 - Green",
        "ANSI 3 - Yellow", "ANSI 4 - Blue", "ANSI 5 - Magenta",
        "ANSI 6 - Cyan", "ANSI 7 - White", "ANSI 8 - Bright black",
        "ANSI 9 - Bright red", "ANSI 10 - Bright green",
        "ANSI 11 - Bright yellow", "ANSI 12 - Bright blue",
        "ANSI 13 - Bright magenta", "ANSI 14 - Bright cyan",
        "ANSI 15 - Bright white", "Cursor"
    };
    return index >= 0 && index < THEME_COLOR_COUNT ? names[index] : "";
}
static void AppendUtf8(std::string &s, sf::Uint32 u)
{
    if (u < 0x80) {
        s += (char)u;
    } else if (u < 0x800) {
        s += (char)(0xC0 | (u >> 6));
        s += (char)(0x80 | (u & 0x3F));
    } else if (u < 0x10000) {
        s += (char)(0xE0 | (u >> 12));
        s += (char)(0x80 | ((u >> 6) & 0x3F));
        s += (char)(0x80 | (u & 0x3F));
    } else {
        s += (char)(0xF0 | (u >> 18));
        s += (char)(0x80 | ((u >> 12) & 0x3F));
        s += (char)(0x80 | ((u >> 6) & 0x3F));
        s += (char)(0x80 | (u & 0x3F));
    }
}

// Show a notification (may be called from any thread). Implementation below.
void notify_term(const char *header, const char *text);

// ---------------------------------------------------------------------------
// Screen buffer
// ---------------------------------------------------------------------------

struct Cell {
    sf::Uint32 ch;
    sf::Color  fg, bg;
};

struct Pen {
    sf::Color fg, bg;
    bool      reverse;
    void Reset() { fg = DEF_FG; bg = DEF_BG; reverse = false; }
};

static void ReplaceMappedColor(sf::Color &value, const sf::Color *oldColors,
                               const sf::Color *newColors, int count)
{
    const sf::Color original = value;
    for (int i = 0; i < count; i++) {
        if (original == oldColors[i]) {
            value = newColors[i];
            return;
        }
    }
}

static void ReplaceMappedCellColors(Cell &cell, const sf::Color *oldColors,
                                    const sf::Color *newColors, int count)
{
    ReplaceMappedColor(cell.fg, oldColors, newColors, count);
    ReplaceMappedColor(cell.bg, oldColors, newColors, count);
}

static void ReplaceMappedPenColors(Pen &pen, const sf::Color *oldColors,
                                   const sf::Color *newColors, int count)
{
    ReplaceMappedColor(pen.fg, oldColors, newColors, count);
    ReplaceMappedColor(pen.bg, oldColors, newColors, count);
}

static Cell DefaultCell()
{
    Cell c;
    c.ch = ' ';
    c.fg = DEF_FG;
    c.bg = DEF_BG;
    return c;
}

class Screen {
public:
    int  cols, rows;
    int  cx, cy;
    bool wrapPending;
    bool cursorVisible;
    int  top, bottom;           // scroll region (inclusive)
    int  scrollDelta;           // lines added to scrollback since the previous frame
    long long scrollTotal;      // total lines added to scrollback
    bool keepHistory;           // false on alternate screen (less, vim)
    Pen  pen;
    std::vector<Cell> cells;
    std::deque<std::vector<Cell> > history;   // oldest line first

    Screen()
    {
        cols = rows = 0;
        cx = cy = 0;
        wrapPending = false;
        cursorVisible = true;
        top = bottom = 0;
        scrollDelta = 0;
        scrollTotal = 0;
        keepHistory = true;
        pen.Reset();
    }

    Cell &At(int x, int y) { return cells[(size_t)y * cols + x]; }
    const Cell &At(int x, int y) const { return cells[(size_t)y * cols + x]; }

    Cell Blank() const
    {
        Cell c = DefaultCell();
        c.bg = pen.bg;
        return c;
    }

    void ReplaceColor(const sf::Color &oldColor, const sf::Color &newColor)
    {
        ReplaceColors(&oldColor, &newColor, 1);
    }

    void ReplaceColors(const sf::Color *oldColors, const sf::Color *newColors,
                       int count)
    {
        for (size_t i = 0; i < cells.size(); i++)
            ReplaceMappedCellColors(cells[i], oldColors, newColors, count);
        for (size_t i = 0; i < history.size(); i++)
            for (size_t x = 0; x < history[i].size(); x++)
                ReplaceMappedCellColors(history[i][x], oldColors, newColors, count);
        ReplaceMappedPenColors(pen, oldColors, newColors, count);
    }

    void Resize(int c, int r)
    {
        if (c < 1) c = 1;
        if (r < 1) r = 1;
        if (c == cols && r == rows) return;

        std::vector<Cell> n((size_t)c * r, DefaultCell());
        int shift = 0;
        if (cy >= r) shift = cy - r + 1;      // keep the cursor visible
        if (shift > 0 && keepHistory) {       // move scrolled-off lines into history
            PushHistory(shift);
            scrollDelta += shift;
        }
        for (int y = 0; y < r; y++) {
            int oy = y + shift;
            if (oy >= rows) break;
            int w = c < cols ? c : cols;
            for (int x = 0; x < w; x++)
                n[(size_t)y * c + x] = cells[(size_t)oy * cols + x];
        }
        cells.swap(n);
        cols = c;
        rows = r;
        cy -= shift;
        top = 0;
        bottom = rows - 1;
        MoveTo(cx, cy);
    }

    void MoveTo(int x, int y)
    {
        if (x < 0) x = 0;
        if (x >= cols) x = cols - 1;
        if (y < 0) y = 0;
        if (y >= rows) y = rows - 1;
        cx = x;
        cy = y;
        wrapPending = false;
    }

    void ClearCells(int y, int x0, int x1)       // [x0, x1)
    {
        Cell b = Blank();
        if (x0 < 0) x0 = 0;
        if (x1 > cols) x1 = cols;
        for (int x = x0; x < x1; x++) At(x, y) = b;
    }

    void EraseAll()
    {
        for (int y = 0; y < rows; y++) ClearCells(y, 0, cols);
    }

    // Move the first n screen lines to the end of scrollback.
    void PushHistory(int n)
    {
        for (int y = 0; y < n && y < rows; y++) {
            long from = (long)y * cols;
            history.push_back(std::vector<Cell>(cells.begin() + from,
                                                cells.begin() + from + cols));
            if (history.size() > SCROLLBACK_MAX) history.pop_front();
            scrollTotal++;
        }
    }

    // Get a line by absolute number (scrollback followed by the screen).
    // Returns NULL if the line is no longer available. width receives its cell count.
    const Cell *LineAt(long long line, int *width) const
    {
        long long first = scrollTotal - (long long)history.size();
        if (line < first) return NULL;
        if (line < scrollTotal) {
            const std::vector<Cell> &h = history[(size_t)(line - first)];
            if (h.empty()) return NULL;
            *width = (int)h.size();
            return &h[0];
        }
        long long y = line - scrollTotal;
        if (y >= rows) return NULL;
        *width = cols;
        return &cells[(size_t)y * cols];
    }

    void ScrollUp(int t, int b, int n)
    {
        if (n > b - t + 1) n = b - t + 1;
        if (n <= 0) return;
        if (t == 0 && b == rows - 1 && keepHistory) {
            PushHistory(n);                   // move top lines into scrollback
            scrollDelta += n;
        }
        for (int y = t; y <= b - n; y++)
            for (int x = 0; x < cols; x++) At(x, y) = At(x, y + n);
        for (int y = b - n + 1; y <= b; y++) ClearCells(y, 0, cols);
    }

    void ScrollDown(int t, int b, int n)
    {
        if (n > b - t + 1) n = b - t + 1;
        if (n <= 0) return;
        for (int y = b; y >= t + n; y--)
            for (int x = 0; x < cols; x++) At(x, y) = At(x, y - n);
        for (int y = t; y < t + n; y++) ClearCells(y, 0, cols);
    }

    void LineFeed()
    {
        wrapPending = false;
        if (cy == bottom) ScrollUp(top, bottom, 1);
        else if (cy < rows - 1) cy++;
    }

    void ReverseIndex()
    {
        wrapPending = false;
        if (cy == top) ScrollDown(top, bottom, 1);
        else if (cy > 0) cy--;
    }

    void Put(sf::Uint32 ch)
    {
        if (wrapPending) {
            cx = 0;
            LineFeed();
        }
        Cell &c = At(cx, cy);
        c.ch = ch;
        if (pen.reverse) { c.fg = pen.bg; c.bg = pen.fg; }
        else             { c.fg = pen.fg; c.bg = pen.bg; }
        if (cx < cols - 1) cx++;
        else wrapPending = true;
    }

    void EraseDisplay(int mode)
    {
        if (mode == 0) {
            ClearCells(cy, cx, cols);
            for (int y = cy + 1; y < rows; y++) ClearCells(y, 0, cols);
        } else if (mode == 1) {
            for (int y = 0; y < cy; y++) ClearCells(y, 0, cols);
            ClearCells(cy, 0, cx + 1);
        } else {
            EraseAll();
            if (mode == 3) history.clear();   // CSI 3 J - clear scrollback as well
        }
    }

    void EraseLine(int mode)
    {
        if (mode == 0)      ClearCells(cy, cx, cols);
        else if (mode == 1) ClearCells(cy, 0, cx + 1);
        else                ClearCells(cy, 0, cols);
    }

    void InsertChars(int n)
    {
        if (n > cols - cx) n = cols - cx;
        for (int x = cols - 1; x >= cx + n; x--) At(x, cy) = At(x - n, cy);
        ClearCells(cy, cx, cx + n);
    }

    void DeleteChars(int n)
    {
        if (n > cols - cx) n = cols - cx;
        for (int x = cx; x < cols - n; x++) At(x, cy) = At(x + n, cy);
        ClearCells(cy, cols - n, cols);
    }

    void EraseChars(int n)
    {
        ClearCells(cy, cx, cx + n);
    }

    void InsertLines(int n)
    {
        if (cy < top || cy > bottom) return;
        ScrollDown(cy, bottom, n);
        cx = 0;
        wrapPending = false;
    }

    void DeleteLines(int n)
    {
        if (cy < top || cy > bottom) return;
        ScrollUp(cy, bottom, n);
        cx = 0;
        wrapPending = false;
    }
};

// ---------------------------------------------------------------------------
// Escape sequence parser (xterm / VT100 subset)
// ---------------------------------------------------------------------------

enum ParserState {
    ST_GROUND, ST_ESC, ST_CSI, ST_OSC, ST_OSC_ESC, ST_SKIP1
};

class Terminal {
public:
    enum { MAXP = 16 };

    Screen      scr;
    std::string reply;          // terminal replies to the program (DSR, DA)
    std::string title;          // title from OSC 0/2
    bool        appCursor;      // DECCKM: arrows use ESC O A

    Terminal()
    {
        state = ST_GROUND;
        np = 0;
        cur = -1;
        prefix = 0;
        inter = false;
        utf8Acc = 0;
        utf8Left = 0;
        appCursor = false;
        savedX = savedY = 0;
        savedPen.Reset();
        inAlt = false;
        altCx = altCy = 0;
        altPen.Reset();
    }

    void Resize(int c, int r) { scr.Resize(c, r); }
    bool InAlt() const { return inAlt; }

    void ReplaceColor(const sf::Color &oldColor, const sf::Color &newColor)
    {
        ReplaceColors(&oldColor, &newColor, 1);
    }

    void ReplaceColors(const sf::Color *oldColors, const sf::Color *newColors,
                       int count)
    {
        scr.ReplaceColors(oldColors, newColors, count);
        for (size_t i = 0; i < altCells.size(); i++)
            ReplaceMappedCellColors(altCells[i], oldColors, newColors, count);
        ReplaceMappedPenColors(savedPen, oldColors, newColors, count);
        ReplaceMappedPenColors(altPen, oldColors, newColors, count);
    }

    void Feed(const char *buf, int n)
    {
        for (int i = 0; i < n; i++) Byte((unsigned char)buf[i]);
    }

private:
    int          state;
    int          par[MAXP];
    int          np;
    int          cur;
    unsigned     prefix;
    bool         inter;
    std::string  osc;
    unsigned     utf8Acc;
    int          utf8Left;
    int          savedX, savedY;
    Pen          savedPen;
    bool         inAlt;
    std::vector<Cell> altCells;
    int          altCx, altCy;
    Pen          altPen;

    void Byte(unsigned c)
    {
        switch (state) {
        case ST_GROUND:  Ground(c); break;
        case ST_ESC:     Escape(c); break;
        case ST_CSI:     Csi(c); break;
        case ST_OSC:
            if (c == 0x07) EndOsc();
            else if (c == 0x1b) state = ST_OSC_ESC;
            else if (osc.size() < 1200) osc.push_back((char)c);
            break;
        case ST_OSC_ESC: EndOsc(); break;
        case ST_SKIP1:   state = ST_GROUND; break;
        }
    }

    void EndOsc()
    {
        state = ST_GROUND;
        if (osc.size() >= 2 && (osc[0] == '0' || osc[0] == '2') && osc[1] == ';') {
            title = osc.substr(2);
        } else if (osc.compare(0, 11, "777;notify;") == 0) {
            // OSC 777;notify;<title>;<text>
            std::string rest = osc.substr(11);
            size_t p = rest.find(';');
            std::string head = rest.substr(0, p);
            std::string body = (p == std::string::npos) ? "" : rest.substr(p + 1);
            notify_term(head.c_str(), body.c_str());
        } else if (osc.compare(0, 2, "9;") == 0) {
            // OSC 9;<text>  (iTerm2-style)
            notify_term("Terminal vlad", osc.c_str() + 2);
        }
        osc.clear();
    }

    void Control(unsigned c)
    {
        switch (c) {
        case '\n': case 0x0b: case 0x0c:
            scr.LineFeed();
            break;
        case '\r':
            scr.cx = 0;
            scr.wrapPending = false;
            break;
        case '\b':
            if (scr.cx > 0) scr.cx--;
            scr.wrapPending = false;
            break;
        case '\t': {
            int nx = (scr.cx / 8 + 1) * 8;
            if (nx > scr.cols - 1) nx = scr.cols - 1;
            scr.cx = nx;
            scr.wrapPending = false;
            break;
        }
        default:
            break;
        }
    }

    void Ground(unsigned c)
    {
        if (c == 0x1b) { state = ST_ESC; utf8Left = 0; return; }
        if (c < 0x20 || c == 0x7f) { Control(c); return; }
        if (c < 0x80) { utf8Left = 0; scr.Put(c); return; }

        if ((c & 0xC0) == 0x80) {                    // UTF-8 continuation byte
            if (utf8Left > 0) {
                utf8Acc = (utf8Acc << 6) | (c & 0x3F);
                if (--utf8Left == 0) scr.Put(utf8Acc);
            }
        } else if ((c & 0xE0) == 0xC0) { utf8Acc = c & 0x1F; utf8Left = 1; }
        else if ((c & 0xF0) == 0xE0)   { utf8Acc = c & 0x0F; utf8Left = 2; }
        else if ((c & 0xF8) == 0xF0)   { utf8Acc = c & 0x07; utf8Left = 3; }
    }

    void ResetCsi()
    {
        np = 0;
        cur = -1;
        prefix = 0;
        inter = false;
    }

    void Escape(unsigned c)
    {
        state = ST_GROUND;
        switch (c) {
        case '[': state = ST_CSI; ResetCsi(); break;
        case ']': state = ST_OSC; osc.clear(); break;
        case '(': case ')': case '*': case '+': state = ST_SKIP1; break;
        case '7': savedX = scr.cx; savedY = scr.cy; savedPen = scr.pen; break;
        case '8': scr.MoveTo(savedX, savedY); scr.pen = savedPen; break;
        case 'M': scr.ReverseIndex(); break;
        case 'D': scr.LineFeed(); break;
        case 'E': scr.cx = 0; scr.LineFeed(); break;
        case 'c':
            scr.pen.Reset();
            scr.top = 0;
            scr.bottom = scr.rows - 1;
            scr.EraseAll();
            scr.MoveTo(0, 0);
            scr.cursorVisible = true;
            appCursor = false;
            break;
        default: break;
        }
    }

    void PushParam()
    {
        if (np < MAXP) par[np++] = cur;
        cur = -1;
    }

    int Param(int i, int def) const
    {
        if (i >= np || par[i] < 0) return def;
        return par[i];
    }

    int Count(int i) const
    {
        int v = Param(i, 1);
        return v < 1 ? 1 : v;
    }

    void Csi(unsigned c)
    {
        if (c == 0x1b) { state = ST_ESC; return; }
        if (c < 0x20)  { Control(c); return; }
        if (c >= '0' && c <= '9') {
            cur = (cur < 0 ? 0 : cur) * 10 + (int)(c - '0');
            if (cur > 100000) cur = 100000;
            return;
        }
        if (c == ';' || c == ':') { PushParam(); return; }
        if (c >= 0x3c && c <= 0x3f) { prefix = c; return; }
        if (c >= 0x20 && c <= 0x2f) { inter = true; return; }
        if (c >= 0x40 && c <= 0x7e) {
            PushParam();
            state = ST_GROUND;
            if (!inter) Dispatch(c);
            return;
        }
        state = ST_GROUND;
    }

    void Sgr()
    {
        Pen &p = scr.pen;
        for (int i = 0; i < np; i++) {
            int v = Param(i, 0);
            if (v == 0)                  p.Reset();
            else if (v == 7)             p.reverse = true;
            else if (v == 27)            p.reverse = false;
            else if (v >= 30 && v <= 37) p.fg = PaletteColor(v - 30);
            else if (v == 39)            p.fg = DEF_FG;
            else if (v >= 40 && v <= 47) p.bg = PaletteColor(v - 40);
            else if (v == 49)            p.bg = DEF_BG;
            else if (v >= 90 && v <= 97)   p.fg = PaletteColor(v - 90 + 8);
            else if (v >= 100 && v <= 107) p.bg = PaletteColor(v - 100 + 8);
            else if (v == 38 || v == 48) {
                sf::Color col;
                bool ok = false;
                int mode = Param(i + 1, 0);
                if (mode == 5) {
                    col = PaletteColor(Param(i + 2, 0));
                    i += 2;
                    ok = true;
                } else if (mode == 2) {
                    col = sf::Color((sf::Uint8)(Param(i + 2, 0) & 255),
                                    (sf::Uint8)(Param(i + 3, 0) & 255),
                                    (sf::Uint8)(Param(i + 4, 0) & 255));
                    i += 4;
                    ok = true;
                }
                if (ok) {
                    if (v == 38) p.fg = col;
                    else         p.bg = col;
                }
            }
        }
    }

    void AltScreen(bool on)
    {
        if (on && !inAlt) {
            altCells = scr.cells;
            altCx = scr.cx;
            altCy = scr.cy;
            altPen = scr.pen;
            inAlt = true;
            scr.keepHistory = false;
            scr.pen.Reset();
            scr.EraseAll();
            scr.MoveTo(0, 0);
        } else if (!on && inAlt) {
            if (altCells.size() == scr.cells.size()) scr.cells = altCells;
            else { scr.pen.Reset(); scr.EraseAll(); }
            scr.MoveTo(altCx, altCy);
            scr.pen = altPen;
            inAlt = false;
            scr.keepHistory = true;
            altCells.clear();
        }
    }

    void DecMode(unsigned c)
    {
        if (c != 'h' && c != 'l') return;
        bool on = (c == 'h');
        for (int i = 0; i < np; i++) {
            int v = Param(i, 0);
            if (v == 25)      scr.cursorVisible = on;
            else if (v == 1)  appCursor = on;
            else if (v == 47 || v == 1047 || v == 1049) AltScreen(on);
        }
    }

    void Dispatch(unsigned c)
    {
        Screen &s = scr;
        if (prefix == '?') { DecMode(c); return; }
        if (prefix != 0) return;

        switch (c) {
        case 'A': s.MoveTo(s.cx, s.cy - Count(0)); break;
        case 'B': s.MoveTo(s.cx, s.cy + Count(0)); break;
        case 'C': s.MoveTo(s.cx + Count(0), s.cy); break;
        case 'D': s.MoveTo(s.cx - Count(0), s.cy); break;
        case 'E': s.MoveTo(0, s.cy + Count(0)); break;
        case 'F': s.MoveTo(0, s.cy - Count(0)); break;
        case 'G': s.MoveTo(Param(0, 1) - 1, s.cy); break;
        case 'H': case 'f':
            s.MoveTo(Param(1, 1) - 1, Param(0, 1) - 1);
            break;
        case 'd': s.MoveTo(s.cx, Param(0, 1) - 1); break;
        case 'J': s.EraseDisplay(Param(0, 0)); break;
        case 'K': s.EraseLine(Param(0, 0)); break;
        case '@': s.InsertChars(Count(0)); break;
        case 'P': s.DeleteChars(Count(0)); break;
        case 'X': s.EraseChars(Count(0)); break;
        case 'L': s.InsertLines(Count(0)); break;
        case 'M': s.DeleteLines(Count(0)); break;
        case 'S': s.ScrollUp(s.top, s.bottom, Count(0)); break;
        case 'T': s.ScrollDown(s.top, s.bottom, Count(0)); break;
        case 'm': Sgr(); break;
        case 'r': {
            int t = Param(0, 1) - 1;
            int b = Param(1, s.rows) - 1;
            if (t >= 0 && t < b && b < s.rows) { s.top = t; s.bottom = b; }
            else { s.top = 0; s.bottom = s.rows - 1; }
            s.MoveTo(0, 0);
            break;
        }
        case 's': savedX = s.cx; savedY = s.cy; savedPen = s.pen; break;
        case 'u': s.MoveTo(savedX, savedY); s.pen = savedPen; break;
        case 'n':
            if (Param(0, 0) == 6) {
                char b[32];
                snprintf(b, sizeof b, "\x1b[%d;%dR", s.cy + 1, s.cx + 1);
                reply += b;
            } else if (Param(0, 0) == 5) {
                reply += "\x1b[0n";
            }
            break;
        case 'c':
            if (Param(0, 0) == 0) reply += "\x1b[?6c";
            break;
        default: break;
        }
    }
};

// ---------------------------------------------------------------------------
// Mouse text selection
// ---------------------------------------------------------------------------

class Selection {
public:
    bool      active;       // selection is non-empty and visible
    bool      dragging;     // mouse button is currently held
    int       ax, bx;       // columns: press point / current point
    long long ay, by;       // absolute line numbers (scrollback + screen),
                            // so selection stays in place while scrolling

    Selection() : active(false), dragging(false), ax(0), bx(0), ay(0), by(0) {}

    void Clear() { active = false; dragging = false; }

    void Begin(int x, long long y)
    {
        ax = bx = x;
        ay = by = y;
        active = false;
        dragging = true;
    }

    void Update(int x, long long y)
    {
        if (!dragging) return;
        bx = x;
        by = y;
        if (bx != ax || by != ay) active = true;
    }

    void End() { dragging = false; }

    // Start and end in reading order (inclusive).
    void Normalize(int *x0, long long *y0, int *x1, long long *y1) const
    {
        if (ay < by || (ay == by && ax <= bx)) {
            *x0 = ax; *y0 = ay; *x1 = bx; *y1 = by;
        } else {
            *x0 = bx; *y0 = by; *x1 = ax; *y1 = ay;
        }
    }
};

static bool InSelection(int x, long long y, int x0, long long y0, int x1, long long y1)
{
    if (y < y0 || y > y1) return false;
    if (y == y0 && x < x0) return false;
    if (y == y1 && x > x1) return false;
    return true;
}

static std::string SelectionText(const Screen &s, const Selection &sel)
{
    std::string res;
    if (!sel.active) return res;
    int x0, x1;
    long long y0, y1;
    sel.Normalize(&x0, &y0, &x1, &y1);
    for (long long y = y0; y <= y1; y++) {
        std::string line;
        int rw = 0;
        const Cell *row = s.LineAt(y, &rw);
        if (row) {
            int xs = (y == y0) ? x0 : 0;
            int xe = (y == y1) ? x1 : rw - 1;
            if (xs < 0) xs = 0;
            if (xe >= rw) xe = rw - 1;
            for (int x = xs; x <= xe; x++) AppendUtf8(line, row[x].ch);
        }
        size_t e = line.size();
        while (e > 0 && line[e - 1] == ' ') e--;     // trim trailing spaces
        line.resize(e);
        res += line;
        if (y < y1) res += '\n';
    }
    return res;
}

// ---------------------------------------------------------------------------
// Session: PTY + child shell
// ---------------------------------------------------------------------------

class Session {
public:
    int         fd;
    pid_t       pid;
    bool        alive;
    std::string out;            // pending PTY output

    Session() : fd(-1), pid(-1), alive(false) {}

    bool Start(int cols, int rows, int pxw, int pxh, const std::string &cwd)
    {
        struct winsize ws;
        memset(&ws, 0, sizeof ws);
        ws.ws_col = (unsigned short)cols;
        ws.ws_row = (unsigned short)rows;
        ws.ws_xpixel = (unsigned short)pxw;
        ws.ws_ypixel = (unsigned short)pxh;

        const char *cw = cwd.empty() ? NULL : cwd.c_str();
        pid = forkpty(&fd, NULL, NULL, &ws);
        if (pid < 0) return false;
        if (pid == 0) {
            if (cw && chdir(cw) != 0) { /* non-fatal */ }
            setenv("TERM", "xterm-256color", 1);
            setenv("COLORTERM", "truecolor", 1);
            const char *sh = getenv("SHELL");
            if (!sh || !*sh) sh = "/bin/sh";
            execlp(sh, sh, (char *)NULL);
            _exit(127);
        }

        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

        struct termios t;
        if (tcgetattr(fd, &t) == 0) {
            t.c_iflag |= IUTF8;
            tcsetattr(fd, TCSANOW, &t);
        }
        alive = true;
        return true;
    }

    void Send(const std::string &s) { out += s; Flush(); }

    void Flush()
    {
        while (alive && !out.empty()) {
            ssize_t n = write(fd, out.data(), out.size());
            if (n > 0) out.erase(0, (size_t)n);
            else if (n < 0 && errno == EINTR) continue;
            else break;                      // EAGAIN - retry on the next frame
        }
    }

    bool Pump(Terminal &t)
    {
        if (!alive) return false;
        char buf[16384];
        int total = 0;
        bool changed = false;
        while (alive && total < (1 << 20)) {
            ssize_t n = read(fd, buf, sizeof buf);
            if (n > 0) {
                t.Feed(buf, (int)n);
                total += (int)n;
                changed = true;
            }
            else if (n == 0) alive = false;
            else if (errno == EINTR) continue;
            else if (errno == EAGAIN) break;
            else alive = false;
        }
        if (!t.reply.empty()) {
            out += t.reply;
            t.reply.clear();
        }
        Flush();

        int st;
        if (pid > 0 && waitpid(pid, &st, WNOHANG) == pid) {
            pid = -1;
            alive = false;
        }
        return changed;
    }

    void Resize(int cols, int rows, int pxw, int pxh)
    {
        if (fd < 0) return;
        struct winsize ws;
        memset(&ws, 0, sizeof ws);
        ws.ws_col = (unsigned short)cols;
        ws.ws_row = (unsigned short)rows;
        ws.ws_xpixel = (unsigned short)pxw;
        ws.ws_ypixel = (unsigned short)pxh;
        ioctl(fd, TIOCSWINSZ, &ws);          // the kernel sends SIGWINCH
    }

    // Send SIGKILL to the entire foreground process group.
    void KillForeground()
    {
        if (fd < 0) return;
        pid_t g = tcgetpgrp(fd);
        if (g > 0) kill(-g, SIGKILL);
        else if (pid > 0) kill(pid, SIGKILL);
    }

    std::string Cwd() const
    {
        if (pid <= 0) return "";
        char link[64], path[4096];
        snprintf(link, sizeof link, "/proc/%d/cwd", (int)pid);
        ssize_t n = readlink(link, path, sizeof path - 1);
        if (n <= 0) return "";
        path[n] = 0;
        return path;
    }

    void Stop()
    {
        if (fd >= 0) { close(fd); fd = -1; }   // the kernel sends SIGHUP
        if (pid > 0) {
            kill(pid, SIGHUP);
            waitpid(pid, NULL, WNOHANG);
            pid = -1;
        }
        alive = false;
    }
};

// ---------------------------------------------------------------------------
// Tab = session + screen + selection
// ---------------------------------------------------------------------------

class Tab {
public:
    Session   ses;
    Terminal  term;
    Selection sel;
    int       number;
    int       scrollBack;       // scrollback offset (0 = live output)
    float     smoothScrollBack;

    Tab() : number(0), scrollBack(0), smoothScrollBack(0.f) {}

    std::string Title() const
    {
        if (!term.title.empty()) return term.title;
        char b[32];
        snprintf(b, sizeof b, "Terminal %d", number);
        return b;
    }
};

// ---------------------------------------------------------------------------
// Settings and persistence
// ---------------------------------------------------------------------------

static std::string ConfigBase()
{
    const char *x = getenv("XDG_CONFIG_HOME");
    if (x && *x) return x;
    const char *h = getenv("HOME");
    if (!h || !*h) return "";
    return std::string(h) + "/.config";
}

static void MigrateLegacyConfig()
{
    std::string base = ConfigBase();
    if (base.empty()) return;

    std::string oldPath = base + "/sfterm";
    std::string newPath = base + "/vlad-terminal";
    struct stat info;
    if (stat(newPath.c_str(), &info) == 0) return;
    if (errno != ENOENT) {
        fprintf(stderr, "vlad-terminal: cannot inspect config directory: %s\n",
                strerror(errno));
        return;
    }
    if (stat(oldPath.c_str(), &info) != 0) {
        if (errno != ENOENT)
            fprintf(stderr, "vlad-terminal: cannot inspect legacy config directory: %s\n",
                    strerror(errno));
        return;
    }
    if (!S_ISDIR(info.st_mode)) return;
    if (rename(oldPath.c_str(), newPath.c_str()) != 0)
        fprintf(stderr, "vlad-terminal: cannot migrate config directory: %s\n",
                strerror(errno));
}

static std::string DataBase()
{
    const char *x = getenv("XDG_DATA_HOME");
    if (x && x[0] == '/') return x;
    const char *h = getenv("HOME");
    if (!h || !*h) return "";
    return std::string(h) + "/.local/share";
}

static bool EnsureDirectoryTree(const std::string &path)
{
    if (path.empty() || path[0] != '/') {
        errno = EINVAL;
        return false;
    }

    std::string current = "/";
    size_t start = 1;
    while (start < path.size()) {
        size_t end = path.find('/', start);
        std::string component = path.substr(start,
            end == std::string::npos ? std::string::npos : end - start);
        if (!component.empty()) {
            if (current.size() > 1) current += '/';
            current += component;
            if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST)
                return false;
            struct stat info;
            if (stat(current.c_str(), &info) != 0)
                return false;
            if (!S_ISDIR(info.st_mode)) {
                errno = ENOTDIR;
                return false;
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

static std::string EscapeDesktopExec(const std::string &value)
{
    std::string escaped = "\"";
    for (size_t i = 0; i < value.size(); i++) {
        char c = value[i];
        if (c == '%') {
            escaped += "%%";
        } else {
            if (c == '\\' || c == '"' || c == '`' || c == '$')
                escaped += '\\';
            escaped += c;
        }
    }
    escaped += '"';
    return escaped;
}

static std::string EscapeDesktopValue(const std::string &value)
{
    std::string escaped;
    for (size_t i = 0; i < value.size(); i++) {
        switch (value[i]) {
        case '\\': escaped += "\\\\"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default: escaped += value[i]; break;
        }
    }
    return escaped;
}

static bool WriteAtomicTextFile(const std::string &path,
                                const std::string &contents)
{
    char suffix[48];
    snprintf(suffix, sizeof suffix, ".%d.tmp", (int)getpid());
    std::string tempPath = path + suffix;
    int fd = open(tempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
                  0644);
    if (fd < 0) {
        fprintf(stderr, "vlad-terminal: cannot create %s: %s\n", tempPath.c_str(),
                strerror(errno));
        return false;
    }

    size_t written = 0;
    while (written < contents.size()) {
        ssize_t count = write(fd, contents.data() + written,
                              contents.size() - written);
        if (count > 0) written += (size_t)count;
        else if (count < 0 && errno == EINTR) continue;
        else {
            int error = count == 0 ? EIO : errno;
            close(fd);
            unlink(tempPath.c_str());
            fprintf(stderr, "vlad-terminal: cannot write %s: %s\n", path.c_str(),
                    strerror(error));
            return false;
        }
    }
    if (close(fd) != 0) {
        int error = errno;
        unlink(tempPath.c_str());
        fprintf(stderr, "vlad-terminal: cannot close %s: %s\n", path.c_str(),
                strerror(error));
        return false;
    }
    if (rename(tempPath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tempPath.c_str());
        fprintf(stderr, "vlad-terminal: cannot replace %s: %s\n", path.c_str(),
                strerror(error));
        return false;
    }
    return true;
}

static bool CreateDesktopEntry()
{
    char executable[4096];
    ssize_t length = readlink("/proc/self/exe", executable,
                              sizeof executable - 1);
    if (length <= 0 || (size_t)length >= sizeof executable - 1) {
        fprintf(stderr, "vlad-terminal: cannot determine the executable path: %s\n",
                length < 0 ? strerror(errno) : "path is too long");
        return false;
    }
    executable[length] = 0;
    std::string executablePath(executable);
    if (executablePath.find('\n') != std::string::npos ||
        executablePath.find('\r') != std::string::npos) {
        fprintf(stderr, "vlad-terminal: executable path cannot be used in a desktop entry\n");
        return false;
    }

    std::string base = DataBase();
    if (base.empty()) {
        fprintf(stderr, "vlad-terminal: cannot create a desktop entry: HOME is not set\n");
        return false;
    }
    if (base.find('\n') != std::string::npos ||
        base.find('\r') != std::string::npos) {
        fprintf(stderr, "vlad-terminal: data directory cannot be used in a desktop entry\n");
        return false;
    }
    std::string applicationsDir = base + "/applications";
    std::string iconDir = base + "/icons/hicolor/scalable/apps";
    if (!EnsureDirectoryTree(applicationsDir) || !EnsureDirectoryTree(iconDir)) {
        fprintf(stderr, "vlad-terminal: cannot create application data directories: %s\n",
                strerror(errno));
        return false;
    }

    static const char icon[] =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"128\" height=\"128\" "
        "viewBox=\"0 0 128 128\">"
        "<rect x=\"8\" y=\"12\" width=\"112\" height=\"104\" rx=\"18\" "
        "fill=\"#202632\" stroke=\"#71839f\" stroke-width=\"4\"/>"
        "<path d=\"M29 43l18 15-18 15\" fill=\"none\" stroke=\"#8dc5ff\" "
        "stroke-width=\"8\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>"
        "<path d=\"M57 76h37\" stroke=\"#9be2b1\" stroke-width=\"8\" "
        "stroke-linecap=\"round\"/>"
        "</svg>\n";
    const std::string iconPath = iconDir + "/vlad-terminal.svg";
    if (!WriteAtomicTextFile(iconPath, icon)) return false;

    std::string desktop =
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Terminal vlad\n"
        "Comment=Lightweight terminal emulator\n"
        "Exec=" + EscapeDesktopExec(executablePath) + "\n"
        "TryExec=" + EscapeDesktopExec(executablePath) + "\n"
        "Icon=" + EscapeDesktopValue(iconPath) + "\n"
        "Terminal=false\n"
        "Categories=System;TerminalEmulator;\n"
        "StartupNotify=true\n"
        "StartupWMClass=vlad-terminal\n";
    return WriteAtomicTextFile(applicationsDir + "/vlad-terminal.desktop", desktop);
}

static void LoadThemeColors()
{
    std::string base = ConfigBase();
    if (base.empty()) return;
    std::string path = base + "/vlad-terminal/colors.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return;
    sf::Color colors[THEME_COLOR_COUNT];
    bool valid = true;
    for (int i = 0; i < 19; i++) {
        int r, g, b;
        if (fscanf(f, "%d %d %d", &r, &g, &b) != 3 ||
            r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) {
            valid = false;
            break;
        }
        colors[i] = sf::Color((sf::Uint8)r, (sf::Uint8)g, (sf::Uint8)b);
    }
    colors[19] = DEFAULT_CURSOR_COLOR;
    if (valid) {
        int r, g, b;
        int fields = fscanf(f, "%d %d %d", &r, &g, &b);
        if (fields == 3 && r >= 0 && r <= 255 && g >= 0 && g <= 255 &&
            b >= 0 && b <= 255) {
            colors[19] = sf::Color((sf::Uint8)r, (sf::Uint8)g, (sf::Uint8)b);
        } else if (fields != EOF) {
            valid = false;
        }
    }
    fclose(f);
    if (!valid) {
        fprintf(stderr, "vlad-terminal: invalid color palette in %s\n", path.c_str());
        return;
    }
    for (int i = 0; i < THEME_COLOR_COUNT; i++) SetThemeColor(i, colors[i]);
}

static bool SaveThemeColors()
{
    std::string base = ConfigBase();
    if (base.empty()) {
        fprintf(stderr, "vlad-terminal: cannot save palette: configuration directory is not set\n");
        return false;
    }
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/colors.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) {
        fprintf(stderr, "vlad-terminal: cannot save palette: %s\n",
                strerror(errno));
        return false;
    }
    for (int i = 0; i < THEME_COLOR_COUNT; i++) {
        sf::Color color = GetThemeColor(i);
        fprintf(f, "%u %u %u\n", (unsigned)color.r, (unsigned)color.g,
                (unsigned)color.b);
    }
    if (fclose(f) != 0 || rename(tpath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tpath.c_str());
        fprintf(stderr, "vlad-terminal: cannot save palette: %s\n",
                strerror(error));
        return false;
    }
    return true;
}

static bool LoadSize(unsigned &w, unsigned &h)
{
    std::string base = ConfigBase();
    if (base.empty()) return false;
    std::string path = base + "/vlad-terminal/size.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    unsigned a = 0, b = 0;
    int n = fscanf(f, "%u %u", &a, &b);
    fclose(f);
    if (n != 2 || a < 200 || b < 100 || a > 16000 || b > 16000) return false;
    w = a;
    h = b;
    return true;
}

static void SaveSize(unsigned w, unsigned h)
{
    std::string base = ConfigBase();
    if (base.empty()) return;
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/size.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) return;
    fprintf(f, "%u %u\n", w, h);
    fclose(f);
    rename(tpath.c_str(), path.c_str());
}

static bool LoadPosition(int &x, int &y)
{
    std::string base = ConfigBase();
    if (base.empty()) return false;
    std::string path = base + "/vlad-terminal/position.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    int a = 0, b = 0;
    int n = fscanf(f, "%d %d", &a, &b);
    fclose(f);
    if (n != 2 || a < -100000 || a > 100000 || b < -100000 || b > 100000)
        return false;
    x = a;
    y = b;
    return true;
}

static void SavePosition(int x, int y)
{
    std::string base = ConfigBase();
    if (base.empty()) return;
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/position.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) {
        fprintf(stderr, "vlad-terminal: cannot save window position: %s\n",
                strerror(errno));
        return;
    }
    fprintf(f, "%d %d\n", x, y);
    if (fclose(f) != 0 || rename(tpath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tpath.c_str());
        fprintf(stderr, "vlad-terminal: cannot save window position: %s\n",
                strerror(error));
    }
}

static std::string LoadFontPath()
{
    std::string base = ConfigBase();
    if (base.empty()) return "";
    std::string path = base + "/vlad-terminal/font.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return "";
    char buf[4096];
    if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
    fclose(f);
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        buf[--len] = 0;
    return std::string(buf);
}

static bool SaveFontPath(const std::string &fontPath)
{
    std::string base = ConfigBase();
    if (base.empty()) {
        fprintf(stderr, "vlad-terminal: cannot save font: configuration directory is not set\n");
        return false;
    }
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/font.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) {
        fprintf(stderr, "vlad-terminal: cannot save font: %s\n", strerror(errno));
        return false;
    }
    fprintf(f, "%s\n", fontPath.c_str());
    if (fclose(f) != 0 || rename(tpath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tpath.c_str());
        fprintf(stderr, "vlad-terminal: cannot save font: %s\n", strerror(error));
        return false;
    }
    return true;
}

static int LoadFontSize()
{
    std::string base = ConfigBase();
    if (base.empty()) return DEFAULT_FONT_SIZE;
    std::string path = base + "/vlad-terminal/font-size.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return DEFAULT_FONT_SIZE;
    int size = 0;
    int n = fscanf(f, "%d", &size);
    fclose(f);
    return n == 1 && size >= MIN_FONT_SIZE && size <= MAX_FONT_SIZE
        ? size : DEFAULT_FONT_SIZE;
}

static bool SaveFontSize(int size)
{
    std::string base = ConfigBase();
    if (base.empty()) {
        fprintf(stderr, "vlad-terminal: cannot save font size: configuration directory is not set\n");
        return false;
    }
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/font-size.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) {
        fprintf(stderr, "vlad-terminal: cannot save font size: %s\n",
                strerror(errno));
        return false;
    }
    fprintf(f, "%d\n", size);
    if (fclose(f) != 0 || rename(tpath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tpath.c_str());
        fprintf(stderr, "vlad-terminal: cannot save font size: %s\n",
                strerror(error));
        return false;
    }
    return true;
}

struct FontChoice {
    std::string name;
    std::string path;
};

static std::vector<FontChoice> LoadInstalledFonts()
{
    std::vector<FontChoice> fonts;
    FILE *p = popen("fc-list --format='%{family}\\t%{style}\\t%{file}\\n' 2>/dev/null",
                    "r");
    if (!p) return fonts;

    char line[4096];
    std::set<std::string> seenPaths;
    while (fgets(line, sizeof line, p)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        char *familyEnd = strchr(line, '\t');
        if (!familyEnd) continue;
        *familyEnd++ = 0;
        char *styleEnd = strchr(familyEnd, '\t');
        if (!styleEnd) continue;
        *styleEnd++ = 0;
        if (!*line || !*styleEnd) continue;

        if (!seenPaths.insert(styleEnd).second) continue;

        FontChoice choice;
        choice.name = line;
        if (*familyEnd) choice.name += " — " + std::string(familyEnd);
        choice.path = styleEnd;
        fonts.push_back(choice);
    }
    pclose(p);
    std::sort(fonts.begin(), fonts.end(),
        [](const FontChoice &a, const FontChoice &b) { return a.name < b.name; });
    return fonts;
}

enum MacroAction {
    MACRO_NEW_TAB, MACRO_CLOSE_TAB, MACRO_KILL, MACRO_COPY, MACRO_PASTE,
    MACRO_NEXT_TAB, MACRO_PREV_TAB, MACRO_SCROLL_UP, MACRO_SCROLL_DOWN,
    MACRO_SCROLL_HOME, MACRO_SCROLL_END, MACRO_SETTINGS
};

struct MacroBinding {
    MacroAction action;
    std::string name;
    sf::Keyboard::Key key;
    bool control, shift, alt;
};

static MacroBinding MakeMacro(MacroAction action, const char *name,
                              sf::Keyboard::Key key, bool control,
                              bool shift, bool alt)
{
    MacroBinding m;
    m.action = action;
    m.name = name;
    m.key = key;
    m.control = control;
    m.shift = shift;
    m.alt = alt;
    return m;
}

static std::vector<MacroBinding> DefaultMacros()
{
    std::vector<MacroBinding> m;
    m.push_back(MakeMacro(MACRO_NEW_TAB, "New tab", sf::Keyboard::T, true, true, false));
    m.push_back(MakeMacro(MACRO_CLOSE_TAB, "Close tab", sf::Keyboard::W, true, true, false));
    m.push_back(MakeMacro(MACRO_KILL, "Kill foreground process", sf::Keyboard::K, true, true, false));
    m.push_back(MakeMacro(MACRO_COPY, "Copy", sf::Keyboard::C, true, true, false));
    m.push_back(MakeMacro(MACRO_PASTE, "Paste", sf::Keyboard::V, true, true, false));
    m.push_back(MakeMacro(MACRO_NEXT_TAB, "Next tab", sf::Keyboard::Tab, true, false, false));
    m.push_back(MakeMacro(MACRO_PREV_TAB, "Previous tab", sf::Keyboard::Tab, true, true, false));
    m.push_back(MakeMacro(MACRO_NEXT_TAB, "Next tab (PgDn)", sf::Keyboard::PageDown, true, false, false));
    m.push_back(MakeMacro(MACRO_PREV_TAB, "Previous tab (PgUp)", sf::Keyboard::PageUp, true, false, false));
    m.push_back(MakeMacro(MACRO_SCROLL_UP, "Scroll up", sf::Keyboard::PageUp, false, true, false));
    m.push_back(MakeMacro(MACRO_SCROLL_DOWN, "Scroll down", sf::Keyboard::PageDown, false, true, false));
    m.push_back(MakeMacro(MACRO_SCROLL_HOME, "Scroll to history start", sf::Keyboard::Home, false, true, false));
    m.push_back(MakeMacro(MACRO_SCROLL_END, "Return to current output", sf::Keyboard::End, false, true, false));
    m.push_back(MakeMacro(MACRO_SETTINGS, "Open settings", sf::Keyboard::Comma, true, false, false));
    return m;
}

static bool LoadMacros(std::vector<MacroBinding> &macros)
{
    std::string base = ConfigBase();
    if (base.empty()) return false;
    std::string path = base + "/vlad-terminal/macros.conf";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    int key, control, shift, alt;
    for (size_t i = 0; i < macros.size(); i++) {
        if (fscanf(f, "%d %d %d %d", &key, &control, &shift, &alt) != 4)
            break;
        if (key >= 0 && key < (int)sf::Keyboard::KeyCount &&
            control >= 0 && control <= 1 && shift >= 0 && shift <= 1 &&
            alt >= 0 && alt <= 1) {
            macros[i].key = (sf::Keyboard::Key)key;
            macros[i].control = control != 0;
            macros[i].shift = shift != 0;
            macros[i].alt = alt != 0;
        }
    }
    fclose(f);
    return true;
}

static void SaveMacros(const std::vector<MacroBinding> &macros)
{
    std::string base = ConfigBase();
    if (base.empty()) return;
    std::string dir = base + "/vlad-terminal";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%d", (int)getpid());
    std::string path = dir + "/macros.conf";
    std::string tpath = path + tmp;
    FILE *f = fopen(tpath.c_str(), "w");
    if (!f) {
        fprintf(stderr, "vlad-terminal: cannot save keyboard shortcuts: %s\n",
                strerror(errno));
        return;
    }
    for (size_t i = 0; i < macros.size(); i++)
        fprintf(f, "%d %d %d %d\n", (int)macros[i].key,
                macros[i].control ? 1 : 0, macros[i].shift ? 1 : 0,
                macros[i].alt ? 1 : 0);
    if (fclose(f) != 0 || rename(tpath.c_str(), path.c_str()) != 0) {
        int error = errno;
        unlink(tpath.c_str());
        fprintf(stderr, "vlad-terminal: cannot save keyboard shortcuts: %s\n",
                strerror(error));
    }
}

// ---------------------------------------------------------------------------
// Font
// ---------------------------------------------------------------------------

static bool LoadFont(sf::Font &f)
{
    const char *env = getenv("VLAD_TERMINAL_FONT");
    if (env && *env && f.loadFromFile(env)) return true;
    env = getenv("SFTERM_FONT");
    if (env && *env && f.loadFromFile(env)) return true;

    FILE *p = popen("fc-match -f '%{file}' monospace 2>/dev/null", "r");
    if (p) {
        char buf[1024];
        size_t n = fread(buf, 1, sizeof buf - 1, p);
        pclose(p);
        buf[n] = 0;
        if (n > 0 && f.loadFromFile(buf)) return true;
    }

    static const char *paths[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
        NULL
    };
    for (int i = 0; paths[i]; i++)
        if (f.loadFromFile(paths[i])) return true;
    return false;
}

static bool LoadUiFont(sf::Font &font)
{
    FILE *p = popen("fc-match -f '%{file}' 'sans:lang=en' 2>/dev/null", "r");
    if (p) {
        char path[1024];
        size_t n = fread(path, 1, sizeof path - 1, p);
        pclose(p);
        path[n] = 0;
        if (n > 0 && font.loadFromFile(path)) return true;
    }
    return LoadFont(font);
}

// ---------------------------------------------------------------------------
// Notifications: notify_term() and slide-in/slide-out animation
// ---------------------------------------------------------------------------

struct NotifyItem {
    std::string header;
    std::string text;
};

static sf::Mutex               g_notifyMutex;
static std::vector<NotifyItem> g_notifyQueue;

void notify_term(const char *header, const char *text)
{
    NotifyItem it;
    if (header) it.header.assign(header, strnlen(header, 256));
    if (text)   it.text.assign(text, strnlen(text, 1024));
    sf::Lock lock(g_notifyMutex);
    if (g_notifyQueue.size() >= 16) g_notifyQueue.erase(g_notifyQueue.begin());
    g_notifyQueue.push_back(it);
}

static bool PopNotify(NotifyItem &out)
{
    sf::Lock lock(g_notifyMutex);
    if (g_notifyQueue.empty()) return false;
    out = g_notifyQueue.front();
    g_notifyQueue.erase(g_notifyQueue.begin());
    return true;
}

// Wrap at word boundaries; append "..." if the text exceeds maxLines.
static void WrapText(const sf::String &s, int maxc, size_t maxLines,
                     std::vector<sf::String> &out)
{
    if (maxc < 4) maxc = 4;
    std::vector<sf::Uint32> cp;
    for (size_t i = 0; i < s.getSize(); i++) cp.push_back(s[i]);

    const size_t NONE = (size_t)-1;
    size_t start = 0;
    while (start < cp.size() && out.size() < maxLines) {
        size_t limit = start + (size_t)maxc;
        if (limit > cp.size()) limit = cp.size();
        size_t lastSpace = NONE, k = start;
        bool nl = false;
        for (; k < limit; k++) {
            if (cp[k] == '\n') { nl = true; break; }
            if (cp[k] == ' ') lastSpace = k;
        }
        size_t lineEnd, next;
        if (nl)                        { lineEnd = k;         next = k + 1; }
        else if (limit == cp.size())   { lineEnd = limit;     next = limit; }
        else if (lastSpace != NONE && lastSpace > start)
                                       { lineEnd = lastSpace; next = lastSpace + 1; }
        else                           { lineEnd = limit;     next = limit; }

        sf::String ln;
        for (size_t j = start; j < lineEnd; j++) ln += sf::String(cp[j]);
        out.push_back(ln);
        start = next;
    }
    if (start < cp.size() && !out.empty()) {
        sf::String &last = out.back();
        size_t keep = (size_t)maxc > 3 ? (size_t)maxc - 3 : 0;
        if (last.getSize() > keep) last = last.substring(0, keep);
        last += sf::String("...");
    }
}

static float EaseOut(float t) { float u = 1.f - t; return 1.f - u * u * u; }
static float EaseIn(float t)  { return t * t * t; }

class Notifier {
public:
    Notifier() : state(N_IDLE), y(0.f), outFromY(0.f), boxW(0.f), boxH(0.f) {}

    bool Update(sf::Font &font, unsigned winW)
    {
        if (state == N_IDLE) {
            NotifyItem it;
            if (!PopNotify(it)) return false;
            Layout(it, font, winW);
            state = N_IN;
            clock.restart();
            y = Hidden();
            return true;
        }
        float t = clock.getElapsedTime().asSeconds();
        if (state == N_IN) {
            float k = t / SLIDE_T;
            if (k >= 1.f) { k = 1.f; state = N_SHOW; clock.restart(); }
            y = Hidden() + (MARGIN - Hidden()) * EaseOut(k);
            return true;
        } else if (state == N_SHOW) {
            y = MARGIN;
            if (t >= SHOW_T) { state = N_OUT; outFromY = y; clock.restart(); return true; }
            return false;
        } else if (state == N_OUT) {
            float k = t / SLIDE_T;
            if (k >= 1.f) { state = N_IDLE; return true; }
            y = outFromY + (Hidden() - outFromY) * EaseIn(k);
            return true;
        }
        return false;
    }

    bool HitTest(int mx, int my, unsigned winW) const
    {
        if (state == N_IDLE) return false;
        float x = BoxX(winW);
        return mx >= x && mx <= x + boxW && my >= y && my <= y + boxH;
    }

    void Dismiss()
    {
        if (state == N_IN || state == N_SHOW) {
            state = N_OUT;
            outFromY = y;
            clock.restart();
        }
    }

    void Draw(sf::RenderWindow &win, sf::Font &font, unsigned winW)
    {
        if (state == N_IDLE) return;
        float x = BoxX(winW);

        sf::RectangleShape shadow(sf::Vector2f(boxW, boxH));
        shadow.setPosition(x + 3.f, y + 4.f);
        shadow.setFillColor(sf::Color(0, 0, 0, 100));
        win.draw(shadow);

        sf::RectangleShape box(sf::Vector2f(boxW, boxH));
        box.setPosition(x, y);
        box.setFillColor(sf::Color(42, 46, 56, 245));
        box.setOutlineColor(sf::Color(90, 100, 125));
        box.setOutlineThickness(1.f);
        win.draw(box);

        sf::RectangleShape accent(sf::Vector2f(4.f, boxH));
        accent.setPosition(x, y);
        accent.setFillColor(sf::Color(80, 140, 220));
        win.draw(accent);

        sf::Text t;
        t.setFont(font);

        t.setCharacterSize(HEAD_SZ);
        t.setStyle(sf::Text::Bold);
        t.setFillColor(sf::Color(245, 245, 245));
        t.setString(head);
        t.setPosition(x + PAD + 4.f, y + PAD - 2.f);
        win.draw(t);

        t.setCharacterSize(BODY_SZ);
        t.setStyle(sf::Text::Regular);
        t.setFillColor(sf::Color(200, 204, 212));
        float ty = y + PAD + HEAD_SZ + 10.f;
        for (size_t i = 0; i < lines.size(); i++) {
            t.setString(lines[i]);
            t.setPosition(x + PAD + 4.f, ty + (float)i * lineH);
            win.draw(t);
        }
    }

private:
    enum { N_IDLE, N_IN, N_SHOW, N_OUT };
    static const float MARGIN;
    static const float PAD;
    static const float SLIDE_T;
    static const float SHOW_T;
    static const int   HEAD_SZ = 15;
    static const int   BODY_SZ = 13;

    int                     state;
    sf::Clock               clock;
    float                   y, outFromY, boxW, boxH, lineH;
    sf::String              head;
    std::vector<sf::String> lines;

    float Hidden() const { return -boxH - 20.f; }

    float BoxX(unsigned winW) const
    {
        float x = (float)winW - boxW - MARGIN;
        return x < MARGIN ? MARGIN : x;
    }

    void Layout(const NotifyItem &it, sf::Font &font, unsigned winW)
    {
        boxW = 340.f;
        if (boxW > (float)winW - 2.f * MARGIN) boxW = (float)winW - 2.f * MARGIN;
        if (boxW < 120.f) boxW = 120.f;

        float innerW = boxW - 2.f * PAD - 4.f;
        float headCW = font.getGlyph('M', HEAD_SZ, true).advance;
        float bodyCW = font.getGlyph('M', BODY_SZ, false).advance;
        if (headCW < 1.f) headCW = 9.f;
        if (bodyCW < 1.f) bodyCW = 8.f;
        lineH = font.getLineSpacing(BODY_SZ) + 2.f;

        head = sf::String::fromUtf8(it.header.begin(), it.header.end());
        int hmax = (int)(innerW / headCW);
        if (hmax < 4) hmax = 4;
        if ((int)head.getSize() > hmax)
            head = head.substring(0, (size_t)hmax - 3) + sf::String("...");

        lines.clear();
        sf::String body = sf::String::fromUtf8(it.text.begin(), it.text.end());
        WrapText(body, (int)(innerW / bodyCW), 4, lines);

        boxH = PAD + (float)HEAD_SZ + 10.f + (float)lines.size() * lineH + PAD - 2.f;
        if (lines.empty()) boxH = PAD * 2.f + (float)HEAD_SZ + 2.f;
    }
};

const float Notifier::MARGIN  = 10.f;
const float Notifier::PAD     = 12.f;
const float Notifier::SLIDE_T = 0.35f;
const float Notifier::SHOW_T  = 3.5f;

// ---------------------------------------------------------------------------
// Terminal and tab bar rendering
// ---------------------------------------------------------------------------

static void AddQuad(sf::VertexArray &va, float x, float y, float w, float h,
                    const sf::Color &c)
{
    va.append(sf::Vertex(sf::Vector2f(x, y), c));
    va.append(sf::Vertex(sf::Vector2f(x + w, y), c));
    va.append(sf::Vertex(sf::Vector2f(x + w, y + h), c));
    va.append(sf::Vertex(sf::Vector2f(x, y + h), c));
}

static void DrawRoundedRect(sf::RenderWindow &win, float x, float y, float w,
                            float h, float radius, const sf::Color &fill,
                            const sf::Color &outline = sf::Color::Transparent)
{
    if (radius * 2.f > w) radius = w / 2.f;
    if (radius * 2.f > h) radius = h / 2.f;
    const int steps = 6;
    sf::ConvexShape shape;
    shape.setPointCount((size_t)steps * 4);
    const float centers[4][2] = {
        {x + w - radius, y + radius}, {x + w - radius, y + h - radius},
        {x + radius, y + h - radius}, {x + radius, y + radius}
    };
    const float starts[4] = {-90.f, 0.f, 90.f, 180.f};
    for (int corner = 0; corner < 4; corner++) {
        for (int i = 0; i < steps; i++) {
            float angle = (starts[corner] + 90.f * i / (steps - 1)) * 0.0174532925f;
            size_t index = (size_t)corner * steps + i;
            shape.setPoint(index, sf::Vector2f(
                centers[corner][0] + cosf(angle) * radius,
                centers[corner][1] + sinf(angle) * radius));
        }
    }
    shape.setFillColor(fill);
    shape.setOutlineColor(outline);
    shape.setOutlineThickness(outline == sf::Color::Transparent ? 0.f : 1.f);
    win.draw(shape);
}

static void DrawLabel(sf::RenderWindow &win, sf::Font &font, const sf::String &text,
                      unsigned size, const sf::Color &color, float x, float y,
                      bool bold = false)
{
    sf::Text label(text, font, size);
    label.setFillColor(color);
    label.setStyle(bold ? sf::Text::Bold : sf::Text::Regular);
    label.setPosition(x, y);
    win.draw(label);
}

static int TabWidth(int n, unsigned winW)
{
    int w = ((int)winW - TAB_H) / (n > 0 ? n : 1);
    if (w > 200) w = 200;
    if (w < 60) w = 60;
    return w;
}

class Renderer {
public:
    sf::Font *font;
    sf::Text tabText;
    sf::VertexArray background;
    sf::VertexArray glyphs;
    int      cellW, cellH, tabCharW, fontSize;

    Renderer() : font(NULL), background(sf::Quads), glyphs(sf::Quads),
                 cellW(8), cellH(16), tabCharW(8), fontSize(DEFAULT_FONT_SIZE) {}

    ~Renderer() { delete font; }

    bool Init()
    {
        font = new sf::Font();
        if (!LoadFont(*font)) return false;
        font->setSmooth(false);
        tabText.setFont(*font);
        tabText.setCharacterSize(TAB_FONT_SIZE);
        UpdateMetrics();
        return true;
    }

    bool SetFont(const std::string &path)
    {
        sf::Font *next = new sf::Font();
        bool loaded = path.empty() ? LoadFont(*next) : next->loadFromFile(path);
        if (!loaded) {
            delete next;
            return false;
        }
        next->setSmooth(false);
        tabText.setFont(*next);
        delete font;
        font = next;
        UpdateMetrics();
        return true;
    }

    void SetFontSize(int size)
    {
        if (size < MIN_FONT_SIZE) size = MIN_FONT_SIZE;
        if (size > MAX_FONT_SIZE) size = MAX_FONT_SIZE;
        if (fontSize == size) return;
        fontSize = size;
        if (font) UpdateMetrics();
    }

    int FontSize() const { return fontSize; }

    sf::Font &Font() { return *font; }

    void UpdateMetrics()
    {
        cellW = (int)(font->getGlyph('M', (unsigned)fontSize, false).advance + 0.5f);
        cellH = (int)(font->getLineSpacing((unsigned)fontSize) + 0.5f);
        tabCharW = (int)(font->getGlyph('M', TAB_FONT_SIZE, false).advance + 0.5f);
        if (cellW < 1) cellW = 8;
        if (cellH < 1) cellH = 16;
        if (tabCharW < 1) tabCharW = 8;
    }

    // The terminal area begins TAB_H pixels below the top of the window.
    // Window line y maps to absolute line (scrollTotal - scrollBack + y):
    // scrollback lines come before screen lines.
    void DrawTerminal(sf::RenderWindow &win, Tab &tab, bool focused, bool blinkOn)
    {
        Screen &s = tab.term.scr;
        const int oy = TAB_H;
        const int firstOffset = (int)ceilf(tab.smoothScrollBack);
        const long long base = s.scrollTotal - firstOffset;
        const float yOffset = -((float)firstOffset - tab.smoothScrollBack) * cellH;

        int sx0 = 0, sx1 = 0;
        long long sy0 = 0, sy1 = 0;
        bool hasSel = tab.sel.active;
        if (hasSel) tab.sel.Normalize(&sx0, &sy0, &sx1, &sy1);

        // Draw cell backgrounds as merged horizontal strips.
        background.clear();
        for (int y = 0; y <= s.rows; y++) {
            int rw = 0;
            long long line = base + y;
            const Cell *row = s.LineAt(line, &rw);
            int x = 0;
            while (x < s.cols) {
                sf::Color c = CellBg(row, rw, x, line, hasSel, sx0, sy0, sx1, sy1);
                int x0 = x;
                while (x < s.cols &&
                       CellBg(row, rw, x, line, hasSel, sx0, sy0, sx1, sy1) == c) x++;
                if (c != DEF_BG)
                    AddQuad(background, (float)(x0 * cellW), (float)oy + yOffset + y * cellH,
                            (float)((x - x0) * cellW), (float)cellH, c);
            }
        }
        win.draw(background);

        // Draw each glyph in its own cell so font advance and kerning cannot
        // shift neighboring characters in the terminal grid.
        glyphs.clear();
        for (int y = 0; y <= s.rows; y++) {
            int rw = 0;
            const Cell *row = s.LineAt(base + y, &rw);
            if (!row) continue;
            if (rw > s.cols) rw = s.cols;
            for (int x = 0; x < rw; x++) {
                const Cell &c = row[x];
                if (c.ch == ' ') continue;
                const sf::Glyph &glyph = font->getGlyph(c.ch, (unsigned)fontSize, false);
                const sf::IntRect &textureRect = glyph.textureRect;
                if (textureRect.width <= 0 || textureRect.height <= 0) continue;

                const float padding = 1.f;
                float cellLeft = (float)(x * cellW);
                float cellTop = (float)oy + yOffset + y * cellH;
                float left = cellLeft + glyph.bounds.left - padding;
                float right = cellLeft + glyph.bounds.left + glyph.bounds.width + padding;
                float clippedLeft = left < cellLeft ? cellLeft : left;
                float cellRight = cellLeft + cellW;
                float clippedRight = right > cellRight ? cellRight : right;
                if (clippedRight <= clippedLeft) continue;

                float top = cellTop + fontSize + glyph.bounds.top - padding;
                float bottom = cellTop + fontSize + glyph.bounds.top +
                               glyph.bounds.height + padding;
                float atlasLeft = (float)textureRect.left - padding;
                float texLeft = atlasLeft + clippedLeft - left;
                float texRight = texLeft + clippedRight - clippedLeft;
                float texTop = (float)textureRect.top - padding;
                float texBottom = (float)textureRect.top + textureRect.height + padding;
                glyphs.append(sf::Vertex(sf::Vector2f(clippedLeft, top), c.fg,
                                         sf::Vector2f(texLeft, texTop)));
                glyphs.append(sf::Vertex(sf::Vector2f(clippedRight, top), c.fg,
                                         sf::Vector2f(texRight, texTop)));
                glyphs.append(sf::Vertex(sf::Vector2f(clippedRight, bottom), c.fg,
                                         sf::Vector2f(texRight, texBottom)));
                glyphs.append(sf::Vertex(sf::Vector2f(clippedLeft, bottom), c.fg,
                                         sf::Vector2f(texLeft, texBottom)));
            }
        }
        sf::RenderStates textStates;
        textStates.texture = &font->getTexture((unsigned)fontSize);
        win.draw(glyphs, textStates);

        // The cursor blinks when focused, is outlined otherwise, and scrolls with the screen.
        float cyv = (float)s.cy + tab.smoothScrollBack;
        if (s.cursorVisible && cyv >= -1.f && cyv < s.rows && (blinkOn || !focused)) {
            sf::RectangleShape r(sf::Vector2f((float)cellW, (float)cellH));
            r.setPosition((float)(s.cx * cellW), (float)oy + cyv * cellH);
            if (focused) {
                r.setFillColor(sf::Color(CURSOR_COLOR.r, CURSOR_COLOR.g,
                                         CURSOR_COLOR.b, 170));
            } else {
                r.setFillColor(sf::Color::Transparent);
                r.setOutlineColor(CURSOR_COLOR);
                r.setOutlineThickness(-1.f);
            }
            win.draw(r);
        }

        // Show the scrollbar only while viewing scrollback.
        int hist = (int)s.history.size();
        if (tab.smoothScrollBack > 0.f && hist > 0) {
            float trackH = (float)(s.rows * cellH);
            float thumbH = trackH * (float)s.rows / (float)(hist + s.rows);
            if (thumbH < 16.f) thumbH = 16.f;
            float ratio = ((float)hist - tab.smoothScrollBack) / (float)hist;
            if (ratio < 0.f) ratio = 0.f;
            if (ratio > 1.f) ratio = 1.f;
            sf::RectangleShape th(sf::Vector2f(4.f, thumbH));
            th.setPosition((float)win.getSize().x - 7.f,
                           (float)oy + (trackH - thumbH) * ratio);
            th.setFillColor(sf::Color(200, 200, 200, 110));
            win.draw(th);
        }
    }

    void DrawTabs(sf::RenderWindow &win, const std::vector<std::string> &names,
                  int active, unsigned winW)
    {
        sf::RectangleShape bar(sf::Vector2f((float)winW, (float)TAB_H));
        bar.setFillColor(sf::Color(24, 24, 24));
        win.draw(bar);

        int n = (int)names.size();
        int tw = TabWidth(n, winW);
        int maxc = (tw - TAB_CLOSE_W - 14) / tabCharW;
        if (maxc < 4) maxc = 4;

        for (int i = 0; i < n; i++) {
            int x = i * tw;
            bool act = (i == active);

            sf::RectangleShape r(sf::Vector2f((float)(tw - 1), (float)TAB_H));
            r.setPosition((float)x, 0.f);
            r.setFillColor(act ? sf::Color(44, 44, 44) : sf::Color(32, 32, 32));
            win.draw(r);

            if (act) {
                sf::RectangleShape line(sf::Vector2f((float)(tw - 1), 2.f));
                line.setPosition((float)x, 0.f);
                line.setFillColor(sf::Color(80, 140, 220));
                win.draw(line);
            }

            sf::String label = sf::String::fromUtf8(names[i].begin(), names[i].end());
            if ((int)label.getSize() > maxc)
                label = label.substring(0, (size_t)maxc - 3) + sf::String("...");
            tabText.setStyle(sf::Text::Regular);
            tabText.setString(label);
            tabText.setFillColor(act ? sf::Color(235, 235, 235) : sf::Color(150, 150, 150));
            tabText.setPosition((float)(x + 10), 6.f);
            win.draw(tabText);

            tabText.setString("x");
            tabText.setFillColor(sf::Color(130, 130, 130));
            tabText.setPosition((float)(x + tw - TAB_CLOSE_W + 6), 6.f);
            win.draw(tabText);
        }

        tabText.setString("+");
        tabText.setFillColor(sf::Color(170, 170, 170));
        tabText.setPosition((float)(n * tw + TAB_H / 2 - tabCharW / 2), 6.f);
        win.draw(tabText);

        DrawRoundedRect(win, (float)winW - 40.f, 3.f, 34.f, 22.f, 6.f,
                        sf::Color(48, 52, 62));
        DrawLabel(win, *font, "...", 13, sf::Color(210, 216, 226),
                  (float)winW - 34.f, 5.f, true);
    }

private:
    static sf::Color CellBg(const Cell *row, int rw, int x, long long line,
                            bool hasSel, int sx0, long long sy0, int sx1, long long sy1)
    {
        if (hasSel && InSelection(x, line, sx0, sy0, sx1, sy1)) return SEL_BG;
        if (row && x < rw) return row[x].bg;
        return DEF_BG;
    }
};

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

static std::string KeyToSeq(sf::Keyboard::Key k, bool app, bool shift)
{
    switch (k) {
    case sf::Keyboard::Return:    return "\r";
    case sf::Keyboard::BackSpace: return "\x7f";
    case sf::Keyboard::Tab:       return shift ? "\x1b[Z" : "\t";
    case sf::Keyboard::Escape:    return "\x1b";
    case sf::Keyboard::Up:        return app ? "\x1bOA" : "\x1b[A";
    case sf::Keyboard::Down:      return app ? "\x1bOB" : "\x1b[B";
    case sf::Keyboard::Right:     return app ? "\x1bOC" : "\x1b[C";
    case sf::Keyboard::Left:      return app ? "\x1bOD" : "\x1b[D";
    case sf::Keyboard::Home:      return "\x1b[H";
    case sf::Keyboard::End:       return "\x1b[F";
    case sf::Keyboard::Insert:    return "\x1b[2~";
    case sf::Keyboard::Delete:    return "\x1b[3~";
    case sf::Keyboard::PageUp:    return "\x1b[5~";
    case sf::Keyboard::PageDown:  return "\x1b[6~";
    case sf::Keyboard::F1:        return "\x1bOP";
    case sf::Keyboard::F2:        return "\x1bOQ";
    case sf::Keyboard::F3:        return "\x1bOR";
    case sf::Keyboard::F4:        return "\x1bOS";
    case sf::Keyboard::F5:        return "\x1b[15~";
    case sf::Keyboard::F6:        return "\x1b[17~";
    case sf::Keyboard::F7:        return "\x1b[18~";
    case sf::Keyboard::F8:        return "\x1b[19~";
    case sf::Keyboard::F9:        return "\x1b[20~";
    case sf::Keyboard::F10:       return "\x1b[21~";
    case sf::Keyboard::F11:       return "\x1b[23~";
    case sf::Keyboard::F12:       return "\x1b[24~";
    default:                      return "";
    }
}

static std::string KeyName(sf::Keyboard::Key key)
{
    if (key >= sf::Keyboard::A && key <= sf::Keyboard::Z)
        return std::string(1, (char)('A' + key - sf::Keyboard::A));
    if (key >= sf::Keyboard::Num0 && key <= sf::Keyboard::Num9)
        return std::string(1, (char)('0' + key - sf::Keyboard::Num0));
    switch (key) {
    case sf::Keyboard::Unknown: return "Unknown";
    case sf::Keyboard::Escape: return "Esc";
    case sf::Keyboard::LControl: return "Left Ctrl";
    case sf::Keyboard::LShift: return "Left Shift";
    case sf::Keyboard::LAlt: return "Left Alt";
    case sf::Keyboard::LSystem: return "Left Super";
    case sf::Keyboard::RControl: return "Right Ctrl";
    case sf::Keyboard::RShift: return "Right Shift";
    case sf::Keyboard::RAlt: return "Right Alt";
    case sf::Keyboard::RSystem: return "Right Super";
    case sf::Keyboard::Menu: return "Menu";
    case sf::Keyboard::LBracket: return "[";
    case sf::Keyboard::RBracket: return "]";
    case sf::Keyboard::SemiColon: return ";";
    case sf::Keyboard::Comma: return ",";
    case sf::Keyboard::Period: return ".";
    case sf::Keyboard::Quote: return "'";
    case sf::Keyboard::Slash: return "/";
    case sf::Keyboard::BackSlash: return "\\";
    case sf::Keyboard::Tilde: return "`";
    case sf::Keyboard::Equal: return "=";
    case sf::Keyboard::Dash: return "-";
    case sf::Keyboard::Space: return "Space";
    case sf::Keyboard::Return: return "Enter";
    case sf::Keyboard::BackSpace: return "Backspace";
    case sf::Keyboard::Tab: return "Tab";
    case sf::Keyboard::PageUp: return "Page Up";
    case sf::Keyboard::PageDown: return "Page Down";
    case sf::Keyboard::End: return "End";
    case sf::Keyboard::Home: return "Home";
    case sf::Keyboard::Insert: return "Insert";
    case sf::Keyboard::Delete: return "Delete";
    case sf::Keyboard::Add: return "Numpad +";
    case sf::Keyboard::Subtract: return "Numpad -";
    case sf::Keyboard::Multiply: return "Numpad *";
    case sf::Keyboard::Divide: return "Numpad /";
    case sf::Keyboard::Left: return "Left";
    case sf::Keyboard::Right: return "Right";
    case sf::Keyboard::Up: return "Up";
    case sf::Keyboard::Down: return "Down";
    case sf::Keyboard::F1: return "F1";
    case sf::Keyboard::F2: return "F2";
    case sf::Keyboard::F3: return "F3";
    case sf::Keyboard::F4: return "F4";
    case sf::Keyboard::F5: return "F5";
    case sf::Keyboard::F6: return "F6";
    case sf::Keyboard::F7: return "F7";
    case sf::Keyboard::F8: return "F8";
    case sf::Keyboard::F9: return "F9";
    case sf::Keyboard::F10: return "F10";
    case sf::Keyboard::F11: return "F11";
    case sf::Keyboard::F12: return "F12";
    default: {
        char name[24];
        snprintf(name, sizeof name, "Key %d", (int)key);
        return name;
    }
    }
}

// ---------------------------------------------------------------------------
// Application
// ---------------------------------------------------------------------------

class App {
public:
    enum { FONT_PREVIEW_CACHE_SIZE = 8 };

    sf::RenderWindow   window;
    Renderer           rend;
    sf::Font            uiFont;
    Notifier           notifier;
    std::vector<Tab *> tabs;
    int                active;
    int                tabCounter;
    unsigned           winW, winH;
    bool               sizeDirty;
    sf::Clock          sizeClock;
    bool               focused;
    std::string        lastTitle;
    sf::Clock          blinkClock;      // cursor blinking
    sf::Clock          autoClock;       // auto-scroll while selecting near an edge
    float              wheelAcc;        // accumulated fractional wheel ticks
    std::vector<MacroBinding> macros;
    bool               settingsOpen;
    int                settingsPage;
    int                captureMacro;
    int                settingsScroll;
    std::string        captureError;
    std::string        fontPath;
    std::vector<FontChoice> installedFonts;
    std::string        fontStatus;
    std::string        fontSearch;
    sf::Font          *fontPreviewFonts[FONT_PREVIEW_CACHE_SIZE];
    int                fontPreviewIndices[FONT_PREVIEW_CACHE_SIZE];
    int                selectedFont;
    int                fontListScroll;
    float              fontListScrollVisual;
    int                fontListHighlight;
    bool               fontListOpen;
    bool               fontStatusOk;
    int                selectedThemeColor;
    int                draggingColorChannel;
    bool               themeColorDirty;
    bool               positionDirty;
    sf::Clock          smoothClock;
    sf::Vector2i       winPos;

    App() : active(0), tabCounter(0), winW(DEFAULT_W), winH(DEFAULT_H),
            sizeDirty(false), focused(true), wheelAcc(0.f), macros(DefaultMacros()),
            settingsOpen(false), settingsPage(0), captureMacro(-1),
            settingsScroll(0),
            selectedFont(-1), fontListScroll(0), fontListScrollVisual(0.f),
            fontListHighlight(0),
            fontListOpen(false), fontStatusOk(false), selectedThemeColor(0),
            draggingColorChannel(-1), themeColorDirty(false),
            positionDirty(false)
    {
        for (int i = 0; i < FONT_PREVIEW_CACHE_SIZE; i++) {
            fontPreviewFonts[i] = NULL;
            fontPreviewIndices[i] = -1;
        }
    }

    ~App()
    {
        for (int i = 0; i < FONT_PREVIEW_CACHE_SIZE; i++)
            delete fontPreviewFonts[i];
    }

    int Run()
    {
        MigrateLegacyConfig();
        CreateDesktopEntry();
        fontPath = LoadFontPath();
        installedFonts = LoadInstalledFonts();
        selectedFont = FindInstalledFont(fontPath);
        rend.SetFontSize(LoadFontSize());
        if (!rend.Init()) {
            fprintf(stderr, "vlad-terminal: no monospace font found "
                            "(set VLAD_TERMINAL_FONT=/path/to/font.ttf)\n");
            return 1;
        }
        if (!LoadUiFont(uiFont)) {
            fprintf(stderr, "vlad-terminal: failed to load the interface font\n");
            return 1;
        }
        uiFont.setSmooth(false);
        if (!fontPath.empty() && !rend.SetFont(fontPath)) {
            fprintf(stderr, "vlad-terminal: failed to load font from %s\n",
                    fontPath.c_str());
            fontPath.clear();
            selectedFont = -1;
            SaveFontPath(fontPath);
            fontStatus = "Could not load saved font; using fallback";
        } else if (!fontPath.empty() && selectedFont < 0) {
            fontStatus = "Font is not in the list of installed fonts";
            fontStatusOk = false;
        }

        LoadSize(winW, winH);                       // last saved size
        LoadThemeColors();
        LoadMacros(macros);
        if (!NewTab("")) {
            perror("vlad-terminal: forkpty");
            return 1;
        }

        window.create(sf::VideoMode(winW, winH), "Vlad Terminal");
        int px, py;
        if (LoadPosition(px, py)) window.setPosition(sf::Vector2i(px, py));
        winPos = window.getPosition();
        window.setKeyRepeatEnabled(true);
        sf::Vector2u sz = window.getSize();
        OnResize(sz.x, sz.y);
        sizeDirty = false;

        bool needsDraw = true;
        bool blinkOn = (blinkClock.getElapsedTime().asMilliseconds() % (2 * BLINK_MS)) < BLINK_MS;
        while (window.isOpen()) {
            bool drawNow = needsDraw;
            needsDraw = false;
            sf::Event ev;
            while (window.pollEvent(ev)) {
                drawNow = true;
                switch (ev.type) {
                case sf::Event::Closed:
                    winPos = window.getPosition();
                    window.close();
                    break;
                case sf::Event::Resized:      OnResize(ev.size.width, ev.size.height); break;
                case sf::Event::GainedFocus:  focused = true; break;
                case sf::Event::LostFocus:    focused = false; break;
                case sf::Event::KeyPressed:   OnKey(ev.key); break;
                case sf::Event::TextEntered:  OnText(ev.text.unicode); break;
                case sf::Event::MouseButtonPressed:
                    OnMouseDown(ev.mouseButton.x, ev.mouseButton.y, ev.mouseButton.button);
                    break;
                case sf::Event::MouseWheelScrolled:
                    if (ev.mouseWheelScroll.wheel == sf::Mouse::VerticalWheel)
                        OnWheel(ev.mouseWheelScroll.delta);
                    break;
                case sf::Event::MouseMoved:
                    OnMouseMove(ev.mouseMove.x, ev.mouseMove.y);
                    break;
                case sf::Event::MouseButtonReleased:
                    OnMouseUp();
                    break;
                default: break;
                }
            }
            if (window.isOpen()) {
                sf::Vector2i currentPosition = window.getPosition();
                if (currentPosition.x != winPos.x || currentPosition.y != winPos.y) {
                    winPos = currentPosition;
                    positionDirty = true;
                    sizeClock.restart();
                }
            }

            // Read output from every tab, not only the active one.
            for (size_t i = 0; i < tabs.size(); i++) {
                Tab *t = tabs[i];
                if (t->ses.Pump(t->term)) drawNow = true;
                int d = t->term.scr.scrollDelta;
                t->term.scr.scrollDelta = 0;
                if (t->scrollBack > 0 && d > 0) {
                    t->scrollBack += d;
                    t->smoothScrollBack += (float)d;
                }
                if (t->term.InAlt()) {
                    t->scrollBack = 0;
                    t->smoothScrollBack = 0.f;
                }
                ClampScroll(t);
            }
            ReapTabs();
            if (tabs.empty()) { window.close(); break; }
            AutoScroll();
            if (UpdateSmoothScroll()) drawNow = true;

            std::string wt = Active()->Title();
            if (wt != lastTitle) {
                window.setTitle(sf::String::fromUtf8(wt.begin(), wt.end()));
                lastTitle = wt;
            }

            if (notifier.Update(rend.Font(), winW)) drawNow = true;

            if (sizeDirty && sizeClock.getElapsedTime().asMilliseconds() > 500) {
                SaveSize(winW, winH);
                sizeDirty = false;
            }
            if (positionDirty && sizeClock.getElapsedTime().asMilliseconds() > 500) {
                SavePosition(winPos.x, winPos.y);
                positionDirty = false;
            }

            bool newBlinkOn = (blinkClock.getElapsedTime().asMilliseconds() % (2 * BLINK_MS)) < BLINK_MS;
            if (newBlinkOn != blinkOn) {
                blinkOn = newBlinkOn;
                drawNow = true;
            }
            if (drawNow) {
                std::vector<std::string> names;
                for (size_t i = 0; i < tabs.size(); i++)
                    names.push_back(tabs[i]->Title());
                window.clear(DEF_BG);
                rend.DrawTerminal(window, *Active(), focused, blinkOn);
                rend.DrawTabs(window, names, active, winW);
                notifier.Draw(window, rend.Font(), winW);
                if (settingsOpen) DrawSettings();
                window.display();
            }
            sf::sleep(sf::milliseconds(16));
        }

        SaveSize(winW, winH);
        SavePosition(winPos.x, winPos.y);
        SaveMacros(macros);
        for (size_t i = 0; i < tabs.size(); i++) {
            tabs[i]->ses.Stop();
            delete tabs[i];
        }
        tabs.clear();
        return 0;
    }

private:
    Tab *Active() { return tabs[(size_t)active]; }

    void Grid(int *cols, int *rows) const
    {
        int c = (int)winW / rend.cellW;
        int r = ((int)winH - TAB_H) / rend.cellH;
        *cols = c < 1 ? 1 : c;
        *rows = r < 1 ? 1 : r;
    }

    void ResizeTerminals()
    {
        int cols, rows;
        Grid(&cols, &rows);
        for (size_t i = 0; i < tabs.size(); i++) {
            Tab *t = tabs[i];
            if (cols != t->term.scr.cols || rows != t->term.scr.rows) {
                t->term.Resize(cols, rows);
                t->ses.Resize(cols, rows, (int)winW, (int)winH - TAB_H);
                t->sel.Clear();
            }
        }
    }

    bool NewTab(const std::string &cwd)
    {
        int cols, rows;
        Grid(&cols, &rows);
        Tab *t = new Tab();
        t->number = ++tabCounter;
        t->term.Resize(cols, rows);
        if (!t->ses.Start(cols, rows, (int)winW, (int)winH - TAB_H, cwd)) {
            delete t;
            return false;
        }
        tabs.push_back(t);
        active = (int)tabs.size() - 1;
        return true;
    }

    void CloseTab(int i)
    {
        if (i < 0 || i >= (int)tabs.size()) return;
        tabs[(size_t)i]->ses.Stop();
        delete tabs[(size_t)i];
        tabs.erase(tabs.begin() + i);
        if (i < active) active--;
        if (active >= (int)tabs.size()) active = (int)tabs.size() - 1;
        if (active < 0) active = 0;
    }

    void ReapTabs()
    {
        for (int i = (int)tabs.size() - 1; i >= 0; i--)
            if (!tabs[(size_t)i]->ses.alive) CloseTab(i);
    }

    void SwitchTab(int i)
    {
        if (i < 0 || i >= (int)tabs.size()) return;
        active = i;
    }

    void NextTab(int dir)
    {
        int n = (int)tabs.size();
        if (n > 0) active = (active + dir + n) % n;
    }

    void SettingsRect(float *x, float *y, float *w, float *h) const
    {
        *w = winW > 724 ? 700.f : (float)winW - 24.f;
        if (*w < 160.f) *w = (float)winW;
        *h = 170.f + (float)macros.size() * 25.f + 42.f;
        float maxH = winH > 24 ? (float)winH - 24.f : (float)winH;
        if (*h > maxH) *h = maxH;
        *x = ((float)winW - *w) / 2.f;
        *y = ((float)winH - *h) / 2.f;
    }

    void ClampSettingsScroll()
    {
        float x, y, w, h;
        SettingsRect(&x, &y, &w, &h);
        int maxScroll = (int)macros.size() * 25 - ((int)h - 213);
        if (maxScroll < 0) maxScroll = 0;
        maxScroll = (maxScroll / 25) * 25;
        if (settingsScroll < 0) settingsScroll = 0;
        if (settingsScroll > maxScroll) settingsScroll = maxScroll;
    }

    int FindInstalledFont(const std::string &path) const
    {
        for (size_t i = 0; i < installedFonts.size(); i++)
            if (installedFonts[i].path == path) return (int)i;
        return -1;
    }

    int VisibleFontRows() const
    {
        float x, y, w, h;
        SettingsRect(&x, &y, &w, &h);
        int rows = ((int)h - 246) / 25;
        if (rows > 6) rows = 6;
        if (rows < 0) rows = 0;
        return rows;
    }

    static void AppendFontSearchCodePoint(std::string &text, unsigned int codePoint)
    {
        if (codePoint <= 0x7F) {
            text += (char)codePoint;
        } else if (codePoint <= 0x7FF) {
            text += (char)(0xC0 | (codePoint >> 6));
            text += (char)(0x80 | (codePoint & 0x3F));
        } else if (codePoint <= 0xFFFF) {
            text += (char)(0xE0 | (codePoint >> 12));
            text += (char)(0x80 | ((codePoint >> 6) & 0x3F));
            text += (char)(0x80 | (codePoint & 0x3F));
        } else {
            text += (char)(0xF0 | (codePoint >> 18));
            text += (char)(0x80 | ((codePoint >> 12) & 0x3F));
            text += (char)(0x80 | ((codePoint >> 6) & 0x3F));
            text += (char)(0x80 | (codePoint & 0x3F));
        }
    }

    static std::string FoldFontSearchText(const std::string &text)
    {
        std::string folded;
        for (size_t i = 0; i < text.size();) {
            unsigned char first = (unsigned char)text[i];
            unsigned int codePoint = first;
            size_t length = 1;
            if ((first & 0xE0) == 0xC0 && i + 1 < text.size()) {
                codePoint = ((unsigned int)(first & 0x1F) << 6) |
                            ((unsigned char)text[i + 1] & 0x3F);
                length = 2;
            } else if ((first & 0xF0) == 0xE0 && i + 2 < text.size()) {
                codePoint = ((unsigned int)(first & 0x0F) << 12) |
                            (((unsigned char)text[i + 1] & 0x3F) << 6) |
                            ((unsigned char)text[i + 2] & 0x3F);
                length = 3;
            } else if ((first & 0xF8) == 0xF0 && i + 3 < text.size()) {
                codePoint = ((unsigned int)(first & 0x07) << 18) |
                            (((unsigned char)text[i + 1] & 0x3F) << 12) |
                            (((unsigned char)text[i + 2] & 0x3F) << 6) |
                            ((unsigned char)text[i + 3] & 0x3F);
                length = 4;
            }
            i += length;

            if (codePoint >= 'A' && codePoint <= 'Z')
                codePoint += 'a' - 'A';
            else if ((codePoint >= 0x00C0 && codePoint <= 0x00D6) ||
                     (codePoint >= 0x00D8 && codePoint <= 0x00DE))
                codePoint += 0x20;
            else if (codePoint == 0x0401)
                codePoint = 0x0451;
            else if (codePoint >= 0x0410 && codePoint <= 0x042F)
                codePoint += 0x20;
            else if ((codePoint >= 0x0391 && codePoint <= 0x03A1) ||
                     (codePoint >= 0x03A3 && codePoint <= 0x03AB))
                codePoint += 0x20;
            AppendFontSearchCodePoint(folded, codePoint);
        }
        return folded;
    }

    static bool FontNameMatches(const std::string &name, const std::string &query)
    {
        return FoldFontSearchText(name).find(FoldFontSearchText(query)) !=
               std::string::npos;
    }

    std::vector<int> FilteredFontIndices() const
    {
        std::vector<int> matches;
        for (size_t i = 0; i < installedFonts.size(); i++)
            if (FontNameMatches(installedFonts[i].name, fontSearch))
                matches.push_back((int)i);
        return matches;
    }

    sf::Font *FontPreview(int index, const std::vector<int> &needed)
    {
        for (int i = 0; i < FONT_PREVIEW_CACHE_SIZE; i++)
            if (fontPreviewIndices[i] == index)
                return fontPreviewFonts[i];

        int slot = -1;
        for (int i = 0; i < FONT_PREVIEW_CACHE_SIZE; i++)
            if (fontPreviewIndices[i] < 0) {
                slot = i;
                break;
            }
        if (slot < 0) {
            for (int i = 0; i < FONT_PREVIEW_CACHE_SIZE; i++) {
                bool visible = false;
                for (size_t j = 0; j < needed.size(); j++)
                    if (fontPreviewIndices[i] == needed[j]) {
                        visible = true;
                        break;
                    }
                if (!visible) {
                    slot = i;
                    break;
                }
            }
        }
        if (slot < 0) return NULL;

        delete fontPreviewFonts[slot];
        fontPreviewFonts[slot] = NULL;
        fontPreviewIndices[slot] = index;
        sf::Font *preview = new sf::Font();
        if (!preview->loadFromFile(installedFonts[(size_t)index].path)) {
            fprintf(stderr, "vlad-terminal: cannot open font preview: %s\n",
                    installedFonts[(size_t)index].path.c_str());
            delete preview;
            return NULL;
        }
        preview->setSmooth(false);
        fontPreviewFonts[slot] = preview;
        return preview;
    }

    void ResetFontSearchResults()
    {
        fontListScroll = 0;
        fontListScrollVisual = 0.f;
        fontListHighlight = 0;
        ClampFontListScroll();
    }

    void RemoveLastFontSearchCharacter()
    {
        if (fontSearch.empty()) return;
        size_t start = fontSearch.size() - 1;
        while (start > 0 &&
               ((unsigned char)fontSearch[start] & 0xC0) == 0x80)
            start--;
        fontSearch.erase(start);
        ResetFontSearchResults();
    }

    void ClampFontListScroll()
    {
        int maxScroll = (int)FilteredFontIndices().size() - VisibleFontRows();
        if (maxScroll < 0) maxScroll = 0;
        if (fontListScroll < 0) fontListScroll = 0;
        if (fontListScroll > maxScroll) fontListScroll = maxScroll;
    }

    void DrawColorSettings(float x, float y, float w, float)
    {
        const float left = x + 15.f;
        const float top = y + 98.f;
        const float gap = 8.f;
        const float basicW = (w - 30.f - 3.f * gap) / 4.f;
        const int basicSlots[] = {0, 1, 2, 19};
        for (int i = 0; i < 4; i++) {
            float bx = left + (float)i * (basicW + gap);
            DrawRoundedRect(window, bx, top, basicW, 30.f, 6.f,
                            sf::Color(35, 41, 52),
                            selectedThemeColor == basicSlots[i] ?
                                sf::Color(100, 158, 222) :
                                sf::Color(62, 73, 91));
            const char *names[] = {"Text", "Background", "Selection", "Cursor"};
            DrawLabel(window, uiFont, names[i], 11,
                      sf::Color(221, 225, 233), bx + 8.f, top + 8.f);
            DrawRoundedRect(window, bx + basicW - 31.f, top + 5.f, 22.f, 20.f,
                            4.f, GetThemeColor(basicSlots[i]),
                            sf::Color(115, 125, 143));
        }

        const float ansiY = top + 39.f;
        const float cellW = (w - 30.f - 7.f * gap) / 8.f;
        for (int i = 0; i < 16; i++) {
            int col = i % 8;
            int row = i / 8;
            float bx = left + (float)col * (cellW + gap);
            float by = ansiY + (float)row * 27.f;
            DrawRoundedRect(window, bx, by, cellW, 22.f, 4.f,
                            GetThemeColor(i + 3),
                            selectedThemeColor == i + 3 ?
                                sf::Color(245, 248, 255) :
                                sf::Color(74, 84, 101));
            char number[4];
            snprintf(number, sizeof number, "%d", i);
            sf::Color swatch = GetThemeColor(i + 3);
            int brightness = ((int)swatch.r * 299 + (int)swatch.g * 587 +
                              (int)swatch.b * 114) / 1000;
            sf::Color color = brightness < 128 ? sf::Color(240, 240, 240) :
                                                 sf::Color(25, 28, 34);
            DrawLabel(window, uiFont, number, 10, color, bx + 4.f, by + 5.f);
        }

        const float nameY = ansiY + 61.f;
        std::string name = ThemeColorName(selectedThemeColor);
        DrawLabel(window, uiFont,
                  sf::String::fromUtf8(name.begin(), name.end()), 12,
                  sf::Color(221, 225, 233), left, nameY);
        sf::Color selected = GetThemeColor(selectedThemeColor);
        DrawRoundedRect(window, x + w - 61.f, nameY - 2.f, 44.f, 22.f, 5.f,
                        selected, sf::Color(120, 130, 147));

        const char *channels[] = {"R", "G", "B"};
        const sf::Uint8 values[] = {selected.r, selected.g, selected.b};
        const float sliderX = left + 36.f;
        const float sliderW = w - 30.f - 36.f - 48.f;
        const float sliderTop = nameY + 28.f;
        for (int i = 0; i < 3; i++) {
            float sy = sliderTop + (float)i * 29.f;
            DrawLabel(window, uiFont, channels[i], 11,
                      sf::Color(190, 199, 212), left, sy + 3.f);
            DrawRoundedRect(window, sliderX, sy + 4.f, sliderW, 12.f, 5.f,
                            sf::Color(44, 51, 64));
            float fillW = sliderW * (float)values[i] / 255.f;
            if (fillW > 0.f)
                DrawRoundedRect(window, sliderX, sy + 4.f, fillW, 12.f, 5.f,
                                i == 0 ? sf::Color(205, 76, 76) :
                                i == 1 ? sf::Color(69, 173, 104) :
                                         sf::Color(78, 123, 212));
            float knobX = sliderX + fillW;
            DrawRoundedRect(window, knobX - 3.f, sy + 1.f, 6.f, 18.f, 3.f,
                            sf::Color(230, 235, 243));
            char value[8];
            snprintf(value, sizeof value, "%u", (unsigned)values[i]);
            DrawLabel(window, uiFont, value, 10,
                      sf::Color(190, 199, 212), x + w - 39.f, sy + 3.f);
        }
    }

    void DrawSettings()
    {
        sf::RectangleShape shade(sf::Vector2f((float)winW, (float)winH));
        shade.setFillColor(sf::Color(5, 8, 14, 175));
        window.draw(shade);

        float x, y, w, h;
        SettingsRect(&x, &y, &w, &h);
        DrawRoundedRect(window, x + 3.f, y + 6.f, w, h, 14.f,
                        sf::Color(0, 0, 0, 115));
        DrawRoundedRect(window, x, y, w, h, 14.f, sf::Color(29, 33, 42),
                        sf::Color(77, 89, 110));
        DrawRoundedRect(window, x + 1.f, y + 1.f, w - 2.f, 53.f, 13.f,
                        sf::Color(38, 44, 56));
        std::string heading = "Settings";
        std::string subtitle = fontStatus.empty()
            ? "Choose a font, size, and keyboard shortcuts" : fontStatus;
        DrawLabel(window, uiFont, sf::String::fromUtf8(heading.begin(),
                  heading.end()), 19, sf::Color(244, 246, 250), x + 22.f,
                  y + 11.f, true);
        DrawLabel(window, uiFont, sf::String::fromUtf8(subtitle.begin(),
                  subtitle.end()), 12,
                  fontStatus.empty() ? sf::Color(157, 168, 186) :
                      (fontStatusOk ? sf::Color(131, 215, 170) :
                                      sf::Color(255, 139, 128)),
                  x + 22.f, y + 34.f);
        DrawRoundedRect(window, x + w - 43.f, y + 11.f, 29.f, 29.f, 8.f,
                        sf::Color(53, 61, 75));
        DrawLabel(window, uiFont, "X", 14, sf::Color(205, 211, 220),
                  x + w - 34.f, y + 15.f, true);

        const float tabY = y + 58.f;
        const float tabW = (w - 36.f) / 2.f;
        for (int i = 0; i < 2; i++) {
            float tabX = x + 12.f + (float)i * (tabW + 12.f);
            DrawRoundedRect(window, tabX, tabY, tabW, 29.f, 7.f,
                settingsPage == i ? sf::Color(55, 93, 139) :
                                    sf::Color(35, 41, 52),
                settingsPage == i ? sf::Color(100, 158, 222) :
                                    sf::Color(62, 73, 91));
            const char *label = i == 0 ? "General" : "Colors";
            DrawLabel(window, uiFont, label, 12, sf::Color(226, 232, 241),
                      tabX + tabW / 2.f - (i == 0 ? 17.f : 15.f), tabY + 6.f);
        }

        if (settingsPage == 0) {
        float fontY = y + 98.f;
        float fontX = x + 15.f;
        float fontW = w - 30.f;
        DrawRoundedRect(window, fontX, fontY, fontW, 29.f, 7.f,
                        fontListOpen ? sf::Color(43, 52, 67) : sf::Color(35, 41, 52),
                        fontListOpen ? sf::Color(91, 145, 210) : sf::Color(62, 73, 91));
        std::string                 currentFont = "Choose an installed font";
        sf::Color currentFontColor(128, 140, 158);
        if (selectedFont >= 0 && selectedFont < (int)installedFonts.size()) {
            currentFont = installedFonts[(size_t)selectedFont].name;
            currentFontColor = sf::Color(190, 207, 231);
        } else if (!fontPath.empty()) {
            currentFont = "Current font is not in the list";
            currentFontColor = sf::Color(255, 139, 128);
        }
        sf::String fontLabel = sf::String::fromUtf8(currentFont.begin(), currentFont.end());
        float uiCharW = uiFont.getGlyph('M', 12, false).advance;
        size_t maxChars = fontW > 30.f && uiCharW > 0.f
            ? (size_t)((fontW - 45.f) / uiCharW) : 4;
        if (maxChars < 4) maxChars = 4;
        if (fontLabel.getSize() > maxChars)
            fontLabel = fontLabel.substring(0, maxChars - 3) + sf::String("...");
        DrawLabel(window, uiFont, fontLabel, 12, currentFontColor,
                  fontX + 9.f, fontY + 6.f);
        DrawRoundedRect(window, x + w - 43.f, fontY + 3.f, 25.f, 23.f, 6.f,
                        sf::Color(49, 58, 73));
        DrawLabel(window, uiFont, "v", 12, sf::Color(210, 220, 232),
                  x + w - 35.f, fontY + 6.f, true);

        DrawLabel(window, uiFont, "Font size", 12,
                  sf::Color(221, 225, 233), x + 22.f, y + 136.f);
        float sizeY = y + 132.f;
        float minusX = x + w - 126.f;
        float valueX = x + w - 97.f;
        float plusX = x + w - 42.f;
        DrawRoundedRect(window, minusX, sizeY, 25.f, 26.f, 6.f,
                        sf::Color(49, 58, 73));
        DrawLabel(window, uiFont, "-", 15, sf::Color(220, 226, 236),
                  minusX + 9.f, sizeY + 4.f, true);
        DrawRoundedRect(window, valueX, sizeY, 50.f, 26.f, 6.f,
                        sf::Color(35, 41, 52));
        char sizeText[16];
        snprintf(sizeText, sizeof sizeText, "%d px", rend.FontSize());
        DrawLabel(window, uiFont, sizeText, 12, sf::Color(190, 207, 231),
                  valueX + 8.f, sizeY + 6.f);
        DrawRoundedRect(window, plusX, sizeY, 25.f, 26.f, 6.f,
                        sf::Color(49, 58, 73));
        DrawLabel(window, uiFont, "+", 15, sf::Color(220, 226, 236),
                  plusX + 7.f, sizeY + 4.f, true);

        int visibleBottom = (int)(y + h - 43.f);
        for (size_t i = 0; i < macros.size(); i++) {
            float rowY = y + 170.f + (float)i * 25.f - settingsScroll;
            if (rowY < y + 170.f || rowY + 23.f > visibleBottom) continue;
            DrawRoundedRect(window, x + 12.f, rowY, w - 24.f, 23.f, 6.f,
                            i % 2 ? sf::Color(34, 39, 49) : sf::Color(32, 37, 47));
            std::string title = macros[i].name;
            DrawLabel(window, uiFont,
                sf::String::fromUtf8(title.begin(), title.end()), 13,
                sf::Color(221, 225, 233), x + 22.f, rowY + 3.f);

            std::string combo;
            if (macros[i].control) combo += "Ctrl + ";
            if (macros[i].shift) combo += "Shift + ";
            if (macros[i].alt) combo += "Alt + ";
            combo += KeyName(macros[i].key);
            bool recording = captureMacro == (int)i;
            float bx = x + w - 220.f;
            DrawRoundedRect(window, bx, rowY + 1.f, 198.f, 21.f, 6.f,
                            recording ? sf::Color(46, 91, 145) : sf::Color(48, 57, 72),
                            recording ? sf::Color(96, 166, 244) : sf::Color(65, 77, 96));
            std::string shown = recording ? "Press a key..." : combo;
            DrawLabel(window, uiFont,
                sf::String::fromUtf8(shown.begin(), shown.end()), 12,
                recording ? sf::Color(231, 242, 255) : sf::Color(190, 207, 231),
                bx + 9.f, rowY + 4.f);
        }

        if (fontListOpen) {
            int rows = VisibleFontRows();
            float searchY = y + 170.f;
            float listY = searchY + 33.f;
            float listX = x + 15.f;
            float listW = w - 30.f;
            DrawRoundedRect(window, listX, searchY, listW, 28.f, 7.f,
                            sf::Color(35, 41, 52), sf::Color(75, 96, 123));
            std::string queryLabel = fontSearch.empty()
                ? "Search fonts..." : fontSearch + "|";
            sf::String searchLabel = sf::String::fromUtf8(queryLabel.begin(),
                                                          queryLabel.end());
            size_t searchChars = uiCharW > 0.f
                ? (size_t)((listW - 24.f) / uiCharW) : 4;
            if (searchChars < 4) searchChars = 4;
            if (searchLabel.getSize() > searchChars)
                searchLabel = searchLabel.substring(0, searchChars - 3) +
                              sf::String("...");
            DrawLabel(window, uiFont, searchLabel, 12,
                      fontSearch.empty() ? sf::Color(128, 140, 158) :
                                           sf::Color(225, 232, 243),
                      listX + 9.f, searchY + 6.f);

            std::vector<int> matches = FilteredFontIndices();
            if (rows > 0) {
                float listH = (float)rows * 25.f;
                int firstIndex = (int)floorf(fontListScrollVisual);
                float fraction = fontListScrollVisual - (float)firstIndex;
                std::vector<int> previewNeeded;
                for (int i = 0; i <= rows; i++) {
                    int matchIndex = firstIndex + i;
                    if (matchIndex >= (int)matches.size()) break;
                    previewNeeded.push_back(matches[(size_t)matchIndex]);
                }
                sf::View previousView = window.getView();
                if (winW > 0 && winH > 0) {
                    sf::View listView(sf::FloatRect(listX, listY, listW, listH));
                    listView.setViewport(sf::FloatRect(
                        listX / (float)winW, listY / (float)winH,
                        listW / (float)winW, listH / (float)winH));
                    window.setView(listView);
                }
                DrawRoundedRect(window, listX, listY, listW, (float)rows * 25.f,
                                8.f, sf::Color(24, 29, 38), sf::Color(77, 89, 110));
                for (int i = 0; i <= rows; i++) {
                    int matchIndex = firstIndex + i;
                    if (matchIndex >= (int)matches.size()) break;
                    float rowY = listY + 2.f + ((float)i - fraction) * 25.f;
                    int index = matches[(size_t)matchIndex];
                    bool highlighted = matchIndex == fontListHighlight;
                    sf::Color rowColor = highlighted ? sf::Color(53, 91, 137) :
                        (index == selectedFont ? sf::Color(42, 59, 77) :
                                                 sf::Color(31, 37, 47));
                    DrawRoundedRect(window, listX + 4.f, rowY, listW - 8.f, 23.f,
                                    5.f, rowColor);
                    sf::Font *preview = FontPreview(index, previewNeeded);
                    sf::Font &labelFont = preview ? *preview : uiFont;
                    std::string name = installedFonts[(size_t)index].name;
                    sf::String label = sf::String::fromUtf8(name.begin(), name.end());
                    float charW = labelFont.getGlyph('M', 12, false).advance;
                    size_t rowChars = charW > 0.f
                        ? (size_t)((listW - 30.f) / charW) : 4;
                    if (rowChars < 4) rowChars = 4;
                    if (label.getSize() > rowChars)
                        label = label.substring(0, rowChars - 3) + sf::String("...");
                    DrawLabel(window, labelFont, label, 12,
                              sf::Color(225, 232, 243), listX + 13.f, rowY + 4.f);
                }
                if (matches.empty())
                    DrawLabel(window, uiFont, "No matching fonts", 12,
                              sf::Color(144, 154, 171), listX + 13.f,
                              listY + 8.f);
                window.setView(previousView);
            }
        }
        } else {
            DrawColorSettings(x, y, w, h);
        }

        float footerY = y + h - 39.f;
        DrawRoundedRect(window, x + 15.f, footerY, 112.f, 27.f, 8.f,
                        sf::Color(48, 55, 68));
        std::string reset = "Reset";
        DrawLabel(window, uiFont,
            sf::String::fromUtf8(reset.begin(), reset.end()), 12,
            sf::Color(199, 205, 216), x + 32.f, footerY + 5.f);
        std::string closeLabel = "Esc - close";
        DrawLabel(window, uiFont,
                  sf::String::fromUtf8(closeLabel.begin(), closeLabel.end()), 12,
                  sf::Color(144, 154, 171), x + w - 132.f, footerY + 6.f);
        if (!captureError.empty()) {
            DrawLabel(window, uiFont,
                sf::String::fromUtf8(captureError.begin(), captureError.end()), 12,
                sf::Color(255, 139, 128), x + 145.f, footerY + 6.f);
        }
    }

    void RunMacro(MacroAction action)
    {
        if (tabs.empty()) return;
        Tab *t = Active();
        switch (action) {
        case MACRO_NEW_TAB: NewTab(t->ses.Cwd()); break;
        case MACRO_CLOSE_TAB: CloseTab(active); break;
        case MACRO_KILL: t->ses.KillForeground(); break;
        case MACRO_COPY: CopySelection(); break;
        case MACRO_PASTE: Paste(); break;
        case MACRO_NEXT_TAB: NextTab(1); break;
        case MACRO_PREV_TAB: NextTab(-1); break;
        case MACRO_SCROLL_UP: {
            int page = t->term.scr.rows - 1;
            ScrollView(t, page < 1 ? 1 : page);
            break;
        }
        case MACRO_SCROLL_DOWN: {
            int page = t->term.scr.rows - 1;
            ScrollView(t, -(page < 1 ? 1 : page));
            break;
        }
        case MACRO_SCROLL_HOME: ScrollView(t, 1 << 30); break;
        case MACRO_SCROLL_END:
            t->scrollBack = 0;
            break;
        case MACRO_SETTINGS:
            SaveThemeColorChanges();
            draggingColorChannel = -1;
            settingsOpen = !settingsOpen;
            captureMacro = -1;
            fontListOpen = false;
            captureError.clear();
            break;
        }
    }

    void ApplyInstalledFont(int index)
    {
        if (index < 0 || index >= (int)installedFonts.size()) return;
        const std::string path = installedFonts[(size_t)index].path;
        if (!rend.SetFont(path)) {
            fontStatus = "Load failed; keeping previous font";
            fontStatusOk = false;
            fprintf(stderr, "vlad-terminal: failed to load font from %s\n", path.c_str());
            return;
        }
        fontPath = path;
        selectedFont = index;
        OnResize(winW, winH);
        if (!SaveFontPath(fontPath)) {
            fontStatus = "Font applied but could not be saved";
            fontStatusOk = false;
            return;
        }
        fontStatus = "Font applied and saved";
        fontStatusOk = true;
    }

    void ChangeFontSize(int delta)
    {
        int newSize = rend.FontSize() + delta;
        if (newSize < MIN_FONT_SIZE || newSize > MAX_FONT_SIZE) return;
        rend.SetFontSize(newSize);
        ResizeTerminals();
        blinkClock.restart();
        if (!SaveFontSize(newSize)) {
            fontStatus = "Font size changed but could not be saved";
            fontStatusOk = false;
            return;
        }
        fontStatus = "Font size saved";
        fontStatusOk = true;
    }

    void SetThemeChannel(int channel, int mx, float x, float w)
    {
        if (channel < 0 || channel > 2) return;
        const float sliderX = x + 51.f;
        const float sliderW = w - 114.f;
        if (sliderW <= 0.f) return;
        float amount = ((float)mx - sliderX) / sliderW;
        if (amount < 0.f) amount = 0.f;
        if (amount > 1.f) amount = 1.f;
        sf::Color oldColor = GetThemeColor(selectedThemeColor);
        sf::Color newColor = oldColor;
        sf::Uint8 value = (sf::Uint8)(amount * 255.f + 0.5f);
        if (channel == 0) newColor.r = value;
        else if (channel == 1) newColor.g = value;
        else newColor.b = value;
        if (oldColor == newColor) return;
        if (selectedThemeColor < 19) {
            for (size_t i = 0; i < tabs.size(); i++)
                tabs[i]->term.ReplaceColor(oldColor, newColor);
        }
        SetThemeColor(selectedThemeColor, newColor);
        themeColorDirty = true;
    }

    void SaveThemeColorChanges()
    {
        if (!themeColorDirty) return;
        if (!SaveThemeColors())
            fprintf(stderr, "vlad-terminal: cannot save terminal colors\n");
        themeColorDirty = false;
    }

    bool SettingsMouseDown(int mx, int my)
    {
        if (mx < 0 || my < 0) return true;
        float x, y, w, h;
        SettingsRect(&x, &y, &w, &h);
        if (mx < x || mx > x + w || my < y || my > y + h) {
            SaveThemeColorChanges();
            draggingColorChannel = -1;
            settingsOpen = false;
            captureMacro = -1;
            fontListOpen = false;
            return true;
        }
        if (my < y + 50.f && mx > x + w - 48.f) {
            SaveThemeColorChanges();
            draggingColorChannel = -1;
            settingsOpen = false;
            captureMacro = -1;
            fontListOpen = false;
            return true;
        }
        if (my >= y + 57.f && my <= y + 89.f) {
            if (mx >= x + 12.f && mx < x + 12.f + (w - 36.f) / 2.f)
                settingsPage = 0;
            else if (mx >= x + 24.f + (w - 36.f) / 2.f && mx <= x + w - 12.f)
                settingsPage = 1;
            fontListOpen = false;
            settingsScroll = 0;
            SaveThemeColorChanges();
            draggingColorChannel = -1;
            return true;
        }
        if (fontListOpen) {
            float listX = x + 15.f;
            float searchY = y + 170.f;
            float listY = searchY + 33.f;
            int rows = VisibleFontRows();
            if (mx >= listX && mx <= x + w - 15.f && my >= searchY &&
                my < searchY + 28.f)
                return true;
            float listBottom = listY + rows * 25.f;
            if (mx >= listX && mx <= x + w - 15.f && my >= listY &&
                my < listBottom && rows > 0) {
                int firstIndex = (int)floorf(fontListScrollVisual);
                float fraction = fontListScrollVisual - (float)firstIndex;
                std::vector<int> matches = FilteredFontIndices();
                for (int i = 0; i <= rows; i++) {
                    int matchIndex = firstIndex + i;
                    if (matchIndex >= (int)matches.size()) break;
                    int index = matches[(size_t)matchIndex];
                    float rowY = listY + 2.f + ((float)i - fraction) * 25.f;
                    if (my >= rowY && my < rowY + 23.f) {
                        ApplyInstalledFont(index);
                        fontListOpen = false;
                        break;
                    }
                }
                return true;
            }
            if (my >= y + 97.f && my <= y + 128.f) {
                fontListOpen = false;
                return true;
            }
            fontListOpen = false;
        }
        if (settingsPage == 1) {
            if (my >= y + 98.f && my <= y + 128.f) {
                float gap = 8.f;
                float basicW = (w - 30.f - 3.f * gap) / 4.f;
                int slot = (int)((mx - (x + 15.f)) / (basicW + gap));
                if (slot >= 0 && slot < 4)
                    selectedThemeColor = slot == 3 ? 19 : slot;
                return true;
            }
            float ansiY = y + 137.f;
            if (my >= ansiY && my < ansiY + 49.f) {
                float gap = 8.f;
                float cellW = (w - 30.f - 7.f * gap) / 8.f;
                int col = (int)((mx - (x + 15.f)) / (cellW + gap));
                int row = (int)((my - ansiY) / 27.f);
                if (col >= 0 && col < 8 && row >= 0 && row < 2)
                    selectedThemeColor = 3 + row * 8 + col;
                return true;
            }
            float sliderTop = y + 98.f + 39.f + 61.f + 28.f;
            for (int channel = 0; channel < 3; channel++) {
                float sy = sliderTop + (float)channel * 29.f;
                if (my >= sy && my <= sy + 20.f) {
                    draggingColorChannel = channel;
                    SetThemeChannel(channel, mx, x, w);
                    return true;
                }
            }
            if (my >= y + h - 40.f && mx < x + 140.f) {
                sf::Color old[THEME_COLOR_COUNT];
                for (int i = 0; i < THEME_COLOR_COUNT; i++)
                    old[i] = GetThemeColor(i);
                ResetThemeColors();
                sf::Color reset[THEME_COLOR_COUNT];
                for (int i = 0; i < THEME_COLOR_COUNT; i++)
                    reset[i] = GetThemeColor(i);
                for (size_t j = 0; j < tabs.size(); j++)
                    tabs[j]->term.ReplaceColors(old, reset, 19);
                if (!SaveThemeColors())
                    fprintf(stderr, "vlad-terminal: cannot save terminal colors\n");
                themeColorDirty = false;
                return true;
            }
            return true;
        }
        if (my >= y + 97.f && my <= y + 128.f) {
            captureMacro = -1;
            if (installedFonts.empty()) {
                fontStatus = "Installed font list is unavailable";
                fontStatusOk = false;
            } else {
                fontListOpen = true;
                fontSearch.clear();
                std::vector<int> matches = FilteredFontIndices();
                fontListHighlight = 0;
                for (size_t i = 0; i < matches.size(); i++)
                    if (matches[i] == selectedFont) {
                        fontListHighlight = (int)i;
                        break;
                    }
                fontListScroll = 0;
                int rows = VisibleFontRows();
                if (rows > 0 && fontListHighlight >= rows)
                    fontListScroll = fontListHighlight - rows + 1;
                ClampFontListScroll();
                fontListScrollVisual = (float)fontListScroll;
                fontStatus.clear();
            }
            return true;
        }
        if (my >= y + h - 40.f && mx < x + 140.f) {
            macros = DefaultMacros();
            SaveMacros(macros);
            captureMacro = -1;
            fontListOpen = false;
            captureError.clear();
            settingsScroll = 0;
            return true;
        }
        if (my >= y + 132.f && my < y + 162.f) {
            if (mx >= x + w - 130.f && mx <= x + w - 100.f)
                ChangeFontSize(-1);
            else if (mx >= x + w - 46.f && mx <= x + w - 16.f)
                ChangeFontSize(1);
            return true;
        }
        if (my >= y + 170.f && my < y + h - 43.f) {
            int row = (int)(my - (y + 170.f) + settingsScroll) / 25;
            if (row >= 0 && row < (int)macros.size() &&
                mx >= x + w - 225.f && mx <= x + w - 15.f) {
                captureMacro = row;
                fontListOpen = false;
                captureError.clear();
                return true;
            }
        }
        return true;
    }

    void OnResize(unsigned w, unsigned h)
    {
        winW = w;
        winH = h;
        sizeDirty = true;
        sizeClock.restart();
        window.setView(sf::View(sf::FloatRect(0.f, 0.f, (float)w, (float)h)));

        ResizeTerminals();
    }

    // --- scrollback ---

    void ClampScroll(Tab *t)
    {
        int hist = (int)t->term.scr.history.size();
        if (t->scrollBack > hist) t->scrollBack = hist;
        if (t->scrollBack < 0) t->scrollBack = 0;
        if (t->smoothScrollBack > (float)hist) t->smoothScrollBack = (float)hist;
        if (t->smoothScrollBack < 0.f) t->smoothScrollBack = 0.f;
    }

    // delta > 0 moves back in history; delta < 0 moves toward current output.
    void ScrollView(Tab *t, int delta)
    {
        t->scrollBack += delta;
        ClampScroll(t);
    }

    bool UpdateSmoothScroll()
    {
        float dt = smoothClock.restart().asSeconds();
        if (dt > 0.1f) dt = 0.1f;
        float k = 1.f - expf(-12.f * dt);
        bool changing = false;
        if (settingsOpen && fontListOpen) {
            int maxFontScroll = (int)FilteredFontIndices().size() -
                                VisibleFontRows();
            if (maxFontScroll < 0) maxFontScroll = 0;
            if (fontListScroll < 0) fontListScroll = 0;
            if (fontListScroll > maxFontScroll) fontListScroll = maxFontScroll;
            if (fontListScrollVisual > (float)maxFontScroll)
                fontListScrollVisual = (float)maxFontScroll;
            fontListScrollVisual +=
                ((float)fontListScroll - fontListScrollVisual) * k;
            if (fabsf((float)fontListScroll - fontListScrollVisual) < 0.015f)
                fontListScrollVisual = (float)fontListScroll;
            else changing = true;
        }
        for (size_t i = 0; i < tabs.size(); i++) {
            Tab *t = tabs[i];
            t->smoothScrollBack += ((float)t->scrollBack - t->smoothScrollBack) * k;
            if (fabsf((float)t->scrollBack - t->smoothScrollBack) < 0.015f)
                t->smoothScrollBack = (float)t->scrollBack;
            else changing = true;
        }
        return changing;
    }

    // Absolute line number visible at window row.
    long long AbsLine(Tab *t, int row) const
    {
        return t->term.scr.scrollTotal - (long long)ceilf(t->smoothScrollBack) + row;
    }

    void OnWheel(float delta)
    {
        if (settingsOpen) {
            if (fontListOpen) {
                fontListScroll -= (int)(delta * 3.f);
                ClampFontListScroll();
                int rows = VisibleFontRows();
                if (rows > 0) {
                    if (fontListHighlight < fontListScroll)
                        fontListHighlight = fontListScroll;
                    if (fontListHighlight >= fontListScroll + rows)
                        fontListHighlight = fontListScroll + rows - 1;
                }
            } else {
                settingsScroll -= (int)(delta * 3.f * 25.f);
                ClampSettingsScroll();
            }
            return;
        }
        if (tabs.empty()) return;
        Tab *t = Active();
        wheelAcc += delta * 3.f;                 // three lines per wheel notch
        int lines = (int)wheelAcc;
        wheelAcc -= (float)lines;
        if (lines == 0) return;

        if (t->term.InAlt()) {                   // in less/vim, wheel becomes arrow keys
            bool app = t->term.appCursor;
            const char *up = app ? "\x1bOA" : "\x1b[A";
            const char *dn = app ? "\x1bOB" : "\x1b[B";
            std::string seq;
            for (int i = 0; i < (lines < 0 ? -lines : lines); i++)
                seq += (lines > 0) ? up : dn;
            t->ses.Send(seq);
            return;
        }
        ScrollView(t, lines);
    }

    // Scroll history when dragging a selection beyond the top or bottom edge.
    void AutoScroll()
    {
        Tab *t = Active();
        if (settingsOpen || !t->sel.dragging || t->term.InAlt()) return;
        if (autoClock.getElapsedTime().asMilliseconds() < 40) return;
        sf::Vector2i m = sf::Mouse::getPosition(window);
        int dir = 0;
        if (m.y < TAB_H) dir = 1;
        else if (m.y >= (int)winH) dir = -1;
        if (!dir) return;
        autoClock.restart();
        ScrollView(t, dir);
        int cx, cy;
        CellAt(m.x, m.y, &cx, &cy);
        t->sel.Update(cx, AbsLine(t, cy));
    }

    // --- terminal input ---

    void SendInput(const std::string &s)
    {
        Tab *t = Active();
        t->sel.Clear();                      // input clears the selection
        t->scrollBack = 0;                   // and returns to current output
        t->smoothScrollBack = 0.f;
        blinkClock.restart();                // keep the cursor visible while typing
        t->ses.Send(s);
    }

    void CopySelection()
    {
        Tab *t = Active();
        std::string s = SelectionText(t->term.scr, t->sel);
        if (s.empty()) return;
        sf::Clipboard::setString(sf::String::fromUtf8(s.begin(), s.end()));
    }

    void Paste()
    {
        std::basic_string<sf::Uint8> u = sf::Clipboard::getString().toUtf8();
        std::string s(u.begin(), u.end());
        for (size_t i = 0; i < s.size(); i++)
            if (s[i] == '\n') s[i] = '\r';
        if (!s.empty()) SendInput(s);
    }

    void OnKey(const sf::Event::KeyEvent &k)
    {
        if (captureMacro >= 0) {
            if (k.code == sf::Keyboard::Escape) {
                captureMacro = -1;
                captureError.clear();
                return;
            }
            if (k.code == sf::Keyboard::LControl || k.code == sf::Keyboard::RControl ||
                k.code == sf::Keyboard::LShift || k.code == sf::Keyboard::RShift ||
                k.code == sf::Keyboard::LAlt || k.code == sf::Keyboard::RAlt ||
                k.code == sf::Keyboard::LSystem || k.code == sf::Keyboard::RSystem)
                return;
            if (k.code == sf::Keyboard::Unknown) return;
            for (size_t i = 0; i < macros.size(); i++) {
                if ((int)i != captureMacro && macros[i].key == k.code &&
                    macros[i].control == k.control && macros[i].shift == k.shift &&
                    macros[i].alt == k.alt) {
                    captureError = "Shortcut is already assigned";
                    return;
                }
            }
            MacroBinding &m = macros[(size_t)captureMacro];
            m.key = k.code;
            m.control = k.control;
            m.shift = k.shift;
            m.alt = k.alt;
            captureMacro = -1;
            captureError.clear();
            SaveMacros(macros);
            return;
        }

        if (settingsOpen) {
            if (fontListOpen) {
                if (k.code == sf::Keyboard::Escape) {
                    fontListOpen = false;
                    return;
                }
                if (k.code == sf::Keyboard::BackSpace) {
                    RemoveLastFontSearchCharacter();
                    return;
                }
                std::vector<int> matches = FilteredFontIndices();
                if (matches.empty()) return;
                if (k.code == sf::Keyboard::Up || k.code == sf::Keyboard::Down) {
                    int dir = k.code == sf::Keyboard::Up ? -1 : 1;
                    fontListHighlight += dir;
                    if (fontListHighlight < 0) fontListHighlight = 0;
                    if (fontListHighlight >= (int)matches.size())
                        fontListHighlight = (int)matches.size() - 1;
                    if (fontListHighlight < fontListScroll)
                        fontListScroll = fontListHighlight;
                    int rows = VisibleFontRows();
                    if (rows > 0 && fontListHighlight >= fontListScroll + rows)
                        fontListScroll = fontListHighlight - rows + 1;
                    ClampFontListScroll();
                    return;
                }
                if (k.code == sf::Keyboard::Return) {
                    ApplyInstalledFont(matches[(size_t)fontListHighlight]);
                    fontListOpen = false;
                    return;
                }
                return;
            }
            if (k.code == sf::Keyboard::Escape) {
                SaveThemeColorChanges();
                draggingColorChannel = -1;
                settingsOpen = false;
                captureError.clear();
                return;
            }
            return;
        }

        for (size_t i = 0; i < macros.size(); i++) {
            const MacroBinding &m = macros[i];
            if (m.key == k.code && m.control == k.control && m.shift == k.shift &&
                m.alt == k.alt &&
                !(Active()->term.InAlt() &&
                  (m.action == MACRO_SCROLL_UP || m.action == MACRO_SCROLL_DOWN ||
                   m.action == MACRO_SCROLL_HOME || m.action == MACRO_SCROLL_END))) {
                RunMacro(m.action);
                return;
            }
        }

        if (k.control && k.shift) return;

        // --- Ctrl+PgUp/PgDn and Ctrl+Tab remain configurable macro bindings ---
        if (k.control && !k.alt) {
            // --- Ctrl+letter -> control character ---
            if (k.code >= sf::Keyboard::A && k.code <= sf::Keyboard::Z) {
                SendInput(std::string(1, (char)(1 + (k.code - sf::Keyboard::A))));
                return;
            }
            if (k.code == sf::Keyboard::Space) {
                SendInput(std::string(1, '\0'));
                return;
            }
        }

        // --- special keys ---
        std::string seq = KeyToSeq(k.code, Active()->term.appCursor, k.shift);
        if (!seq.empty()) {
            if (k.alt) seq = "\x1b" + seq;
            SendInput(seq);
        }
    }

    void OnText(sf::Uint32 u)
    {
        if (settingsOpen) {
            if (fontListOpen && u >= 32 && u != 127) {
                AppendUtf8(fontSearch, u);
                ResetFontSearchResults();
            }
            return;
        }
        if (u < 32 || u == 127) return;      // handled in OnKey
        bool ctrl = sf::Keyboard::isKeyPressed(sf::Keyboard::LControl) ||
                    sf::Keyboard::isKeyPressed(sf::Keyboard::RControl);
        bool lalt = sf::Keyboard::isKeyPressed(sf::Keyboard::LAlt);
        bool ralt = sf::Keyboard::isKeyPressed(sf::Keyboard::RAlt);
        if (ctrl && !lalt && !ralt) return;  // Ctrl+... without AltGr

        std::string s;
        if (lalt && !ctrl) s += '\x1b';      // Alt+character -> ESC + character
        AppendUtf8(s, u);
        SendInput(s);
    }

    // --- mouse ---

    void CellAt(int mx, int my, int *cx, int *cy)
    {
        Screen &s = Active()->term.scr;
        int x = mx / rend.cellW;
        int y = (my - TAB_H) / rend.cellH;
        if (my < TAB_H) y = 0;
        if (x < 0) x = 0;
        if (x >= s.cols) x = s.cols - 1;
        if (y < 0) y = 0;
        if (y >= s.rows) y = s.rows - 1;
        *cx = x;
        *cy = y;
    }

    void TabBarClick(int x, sf::Mouse::Button b)
    {
        int n = (int)tabs.size();
        int tw = TabWidth(n, winW);
        int idx = x / tw;
        if (idx < n) {
            if (b == sf::Mouse::Middle) {
                CloseTab(idx);
            } else if (b == sf::Mouse::Left) {
                if (x >= (idx + 1) * tw - TAB_CLOSE_W) CloseTab(idx);
                else SwitchTab(idx);
            }
        } else if (b == sf::Mouse::Left && x >= n * tw && x < n * tw + TAB_H) {
            NewTab(n > 0 ? Active()->ses.Cwd() : std::string());
        }
    }

    void OnMouseDown(int x, int y, sf::Mouse::Button b)
    {
        if (settingsOpen) {
            if (b == sf::Mouse::Left) SettingsMouseDown(x, y);
            return;
        }
        if (b == sf::Mouse::Left && y >= 0 && y < TAB_H &&
            x >= (int)winW - 42) {
            settingsOpen = true;
            settingsScroll = 0;
            captureError.clear();
            return;
        }
        if (notifier.HitTest(x, y, winW)) {
            notifier.Dismiss();
            return;
        }
        if (y < TAB_H) {
            TabBarClick(x, b);
            return;
        }
        if (b == sf::Mouse::Left && !tabs.empty()) {
            int cx, cy;
            CellAt(x, y, &cx, &cy);
            Tab *t = Active();
            t->sel.Begin(cx, AbsLine(t, cy));
        }
    }

    void OnMouseMove(int x, int y)
    {
        if (settingsOpen) {
            if (draggingColorChannel >= 0) {
                float sx, sy, sw, sh;
                SettingsRect(&sx, &sy, &sw, &sh);
                SetThemeChannel(draggingColorChannel, x, sx, sw);
            }
            return;
        }
        if (tabs.empty()) return;
        Tab *t = Active();
        if (!t->sel.dragging) return;
        int cx, cy;
        CellAt(x, y, &cx, &cy);
        t->sel.Update(cx, AbsLine(t, cy));
    }

    void OnMouseUp()
    {
        if (settingsOpen) {
            SaveThemeColorChanges();
            draggingColorChannel = -1;
            return;
        }
        if (tabs.empty()) return;
        Active()->sel.End();
    }
};

int main()
{
    App app;
    return app.Run();
}
