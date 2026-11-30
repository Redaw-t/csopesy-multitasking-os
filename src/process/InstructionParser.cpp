#include "process/InstructionParser.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace {

std::string trim(const std::string& s) {
    const auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) {
        return "";
    }
    return s.substr(start, s.find_last_not_of(" \t\r\n") - start + 1);
}

std::string toUpper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

// Splits on ';' outside double-quoted text.
std::vector<std::string> splitStatements(const std::string& text) {
    std::vector<std::string> pieces;
    std::string current;
    bool quoted = false;
    for (const char c : text) {
        if (c == '"') {
            quoted = !quoted;
        }
        if (c == ';' && !quoted) {
            pieces.push_back(current);
            current.clear();
            continue;
        }
        current += c;
    }
    pieces.push_back(current);
    return pieces;
}

bool isName(const std::string& s) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

// Parses digits in the given base. Values above 2^32 are rejected.
std::optional<uint64_t> parseNumber(const std::string& s, int base) {
    if (s.empty() || s.size() > 10) {
        return std::nullopt;
    }
    uint64_t value = 0;
    for (const char c : s) {
        int digit = -1;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (base == 16 && std::isxdigit(static_cast<unsigned char>(c))) {
            digit = std::toupper(static_cast<unsigned char>(c)) - 'A' + 10;
        }
        if (digit < 0 || digit >= base) {
            return std::nullopt;
        }
        value = value * static_cast<uint64_t>(base) + static_cast<uint64_t>(digit);
    }
    return value;
}

std::optional<uint16_t> parseValue(const std::string& s) {
    const auto value = parseNumber(s, 10);
    if (!value) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(std::min<uint64_t>(*value, UINT16_MAX));
}

std::optional<uint64_t> parseAddress(const std::string& s) {
    if (s.size() < 3 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) {
        return std::nullopt;
    }
    return parseNumber(s.substr(2), 16);
}

std::optional<Operand> parseOperand(const std::string& s) {
    if (const auto value = parseValue(s)) {
        return Operand::value(*value);
    }
    if (isName(s)) {
        return Operand::variable(s);
    }
    return std::nullopt;
}

// Arguments written as "a b c", "a, b, c" or "(a, b, c)".
std::vector<std::string> splitArguments(std::string rest) {
    rest = trim(rest);
    if (rest.size() >= 2 && rest.front() == '(' && rest.back() == ')') {
        rest = rest.substr(1, rest.size() - 2);
    }
    std::replace(rest.begin(), rest.end(), ',', ' ');
    std::vector<std::string> args;
    std::string word;
    for (const char c : rest + " ") {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!word.empty()) {
                args.push_back(word);
                word.clear();
            }
        } else {
            word += c;
        }
    }
    return args;
}

// PRINT("text"), PRINT("text" + var) or PRINT(var).
std::optional<Instruction> parsePrint(std::string rest) {
    rest = trim(rest);
    if (rest.size() < 2 || rest.front() != '(' || rest.back() != ')') {
        return std::nullopt;
    }
    const std::string inside = trim(rest.substr(1, rest.size() - 2));
    if (inside.empty()) {
        return std::nullopt;
    }
    if (inside.front() != '"') {
        return isName(inside) ? std::optional<Instruction>(Instruction::print("", inside)) : std::nullopt;
    }
    const auto close = inside.find('"', 1);
    if (close == std::string::npos) {
        return std::nullopt;
    }
    const std::string text = inside.substr(1, close - 1);
    const std::string after = trim(inside.substr(close + 1));
    if (after.empty()) {
        return Instruction::print(text);
    }
    const std::string variable = trim(after.substr(1));
    if (after.front() != '+' || !isName(variable)) {
        return std::nullopt;
    }
    return Instruction::print(text, variable);
}

}  // namespace

std::optional<Instruction> InstructionParser::parseOne(const std::string& text) {
    const std::string line = trim(text);
    const auto opEnd = std::min(line.find_first_of(" \t("), line.size());
    const std::string op = toUpper(line.substr(0, opEnd));
    const std::string rest = line.substr(opEnd);

    if (op == "PRINT") {
        return parsePrint(rest);
    }
    const std::vector<std::string> args = splitArguments(rest);
    if (op == "DECLARE" && args.size() == 2 && isName(args[0])) {
        if (const auto value = parseValue(args[1])) {
            return Instruction::declare(args[0], *value);
        }
    }
    if ((op == "ADD" || op == "SUBTRACT") && args.size() == 3 && isName(args[0])) {
        const auto a = parseOperand(args[1]);
        const auto b = parseOperand(args[2]);
        if (a && b) {
            return op == "ADD" ? Instruction::add(args[0], *a, *b) : Instruction::subtract(args[0], *a, *b);
        }
    }
    if (op == "SLEEP" && args.size() == 1) {
        if (const auto ticks = parseNumber(args[0], 10)) {
            return Instruction::sleep(static_cast<uint8_t>(std::min<uint64_t>(*ticks, UINT8_MAX)));
        }
    }
    if (op == "READ" && args.size() == 2 && isName(args[0])) {
        if (const auto address = parseAddress(args[1])) {
            return Instruction::read(args[0], *address);
        }
    }
    if (op == "WRITE" && args.size() == 2) {
        const auto address = parseAddress(args[0]);
        const auto value = parseOperand(args[1]);
        if (address && value) {
            return Instruction::write(*address, *value);
        }
    }
    return std::nullopt;
}

std::optional<std::vector<Instruction>> InstructionParser::parse(const std::string& text) {
    std::vector<Instruction> program;
    for (const std::string& piece : splitStatements(text)) {
        if (trim(piece).empty()) {
            continue;  // e.g. a trailing ';'
        }
        auto ins = parseOne(piece);
        if (!ins || program.size() >= kMaxInstructions) {
            return std::nullopt;
        }
        program.push_back(std::move(*ins));
    }
    if (program.size() < kMinInstructions) {
        return std::nullopt;
    }
    return program;
}
