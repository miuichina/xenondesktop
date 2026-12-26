#pragma once

namespace HistoryView {

class Element;

[[nodiscard]] bool IsHiddenByBlock(not_null<const Element*> view);

} // namespace HistoryView
