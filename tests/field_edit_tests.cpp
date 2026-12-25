// PDFbin - tests of the text field's editing model (port of craft-libs text_adapter.rs `apply`,
// intent.rs, edit_history.rs). Run by geom_tests.cpp's main (the geom_tests project); returns the
// number of failed checks.
#include "core/text/field_edit.h"
#include <cstdio>
#include <string>
#include <utility>

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if (!ok)
        ++g_failed;
}

using pdfbin::text::FieldEdit;
using pdfbin::text::FieldKey;
using pdfbin::text::wordBack;
using pdfbin::text::wordForward;

// One input on `edit` / `text`: a key, or typed text.
void key(FieldEdit& e, std::wstring& text, FieldKey k, bool word = false, bool extend = false, std::wstring* copied = nullptr, const std::wstring& paste = L"")
{
    e.apply(L"", k, word, extend, text, copied, paste);
}

void type(FieldEdit& e, std::wstring& text, const std::wstring& typed)
{
    e.apply(typed, FieldKey::None, false, false, text, nullptr, L"");
}

} // namespace

// Returns the number of failed checks.
int runFieldEditTests()
{
    // Typing replaces the selection; a field opened on its text (select all) is replaced whole.
    {
        FieldEdit e;
        std::wstring text = L"find me";
        e.selectAll(text);
        check(e.range() == std::pair<size_t, size_t>(0, 7), "field: select all covers the text");
        type(e, text, L"clo");
        check(text == L"clo" && e.caret == 3 && e.anchor == 3, "field: typing replaces the selection, the caret after it");
    }
    // Copy needs a selection; Cut copies and deletes; Paste replaces newlines with spaces.
    {
        FieldEdit e;
        std::wstring text = L"hello world";
        e.caret = e.anchor = text.size();
        e.moveTo(6, true);                                    // shift+click at the word's start: "world" selected
        check(e.range() == std::pair<size_t, size_t>(6, 11) && e.caret == 6, "field: a move with Shift keeps the anchor");
        std::wstring copied;
        key(e, text, FieldKey::Copy, false, false, &copied);
        check(copied == L"world" && text == L"hello world", "field: copy puts the selection on the clipboard, text unchanged");
        e.moveTo(2, false);
        copied = L"untouched";
        key(e, text, FieldKey::Copy, false, false, &copied);
        check(copied.empty(), "field: copy with no selection copies nothing");
        e.selectAll(text);
        key(e, text, FieldKey::Cut, false, false, &copied);
        check(text.empty() && copied == L"hello world" && e.caret == 0, "field: cut empties the field and copies its text");
        key(e, text, FieldKey::Paste, false, false, nullptr, L"a\nb\r\nc");
        check(text == L"a b  c", "field: paste takes each line break as a space (pdfcraft `replace(['\\n', '\\r'], \" \")`)");
        e.selectAll(text);
        key(e, text, FieldKey::Paste, false, false, nullptr, L"x");
        check(text == L"x", "field: paste replaces the selection");
    }
    // Delete / Backspace: the selection, else one character, else a word with Ctrl.
    {
        FieldEdit e;
        std::wstring text = L"one two";
        e.caret = e.anchor = 7;
        key(e, text, FieldKey::Backspace);
        check(text == L"one tw" && e.caret == 6, "field: backspace deletes the character before the caret");
        key(e, text, FieldKey::Backspace, true);
        check(text == L"one " && e.caret == 4, "field: Ctrl+backspace deletes the word before the caret");
        key(e, text, FieldKey::Backspace, true);
        check(text.empty() && e.caret == 0, "field: Ctrl+backspace at the start deletes the rest");
        text = L"one two";
        e.caret = e.anchor = 0;
        key(e, text, FieldKey::Delete);
        check(text == L"ne two", "field: delete removes the character after the caret");
        key(e, text, FieldKey::Delete, true);
        check(text == L"two" && e.caret == 0, "field: Ctrl+delete removes the word after the caret and the space with it");
        text = L"one two";
        e.anchor = 1;
        e.caret = 4;
        key(e, text, FieldKey::Delete);
        check(text == L"otwo" && e.caret == 1, "field: delete with a selection removes the selection only");
    }
    // Moves: by a character, by a word with Ctrl, to the ends; Shift extends.
    {
        FieldEdit e;
        std::wstring text = L"the quick brown fox";
        e.caret = e.anchor = 0;
        key(e, text, FieldKey::Forward);
        key(e, text, FieldKey::Forward);
        check(e.caret == 2 && e.anchor == 2, "field: right moves the caret by a character and drops the anchor");
        key(e, text, FieldKey::Forward, true, true);
        check(e.caret == 4 && e.anchor == 2, "field: Ctrl+right goes to the next word's start, Shift keeps the anchor");
        key(e, text, FieldKey::Forward, true, true);
        check(e.caret == 10 && e.range() == std::pair<size_t, size_t>(2, 10), "field: Ctrl+right again reaches the word after");
        key(e, text, FieldKey::End);
        check(e.caret == 19 && e.anchor == 19, "field: end goes to the text's end");
        key(e, text, FieldKey::Back, true);
        check(e.caret == 16, "field: Ctrl+left goes back to the start of the last word");
        key(e, text, FieldKey::Start);
        check(e.caret == 0 && e.anchor == 0, "field: home goes to the start");
        key(e, text, FieldKey::Back);
        check(e.caret == 0, "field: left at the start stays");
        key(e, text, FieldKey::End);
        key(e, text, FieldKey::Forward);
        check(e.caret == 19, "field: right at the end stays");
    }
    // Word steps: the cursor's word motion over punctuation and spaces.
    {
        const std::wstring text = L"one, two.  three";
        check(wordBack(text, text.size()) == 11, "field: word back from the end lands on \"three\"");
        check(wordBack(text, 11) == 5, "field: word back over \".  \" lands on \"two\"");
        check(wordBack(text, 3) == 0, "field: word back from the comma lands on \"one\"");
        check(wordForward(text, 0) == 5, "field: word forward from the start lands on \"two\", past the comma and space");
        check(wordForward(text, 4) == 5, "field: word forward over a space lands on the next word");
        check(wordForward(text, 9) == 11, "field: word forward over the spaces lands on \"three\"");
        check(wordForward(text, 16) == 16, "field: word forward at the end stays");
    }
    // Undo / redo: a run of typing is one step; another key closes it; a new edit clears redo.
    {
        FieldEdit e;
        std::wstring text;
        type(e, text, L"a");
        type(e, text, L"b");
        type(e, text, L"c");
        check(text == L"abc" && e.undo.size() == 1, "field: a run of typing is one undo step");
        key(e, text, FieldKey::Backspace);
        check(text == L"ab" && e.undo.size() == 2, "field: backspace closes the step and opens another");
        key(e, text, FieldKey::Undo);
        check(text == L"abc", "field: undo restores the deleted character");
        key(e, text, FieldKey::Undo);
        check(text.empty(), "field: undo again takes back the whole run of typing");
        key(e, text, FieldKey::Undo);
        check(text.empty(), "field: undo with no step changes nothing");
        key(e, text, FieldKey::Redo);
        check(text == L"abc", "field: redo brings the run back");
        key(e, text, FieldKey::Redo);
        check(text == L"ab", "field: redo again brings back the deletion");
        key(e, text, FieldKey::Undo);
        type(e, text, L"z");
        check(text == L"abcz" && e.redo.empty(), "field: a new edit clears the redo steps");
        // The history keeps at most kFieldHistory steps.
        FieldEdit h;
        std::wstring t;
        for (int i = 0; i < 150; ++i)
            key(h, t, FieldKey::Paste, false, false, nullptr, L"x");
        check(h.undo.size() == pdfbin::text::kFieldHistory && t == std::wstring(150, L'x'), "field: the history keeps 100 steps at most");
    }
    // The owner rewrites the text: the selection stays inside it.
    {
        FieldEdit e;
        std::wstring text = L"a long query";
        e.selectAll(text);
        text = L"ab";
        e.clampTo(text);
        check(e.range() == std::pair<size_t, size_t>(0, 2), "field: clamp keeps the selection inside the rewritten text");
        type(e, text, L"c");
        check(text == L"c", "field: typing after a rewrite replaces what is selected");
        text.clear();
        e.clampTo(text);
        key(e, text, FieldKey::Backspace);
        key(e, text, FieldKey::Delete);
        check(text.empty(), "field: deletions on an empty field are harmless");
    }

    std::printf("field_edit_tests: %d failed\n", g_failed);
    return g_failed;
}
