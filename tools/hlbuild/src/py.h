// Python's own spellings, where an output keeps the bytes the Python build printed or hashed (so stamps, state files
// and the goldens stay the same): repr() of a string, json.dumps() of a string, str.splitlines(), int(s, 0), "%g".
#pragma once
#include <optional>
#include <string>
#include <vector>

namespace hl::py {

std::string repr_str(const std::string& utf8);                       // repr(s) of a str
std::string repr_bytes(const std::string& b);                        // repr(b) of bytes
std::string json_str(const std::string& utf8);                       // json.dumps(s), ensure_ascii
std::vector<std::string> splitlines(const std::string& utf8);        // str.splitlines()
std::optional<__int128> int0(const std::string& s);                  // int(s, 0)
std::string fmt_g(double v, int p);                                  // "%.<p>g" % v

// UTF-8 text as code points; invalid bytes become U+FFFD (what Rust's lossy reading gives)
std::vector<char32_t> decode_utf8(const std::string& s);
void push_utf8(std::string& out, char32_t c);

} // namespace hl::py
