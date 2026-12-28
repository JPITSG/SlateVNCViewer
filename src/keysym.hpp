#pragma once
#include <cstdint>

namespace slate {
// X11 keysyms, the way VNC names keys.
namespace key {
enum : std::uint32_t {
    Level3Shift = 0xfe03,
    LeftTab = 0xfe20,
    DeadGrave = 0xfe50,
    BackSpace = 0xff08,
    Tab = 0xff09,
    Return = 0xff0d,
    Pause = 0xff13,
    ScrollLock = 0xff14,
    SysReq = 0xff15,
    Escape = 0xff1b,
    Muhenkan = 0xff22,
    Henkan = 0xff23,
    Kana = 0xff27,
    Hankaku = 0xff2a,
    Hangul = 0xff31,
    Hanja = 0xff34,
    Home = 0xff50,
    Left = 0xff51,
    Up = 0xff52,
    Right = 0xff53,
    Down = 0xff54,
    PageUp = 0xff55,
    PageDown = 0xff56,
    End = 0xff57,
    Select = 0xff60,
    Print = 0xff61,
    Execute = 0xff62,
    Insert = 0xff63,
    Menu = 0xff67,
    Help = 0xff6a,
    Break = 0xff6b,
    NumLock = 0xff7f,
    PadEnter = 0xff8d,
    PadHome = 0xff95,
    PadLeft = 0xff96,
    PadUp = 0xff97,
    PadRight = 0xff98,
    PadDown = 0xff99,
    PadPageUp = 0xff9a,
    PadPageDown = 0xff9b,
    PadEnd = 0xff9c,
    PadBegin = 0xff9d,
    PadInsert = 0xff9e,
    PadDelete = 0xff9f,
    PadMultiply = 0xffaa,
    PadAdd = 0xffab,
    PadSeparator = 0xffac,
    PadSubtract = 0xffad,
    PadDecimal = 0xffae,
    PadDivide = 0xffaf,
    Pad0 = 0xffb0,
    F1 = 0xffbe,
    LeftShift = 0xffe1,
    RightShift = 0xffe2,
    LeftControl = 0xffe3,
    RightControl = 0xffe4,
    CapsLock = 0xffe5,
    LeftAlt = 0xffe9,
    RightAlt = 0xffea,
    LeftSuper = 0xffeb,
    RightSuper = 0xffec,
    Delete = 0xffff
};
}
// The keysym for a character, or 0 for a control character.
std::uint32_t keysym(std::uint32_t character);
// The dead key that adds this accent to the next letter, or 0.
std::uint32_t deadKeysym(std::uint32_t accent);
} // namespace slate
