#pragma once

#include <string_view>

namespace wpin::app {

enum class Lang { Zh, En };

inline const char* tr(Lang l, const char* zh, const char* en) {
    return l == Lang::En ? en : zh;
}

}  // namespace wpin::app
