#include "ui/catalog.h"
#include <cstring>

namespace pdfbin::ui {

namespace {

template <size_t N>
constexpr CatalogSection section(const char* title, const CatalogItem (&items)[N]) noexcept
{
    return CatalogSection{ title, items, N };
}

const CatalogItem kExport[] = { {"Word (DOCX)"}, {"Excel (XLSX)", true}, {"PowerPoint (PPTX)"}, {"Image (PNG)"},
                                {"Export all images"}, {"HTML"}, {"RTF"}, {"Text"}, {"PostScript / EPS", true} };
const CatalogItem kFillSign[] = { {"Add text"}, {"Checkmark"}, {"Cross"}, {"Dot"}, {"Line"}, {"Date"}, {"Signature"},
                                  {"Initials"}, {"Change signature / initials"} };
const CatalogItem kEditModify[] = { {"Edit text & images"}, {"Rotate"}, {"Insert"}, {"Delete"}, {"Extract"}, {"Organize"} };
const CatalogItem kEditAdd[] = { {"Text"}, {"Image"}, {"Header and footer"}, {"Watermark"}, {"Link"}, {"Bates numbering"},
                                 {"Background"}, {"Attach file"} };
const CatalogItem kCreate[] = { {"Single file"}, {"Multiple files"}, {"Separate PDFs"}, {"Images"}, {"Clipboard"}, {"Blank page"} };
const CatalogItem kCombine[] = { {"Combine files"} };
const CatalogItem kOrganize[] = { {"Page grid"}, {"Rotate"}, {"Delete"}, {"Extract"}, {"Insert"}, {"Replace"}, {"Split"} };
const CatalogItem kOrganizeMore[] = { {"Set page boxes"}, {"Crop"}, {"Duplicate"}, {"Reverse"}, {"Page labels"}, {"Page transitions", true} };
const CatalogItem kCommentMarkup[] = { {"Sticky note"}, {"Highlight"}, {"Underline"}, {"Strikethrough"}, {"Squiggly"}, {"Text box"} };
const CatalogItem kCommentDrawing[] = { {"Freehand"}, {"Rectangle"}, {"Oval"}, {"Line"}, {"Arrow"}, {"Cloud", true}, {"Stamp", true} };
const CatalogItem kCommentReview[] = { {"Comment list"}, {"Flatten"} };
const CatalogItem kScan[] = { {"Recognize in this file"}, {"Recognize in multiple files"}, {"Enhance scanned file"},
                              {"Enhance camera image"}, {"Correct recognized text"} };
const CatalogItem kProtect[] = { {"Password"}, {"Remove hidden info"}, {"Certificate", true}, {"Properties"}, {"Remove security"} };
const CatalogItem kRedact[] = { {"Mark text / images"}, {"Redact pages"}, {"Find & redact"}, {"Properties"}, {"Sanitize"} };
const CatalogItem kCompress[] = { {"Reduce file size"}, {"Advanced optimization"}, {"Audit space", true} };
const CatalogItem kFormFields[] = { {"Field list"}, {"Detect fields"}, {"Clear fields"}, {"Field properties"}, {"Tab order (row)"},
                                    {"Tab order (column)"}, {"Calculation order"}, {"Flatten"}, {"Import data"}, {"Export data"} };
const CatalogItem kFormAdd[] = { {"Text"}, {"Text table"}, {"Check box"}, {"Radio button"}, {"Drop-down"}, {"List box"},
                                 {"Button"}, {"Image"}, {"Date"}, {"Digital signature"} };
const CatalogItem kStamp[] = { {"Standard stamps"}, {"Custom stamp library"} };
const CatalogItem kCertificate[] = { {"Digitally sign"}, {"Timestamp", true}, {"Validate all signatures"},
                                     {"Certify visible"}, {"Certify invisible"} };
const CatalogItem kPrintProduction[] = { {"Printer marks", true}, {"Hairlines", true}, {"Colour conversion", true}, {"Standards", true} };
const CatalogItem kMeasure[] = { {"Distance"}, {"Perimeter"}, {"Area"}, {"Drawing scale"}, {"Info"}, {"Snapping"}, {"Export"},
                                 {"Geospatial", true} };
const CatalogItem kCompare[] = { {"Compare two files"} };
const CatalogItem kActions[] = { {"Action Wizard"}, {"Make accessible", true}, {"Prepare for distribution"},
                                 {"Optimize scanned documents"}, {"Archive", true} };
const CatalogItem kAccessibility[] = { {"Autotag"}, {"Tag fields"}, {"Reading options"}, {"Check"}, {"Find untagged"},
                                       {"Report"}, {"Alt text"}, {"Tags panel"}, {"Reading order", true} };
const CatalogItem kStandards[] = { {"PDF/A"}, {"PDF/X", true}, {"PDF/UA", true}, {"Preflight", true} };
const CatalogItem kSearchIndex[] = { {"Build index", true}, {"Remove index", true} };
const CatalogItem kJavascript[] = { {"Console"}, {"Document scripts"}, {"Actions"} };
const CatalogItem kAi[] = { {"Summarize"}, {"Ask about this document"}, {"Translate"} };

const CatalogSection kExportS[] = { section(nullptr, kExport) };
const CatalogSection kFillSignS[] = { section(nullptr, kFillSign) };
const CatalogSection kEditS[] = { section("Modify page", kEditModify), section("Add content", kEditAdd) };
const CatalogSection kCreateS[] = { section(nullptr, kCreate) };
const CatalogSection kCombineS[] = { section(nullptr, kCombine) };
const CatalogSection kOrganizeS[] = { section(nullptr, kOrganize), section("More", kOrganizeMore) };
const CatalogSection kCommentS[] = { section("Markup", kCommentMarkup), section("Drawing", kCommentDrawing),
                                     section("Review", kCommentReview) };
const CatalogSection kScanS[] = { section(nullptr, kScan) };
const CatalogSection kProtectS[] = { section(nullptr, kProtect) };
const CatalogSection kRedactS[] = { section(nullptr, kRedact) };
const CatalogSection kCompressS[] = { section(nullptr, kCompress) };
const CatalogSection kFormS[] = { section("Fields", kFormFields), section("Add form components", kFormAdd) };
const CatalogSection kStampS[] = { section(nullptr, kStamp) };
const CatalogSection kCertificateS[] = { section(nullptr, kCertificate) };
const CatalogSection kPrintProductionS[] = { section(nullptr, kPrintProduction) };
const CatalogSection kMeasureS[] = { section(nullptr, kMeasure) };
const CatalogSection kCompareS[] = { section(nullptr, kCompare) };
const CatalogSection kActionsS[] = { section(nullptr, kActions) };
const CatalogSection kAccessibilityS[] = { section(nullptr, kAccessibility) };
const CatalogSection kStandardsS[] = { section(nullptr, kStandards) };
const CatalogSection kSearchIndexS[] = { section(nullptr, kSearchIndex) };
const CatalogSection kJavascriptS[] = { section(nullptr, kJavascript) };
const CatalogSection kAiS[] = { section(nullptr, kAi) };

template <size_t N>
constexpr ToolGroup group(const char* id, const char* label, const char* icon, Hue hue, Availability availability,
                          const char* note, const CatalogSection (&sections)[N]) noexcept
{
    return ToolGroup{ id, label, icon, hue, availability, note, sections, N };
}

} // namespace

const ToolGroup kToolGroups[] = {
    group("export", "Export a PDF", "file-output", Hue::Blue, Availability::Ready, nullptr, kExportS),
    group("fill_sign", "Fill & Sign", "pen-line", Hue::Purple, Availability::Ready, nullptr, kFillSignS),
    group("edit", "Edit a PDF", "file-pen-line", Hue::Pink, Availability::Planned, "M7", kEditS),
    group("create", "Create a PDF", "file-plus-2", Hue::Red, Availability::Ready, nullptr, kCreateS),
    group("combine", "Combine files", "files", Hue::Blue, Availability::Ready, nullptr, kCombineS),
    group("organize", "Organize pages", "layout-grid", Hue::Green, Availability::Ready, nullptr, kOrganizeS),
    group("comment", "Add comments", "message-square-text", Hue::Orange, Availability::Ready, nullptr, kCommentS),
    group("scan", "Scan & OCR", "scan-text", Hue::Green, Availability::Ready, nullptr, kScanS),
    group("protect", "Protect a PDF", "shield-check", Hue::Blue, Availability::Planned, "M8", kProtectS),
    group("redact", "Redact a PDF", "square", Hue::Red, Availability::Ready, nullptr, kRedactS),
    group("compress", "Compress a PDF", "file-down", Hue::Red, Availability::Ready, nullptr, kCompressS),
    group("form", "Prepare a form", "text-cursor-input", Hue::Purple, Availability::Ready, nullptr, kFormS),
    group("stamp", "Add a stamp", "stamp", Hue::Purple, Availability::Ready, nullptr, kStampS),
    group("certificate", "Use a certificate", "badge-check", Hue::Teal, Availability::Ready, nullptr, kCertificateS),
    group("print_production", "Use print production", "printer", Hue::Purple, Availability::Planned, "M11", kPrintProductionS),
    group("measure", "Measure objects", "ruler", Hue::Pink, Availability::Ready, nullptr, kMeasureS),
    group("compare", "Compare files", "git-compare", Hue::Pink, Availability::Ready, nullptr, kCompareS),
    group("actions", "Use guided actions", "list-checks", Hue::Purple, Availability::Ready, nullptr, kActionsS),
    group("accessibility", "Prepare for accessibility", "accessibility", Hue::Purple, Availability::Ready, nullptr, kAccessibilityS),
    group("standards", "Apply PDF standards", "file-check", Hue::Red, Availability::Ready, nullptr, kStandardsS),
    group("search_index", "Add search index", "file-search", Hue::Green, Availability::Planned, "M12", kSearchIndexS),
    group("javascript", "Use JavaScript", "braces", Hue::Blue, Availability::Planned, "M6", kJavascriptS),
    group("ai", "AI assistant", "sparkles", Hue::Pink, Availability::Optional, "Optional", kAiS),
};
const size_t kToolGroupCount = sizeof(kToolGroups) / sizeof(kToolGroups[0]);

namespace {
const char* const kCatCreateEdit[] = { "create", "edit", "export", "combine", "organize", "scan", "compress" };
const char* const kCatReview[] = { "comment", "stamp", "compare", "measure" };
const char* const kCatForms[] = { "fill_sign", "form", "certificate" };
const char* const kCatProtect[] = { "protect", "redact", "accessibility", "standards", "print_production" };
const char* const kCatCustomize[] = { "actions", "javascript", "search_index", "ai" };
} // namespace

const ToolCategory kToolCategories[] = {
    { "Create & Edit", kCatCreateEdit, sizeof(kCatCreateEdit) / sizeof(kCatCreateEdit[0]) },
    { "Review & Compare", kCatReview, sizeof(kCatReview) / sizeof(kCatReview[0]) },
    { "Forms & Signatures", kCatForms, sizeof(kCatForms) / sizeof(kCatForms[0]) },
    { "Protect & Standardize", kCatProtect, sizeof(kCatProtect) / sizeof(kCatProtect[0]) },
    { "Customize & Automate", kCatCustomize, sizeof(kCatCustomize) / sizeof(kCatCustomize[0]) },
};
const size_t kToolCategoryCount = sizeof(kToolCategories) / sizeof(kToolCategories[0]);

const ToolGroup* toolGroup(const char* id) noexcept
{
    for (const ToolGroup& g : kToolGroups)
        if (std::strcmp(g.id, id) == 0)
            return &g;
    return nullptr;
}

} // namespace pdfbin::ui
