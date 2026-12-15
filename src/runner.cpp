#include "runner.h"

namespace gitz {

std::string quoteWindowsArg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos) return arg;
    // Rules from "Everyone quotes command line arguments the wrong way":
    // backslashes are literal unless they precede a quote.
    std::string out = "\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == '\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, '\\');
            break;
        }
        if (*it == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(backslashes, '\\');
            out.push_back(*it);
        }
    }
    out.push_back('"');
    return out;
}

std::string oneLine(const std::string& output, std::size_t maxLength) {
    std::string result;
    std::size_t pos = 0;
    while (pos <= output.size()) {
        auto end = output.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = output.size();
        std::string line = output.substr(pos, end - pos);
        pos = end + 1;
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        line = line.substr(first, line.find_last_not_of(" \t") - first + 1);
        if (!result.empty()) result += " | ";
        result += line;
    }
    if (result.size() > maxLength) {
        // Do not cut a UTF-8 character in half.
        std::size_t cut = maxLength;
        while (cut > 0 && (static_cast<unsigned char>(result[cut]) & 0xC0) == 0x80) --cut;
        result = result.substr(0, cut);
        while (!result.empty() && result.back() == ' ') result.pop_back();
        result += "...";
    }
    return result;
}

}  // namespace gitz
