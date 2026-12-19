#include "stem_separator.hpp"

// Builds without AUDIOROLL_STEM_SEPARATION have no separator model.

namespace audioroll::stems::detail {

bool modelAvailable() { return false; }

bool runCore(const float*, const float*, float*, float*) { return false; }

} // namespace audioroll::stems::detail
