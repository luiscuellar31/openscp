// Character tests for protocol text. The ones in <cctype> follow the locale:
// in the UTF-8 locale that Qt sets on macOS, they take some bytes of an
// accented character for letters or spaces.
#pragma once

namespace openscp::ascii {

inline constexpr bool isSpace(char character) {
    return character == ' ' || (character >= '\t' && character <= '\r');
}

inline constexpr bool isAlphanumeric(char character) {
    return (character >= '0' && character <= '9') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z');
}

inline constexpr char toLower(char character) {
    return character >= 'A' && character <= 'Z'
               ? static_cast<char>(character - 'A' + 'a')
               : character;
}

} // namespace openscp::ascii
