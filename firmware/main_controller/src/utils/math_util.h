#pragma once

namespace dargy {

template <typename T>
inline T clampVal(T val, T lo, T hi) {
    return (val < lo) ? lo : ((val > hi) ? hi : val);
}

}  // namespace dargy
