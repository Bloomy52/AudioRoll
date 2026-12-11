#pragma once

#include <cstddef>
#include <stdexcept>

namespace audioroll {

class Error : public std::runtime_error {
public:
    Error(const char* code, std::size_t offset, const char* message)
        : std::runtime_error(message), code(code), offset(offset) {}
    const char* code;
    std::size_t offset;
};

}
