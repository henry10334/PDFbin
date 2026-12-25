// PDFbin - the editing model of a single-line text field: a port of the text part's edit handling
// of pdfcraft (craft-libs `c07d46d7` `crates/ui-contract/src/primitives/text_adapter.rs` `apply`
// and `select_or_copy`, `crates/behavior/src/intent.rs` `EditCommand` / `Granularity`,
// `crates/behavior/src/edit_history.rs` `EditHistory`, `crates/ui-contract/src/runtime/commands/
// library.rs` `EditCommands`). The widget (`ui::Ui::textField`) owns the pointer and the drawing;
// this is what every input does to the text and the selection. Tests: tests/field_edit_tests.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pdfbin::text {

/// An editing key of a focused text field. The edit commands (`EditCommands`: Ctrl is the command
/// key on Windows), the deletions and the caret moves; a move or a deletion goes by a word with
/// Ctrl (`apply`'s `word`), and a move with Shift held extends the selection (`extend`).
enum class FieldKey : uint8_t {
    None,
    SelectAll, Copy, Cut, Paste, Undo, Redo,
    Delete, Backspace,                        // delete toward the reading end / start
    Back, Forward, Start, End,                // the caret moves (Left / Right / Home / End)
};

/// The most steps the history keeps (`EditHistory`: at most 100).
constexpr size_t kFieldHistory = 100;

/// The selection and the history of a field's text. Indices are character indices into the text.
struct FieldEdit {
    size_t anchor = 0;                 // the selection's fixed end
    size_t caret = 0;                  // the caret: the selection runs between it and `anchor`
    std::vector<std::wstring> undo, redo;
    bool typing = false;               // a run of typing is open: its characters join the one step

    /// The text was rewritten by its owner: the selection stays inside it.
    void clampTo(const std::wstring& text) noexcept;
    /// The selection as (first, last) in order; empty when both are equal.
    std::pair<size_t, size_t> range() const noexcept { return caret <= anchor ? std::pair{ caret, anchor } : std::pair{ anchor, caret }; }
    /// Selects everything in `text` (`SelectAll`: anchor 0, caret at the end).
    void selectAll(const std::wstring& text) noexcept;
    /// The caret moves to `at`: a click, a drag, or a move with `extend` keeping the anchor.
    void moveTo(size_t at, bool extend) noexcept;

    /// What one input does to `text`: `typed` replaces the selection (a run of typing is one undo
    /// step); `key` is the editing key pressed with it (`None` for typing alone). Copy and Cut put
    /// the selection's text in `copied` (nothing when there is none); Paste inserts `paste`. Any
    /// key but typing closes the open step, as the text part commits it.
    void apply(const std::wstring& typed, FieldKey key, bool word, bool extend, std::wstring& text,
               std::wstring* copied, const std::wstring& paste);
};

/// A word step: back to the start of the word before `at`, over the characters that are not word
/// characters first (the cursor's word motion).
size_t wordBack(const std::wstring& text, size_t at) noexcept;
/// A word step on to the end of the word after `at`.
size_t wordForward(const std::wstring& text, size_t at) noexcept;

} // namespace pdfbin::text
