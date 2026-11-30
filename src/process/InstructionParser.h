#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "process/Instruction.h"

// Parses the user-defined program of "screen -c": instructions separated by ';'
// (a ';' inside a quoted PRINT text does not split). Accepted forms, case-insensitive
// opcodes, with arguments separated by spaces or written as OP(a, b):
//   DECLARE var value          ADD var a b          SUBTRACT var a b
//   SLEEP ticks                READ var 0xADDR      WRITE 0xADDR value
//   PRINT("text")   PRINT("text" + var)   PRINT(var)
// a and b (and WRITE's value) are variables or decimal literals; values are clamped to
// [0, 65535] and SLEEP to [0, 255]. Memory addresses are hexadecimal with a 0x prefix.
class InstructionParser {
public:
    static constexpr std::size_t kMinInstructions = 1;
    static constexpr std::size_t kMaxInstructions = 50;

    // nullopt if any instruction is malformed or the count is outside [1, 50].
    static std::optional<std::vector<Instruction>> parse(const std::string& text);

    // One instruction, without the surrounding ';'. nullopt if malformed.
    static std::optional<Instruction> parseOne(const std::string& text);
};
