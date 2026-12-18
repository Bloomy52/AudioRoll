#include "basic_pitch.hpp"

namespace audioroll::basic_pitch {

bool available() { return false; }

namespace detail {

bool runWindow(const float*, RawWindow&) { return false; }

} // namespace detail

} // namespace audioroll::basic_pitch
