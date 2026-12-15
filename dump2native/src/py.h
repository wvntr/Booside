// Python's own spellings, where an output keeps the bytes the Python build printed or hashed (so stamps, state files
// and the goldens stay the same): repr() of a string, json.dumps() of a string, str.splitlines(), int(s, 0), "%g".
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hl::py {

std::string repr_str(const std::string& utf8);                       // repr(s) of a str
std::string repr_bytes(const std::string& b);                        // repr(b) of bytes
std::string json_str(const std::string& utf8);                       // json.dumps(s), ensure_ascii
std::vector<std::string> splitlines(const std::string& utf8);        // str.splitlines()
std::optional<__int128> int0(const std::string& s);
std::string fmt_g(double v, int p);

std::vector<char32_t> decode_utf8(const std::string& s);
void push_utf8(std::string& out, char32_t c);
std::string lossy_utf8(const std::vector<uint8_t>& bytes);

bool is_space(char32_t c);
std::string trim(const std::string& s);
std::string trim_start(const std::string& s);
std::vector<std::string> split_whitespace(const std::string& s);
std::string to_lower(const std::string& s);
std::string to_upper(const std::string& s);

}
