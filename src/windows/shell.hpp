#pragma once
#include "controls.hpp"

namespace slate {
// The appearance, which every window of the app follows.
bool night();
void setNight(bool);
inline const Theme& palette() {
    return night() ? dark : light;
}

// A window whose title bar, buttons and check boxes are painted here. Text fields
// are ordinary Windows controls.
class Shell {
  public:
    HWND hwnd{};
    Shell() = default;
    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;
    virtual ~Shell();
    static Shell* from(HWND);
    // Handles messages of this thread as long as "running" agrees.
    static void loop(const std::function<bool()>& running);
    void redraw() const {
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }
    int dpi() const { return fonts.dpi; }
    void close() const { PostMessageW(hwnd, WM_CLOSE, 0, 0); }

    enum { Nothing, MinButton, MaxButton, CloseButton, FirstId = 10 };
    enum class Look { Plain, Border, Primary, Danger };
    struct Button {
        int id = Nothing;
        Rect area;
        Icon icon = None;
        Text text{};
        Look look = Look::Plain;
        bool enabled = true;
        Text tip{};
        bool on = false; // Stays highlighted.
        Color ink = CLR_INVALID;
        int room = 0; // For a text that changes, so that nothing moves with it.
        Font font = Medium;
    };
    void button(Draw&, const Button&);
    void hit(const Rect& r, int id, const Text& tip = {}) { hits.push_back({r, id, tip}); }
    RECT screenArea(int id) const; // Where a control is.

  protected:
    struct Hit {
        Rect area;
        int id;
        Text tip;
    };
    struct Field {
        int id;
        HWND window;
        Rect area; // Logical, without the frame.
        bool wanted, enabled;
    };
    struct Frame {
        const wchar_t* name; // Of the window class.
        Text title;
        DWORD style, extended;
        HWND owner;
        RECT place;
    };
    Fonts fonts;
    std::vector<Hit> hits;
    std::vector<Field> fields;
    int hot{}, pressed{}, focus{};
    int width{}, height{}; // Logical.
    bool ready{};          // Whether it may paint.
    static constexpr int bar = 44;

    int px(int v) const { return fonts.px(v); }
    int dip(int v) const { return fonts.dip(v); }
    bool create(const Frame&);
    void scale(int dpi);
    void dress();   // Tells Windows about the appearance.
    void present(); // Repaints everything at once, including the text fields.
    // The hint shows while the field is empty. It has to be a literal.
    HWND addField(int id, int limit, const wchar_t* hint = nullptr, DWORD style = 0);
    HWND fieldWindow(int id) const;
    Text value(int id) const;
    std::string secret(int id) const; // The same for a password.
    void setValue(int id, const Text&);
    int at(int x, int y) const;
    void explain(int id); // Shows the tip of a control soon.
    void hideTip();
    static bool control(); // Ctrl is down. With Alt it is AltGr, which types characters.
    // Whole steps of a mouse wheel. Touchpads send many small parts of one, which add up in "sum".
    static int steps(int& sum, int delta);

    void check(Draw&, int id, Rect, const Text& label, bool on, bool enabled = true, const Text& tip = {});
    void field(Draw&, int id, Rect, const Text& title, int inset = 0, bool enabled = true);
    void windowButtons(Draw&);

    virtual void paint(Draw&) = 0;
    virtual void action(int id) = 0;
    virtual void edited(int) {}
    virtual void enter() {}  // The Return key outside of a button.
    virtual void escape() {} // The Escape key.
    virtual bool translate(MSG&);
    virtual LRESULT handle(UINT, WPARAM, LPARAM);
    virtual bool activates() const { return true; } // Or leaves the keyboard to its owner.
    virtual SIZE smallest() const { return {}; }
    virtual int paintedHeight(int height) const { return height; } // In pixels.

  private:
    HBRUSH background{};
    HWND tipWindow{};
    int tipFor{};
    int captionId(int id) const { return id >= MinButton && id <= CloseButton; }
    void tab(bool back);
    void print(HDC, const RECT&);
    bool place();
    bool measure(RECT&);
    void render();
    void showTip();
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);
};

struct Item {
    enum Kind { Command, Heading, Line };
    int id = 0;
    Text text{};
    Icon icon = None;
    Text keys{};
    bool checked = false, enabled = true;
    Kind kind = Command;
};
// Shows a menu below "anchor", which is in screen coordinates. Returns the choice or 0.
int menu(HWND owner, const RECT& anchor, bool alignRight, const std::vector<Item>&);

enum class Tone { Normal, Good, Caution, Danger };
struct Question {
    Text title, heading, body;
    Icon icon = Info;
    Tone tone = Tone::Normal;
    std::vector<std::pair<Text, Text>> rows{}; // Such as keys and what they do.
    std::vector<Text> buttons{L"Close"};       // The first is the suggested one.
    Text* secret = nullptr;                    // Also asks for a password.
    bool visible = false;                      // Shows what is typed there.
};
// Returns the number of the button, or -1.
int ask(HWND owner, const Question&);
// Brings a window to the front, or the question that it waits for.
void toFront(HWND);
Color toneColor(const Theme&, Tone);
} // namespace slate
