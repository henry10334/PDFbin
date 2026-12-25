// PDFbin - the editing model of a single-line text field (see field_edit.h).
#include "core/text/field_edit.h"
#include <algorithm>
#include <cwctype>

namespace pdfbin::text {

namespace {

bool wordChar(wchar_t c) noexcept
{
    return std::iswalnum(c) != 0 || c == L'_';
}

void pushStep(std::vector<std::wstring>& stack, const std::wstring& before)
{
    stack.push_back(before);
    if (stack.size() > kFieldHistory)
        stack.erase(stack.begin());
}

} // namespace

size_t wordBack(const std::wstring& text, size_t at) noexcept
{
    at = std::min(at, text.size());
    while (at > 0 && !wordChar(text[at - 1]))
        --at;
    while (at > 0 && wordChar(text[at - 1]))
        --at;
    return at;
}

size_t wordForward(const std::wstring& text, size_t at) noexcept
{
    at = std::min(at, text.size());
    while (at < text.size() && wordChar(text[at]))
        ++at;
    while (at < text.size() && !wordChar(text[at]))
        ++at;
    return at;
}

void FieldEdit::clampTo(const std::wstring& text) noexcept
{
    caret = std::min(caret, text.size());
    anchor = std::min(anchor, text.size());
}

void FieldEdit::selectAll(const std::wstring& text) noexcept
{
    anchor = 0;
    caret = text.size();
}

void FieldEdit::moveTo(size_t at, bool extend) noexcept
{
    caret = at;
    if (!extend)
        anchor = at;
}

void FieldEdit::apply(const std::wstring& typed, FieldKey key, bool word, bool extend, std::wstring& text,
                      std::wstring* copied, const std::wstring& paste)
{
    if (copied)
        copied->clear();
    // The value before a change is one undo step; a run of typing is the one open step, which any
    // other key closes (and a change that leaves the text as it was records nothing).
    const bool typingNow = !typed.empty() && key == FieldKey::None;
    const auto remember = [&] {
        if (typingNow && this->typing)
            return;                      // the open step goes on
        pushStep(undo, text);
        redo.clear();
    };
    const auto replace = [&](size_t lo, size_t hi, const std::wstring& insert) {
        remember();
        text.replace(lo, hi - lo, insert);
        caret = anchor = lo + insert.size();
        typing = false;
    };
    auto [lo, hi] = range();
    if (!typingNow)
        typing = false;
    switch (key) {
    case FieldKey::SelectAll:
        selectAll(text);
        break;
    case FieldKey::Copy:
        if (hi > lo && copied)
            *copied = text.substr(lo, hi - lo);
        break;
    case FieldKey::Cut:
        if (hi > lo) {
            if (copied)
                *copied = text.substr(lo, hi - lo);
            replace(lo, hi, std::wstring());
        }
        break;
    case FieldKey::Paste: {
        // A single-line field takes the clipboard's line breaks as spaces.
        std::wstring pasted = paste;
        for (wchar_t& c : pasted)
            if (c == L'\n' || c == L'\r')
                c = L' ';
        replace(lo, hi, pasted);
        break;
    }
    case FieldKey::Undo:
    case FieldKey::Redo: {
        const bool back = key == FieldKey::Undo;
        std::vector<std::wstring>& from = back ? undo : redo;
        std::vector<std::wstring>& to = back ? redo : undo;
        if (!from.empty()) {
            pushStep(to, text);
            text = from.back();
            from.pop_back();
            caret = anchor = text.size();
        }
        break;
    }
    case FieldKey::Backspace:
    case FieldKey::Delete:
        if (hi > lo)
            replace(lo, hi, std::wstring());
        else if (key == FieldKey::Delete)
            replace(lo, word ? wordForward(text, lo) : std::min(lo + 1, text.size()), std::wstring());
        else if (lo > 0)
            replace(word ? wordBack(text, lo) : lo - 1, lo, std::wstring());
        break;
    case FieldKey::Back:
    case FieldKey::Forward:
    case FieldKey::Start:
    case FieldKey::End: {
        size_t at = caret;
        switch (key) {
        case FieldKey::Back:    at = word ? wordBack(text, at) : (at > 0 ? at - 1 : 0); break;
        case FieldKey::Forward: at = word ? wordForward(text, at) : std::min(at + 1, text.size()); break;
        case FieldKey::Start:   at = 0; break;
        case FieldKey::End:     at = text.size(); break;
        default: break;
        }
        moveTo(at, extend);
        break;
    }
    case FieldKey::None:
    default:
        break;
    }
    if (!typed.empty()) {
        const auto [a, b] = range();
        remember();
        text.replace(a, b - a, typed);
        caret = anchor = a + typed.size();
        typing = true;
    }
    clampTo(text);
}

} // namespace pdfbin::text
