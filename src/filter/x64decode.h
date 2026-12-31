/*
 * x64decode.h - A simple incremental x64 instruction-length parser.
 *
 * Shared between the context model and the exe filter. Feed it one byte at a time and it keeps
 * track of where in an instruction the next byte will fall, plus the opcode and ModRM seen so
 * far. The context model uses that to key predictions on instruction structure; the exe filter
 * uses it to find the rel32/RIP-relative operands worth rewriting.
 *
 * We only bother decoding the length-relevant bits: legacy prefixes, REX, VEX (C4/C5), the
 * 1-byte, 0F, 0F38, 0F3A opcode maps, the ModRM/SIB/displacement rules of 64-bit mode, and
 * immediate sizes. Anything unknown or invalid just gets treated as a one-byte instruction and
 * we resync from there - which, handily, is also what happens to land on data embedded in code.
 *
 * The per-opcode flags get built at compile time from map1Flags()/map2Flags() into one lookup
 * table (x64Detail::kFlags), so the decoder itself stays branch-light and table-driven.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>

// where in an instruction the next byte falls
enum class X64Phase : uint8_t {
    Opcode = 0,  // starts an instruction or continues its opcode (prefixes count here)
    Vex,         // VEX payload byte
    ModRM,       // ModRM byte
    Sib,         // SIB byte
    Disp,        // displacement byte
    Imm,         // immediate or relative-target byte
};

constexpr int kX64Phases = 6;  // number of X64Phase values; sizes phase-indexed context tables

namespace x64Detail {
    // length-relevant flags of an opcode
    enum : uint8_t {
        kModRM   = 0x01,    // has a ModRM byte
        kImm8    = 0x02,    // 8-bit immediate
        kImm16   = 0x04,    // 16-bit immediate
        kImmZ    = 0x08,    // 16 or 32 by operand size
        kImmV    = 0x10,    // 16, 32 or 64 (B8+r with REX.W)
        kRel8    = 0x20,    // 8-bit relative target
        kRel32   = 0x40,    // 32-bit relative target
        kInvalid = 0x80,    // not valid in 64-bit mode: treat as a one-byte instruction
    };

    // Returns the flags of opcode op in the one-byte opcode map.
    constexpr uint8_t map1Flags(int op) {
        // row-wise ALU pattern for 00-3F: r/m,r (M) x4, AL,imm8, eAX,immz, then two prefixes/invalid
        if (op < 0x40) {
            switch (op & 7) {
                case 0:
                case 1:
                case 2:
                case 3:
                    return kModRM;

                case 4:
                    return kImm8;

                case 5:
                    return kImmZ;

                default:
                    // The 0F escape and segment prefixes are caught earlier.
                    // The rest (push/pop segment, daa/das/aaa/aas) are invalid in 64-bit mode.
                    if (op == 0x0F || op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E) {
                        return 0;
                    }

                    return kInvalid;
            }
        }

        switch (op) {
            case 0x63:
                return kModRM;

            case 0x68:
                return kImmZ;

            case 0x69:
                return kModRM | kImmZ;

            case 0x6A:
                return kImm8;

            case 0x6B:
                return kModRM | kImm8;

            case 0x80:
            case 0x83:
                return kModRM | kImm8;

            case 0x81:
                return kModRM | kImmZ;

            case 0x84:
            case 0x85:
            case 0x86:
            case 0x87:
            case 0x88:
            case 0x89:
            case 0x8A:
            case 0x8B:
            case 0x8C:
            case 0x8D:
            case 0x8E:
            case 0x8F:
                return kModRM;

            case 0xA8:
                return kImm8;

            case 0xA9:
                return kImmZ;

            case 0xC0:
            case 0xC1:
                return kModRM | kImm8;

            case 0xC2:
            case 0xCA:
                return kImm16;

            case 0xC6:
                return kModRM | kImm8;

            case 0xC7:
                return kModRM | kImmZ;

            case 0xC8:
                return kImm16 | kImm8;  // enter imm16, imm8

            case 0xCD:
                return kImm8;

            case 0xD0:
            case 0xD1:
            case 0xD2:
            case 0xD3:
                return kModRM;

            case 0xE4:
            case 0xE5:
            case 0xE6:
            case 0xE7:
                return kImm8;

            case 0xE8:
            case 0xE9:
                return kRel32;

            case 0xEB:
                return kRel8;

            case 0xF6:
            case 0xF7:
                return kModRM;  // group 3: TEST has an immediate, handled in modrmByte

            case 0xFE:
            case 0xFF:
                return kModRM;

            // pusha/popa, salc, bound, group 1 alias, far call/jmp, aam/aad (C4/C5 are VEX, caught in opcodeByte)
            case 0x60:
            case 0x61:
            case 0xD6:
            case 0x62:
            case 0x82:
            case 0x9A:
            case 0xEA:
            case 0xD4:
            case 0xD5:
                return kInvalid;

            default:
                break;
        }

        if (op >= 0x70 && op <= 0x7F) {
            return kRel8;
        }

        if (op >= 0xB0 && op <= 0xB7) {
            return kImm8;
        }

        if (op >= 0xB8 && op <= 0xBF) {
            return kImmV;
        }

        if (op >= 0xD8 && op <= 0xDF) {
            return kModRM;  // x87
        }

        if (op >= 0xE0 && op <= 0xE3) {
            return kRel8;
        }

        if (op >= 0xA0 && op <= 0xA3) {
            return kImmV;  // moffs: 8 bytes
        }

        return 0;
    }

    // Returns the flags of opcode op in the 0F two-byte opcode map.
    constexpr uint8_t map2Flags(int op) {
        // Most have ModRM; the exceptions are listed.
        switch (op) {
            case 0x05:
            case 0x06:
            case 0x07:
            case 0x08:
            case 0x09:
            case 0x0B:
            case 0x0E:
            case 0x30:
            case 0x31:
            case 0x32:
            case 0x33:
            case 0x34:
            case 0x35:
            case 0x37:
            case 0x77:
            case 0xA0:
            case 0xA1:
            case 0xA2:
            case 0xA8:
            case 0xA9:
            case 0xAA:
                return 0;

            case 0x70:
            case 0x71:
            case 0x72:
            case 0x73:
            case 0xA4:
            case 0xAC:
            case 0xBA:
            case 0xC2:
            case 0xC4:
            case 0xC5:
            case 0xC6:
                return kModRM | kImm8;

            default:
                break;
        }

        if (op >= 0x80 && op <= 0x8F) {
            return kRel32;
        }

        if (op >= 0xC8 && op <= 0xCF) {
            return 0;  // bswap
        }

        if (op == 0x38 || op == 0x3A) {
            return 0;  // escapes, handled in opcodeByte
        }

        return kModRM;
    }

    // What a byte in the opcode phase is, besides an opcode (high byte of a table entry).
    enum : uint16_t {
        kKindPrefix = 1 << 8,   // legacy prefix that doesn't change any length (lock/rep, segment, 67 address size)
        kKindOpSize = 2 << 8,   // 66 operand-size override: shrinks a 32-bit immediate (immz) to 16 bits
        kKindRex    = 3 << 8,   // REX prefix (40-4F): its W bit widens operand size, so it is remembered
        kKindVex2   = 4 << 8,   // C5: one payload byte, then map 0F
        kKindVex3   = 5 << 8,   // C4: two payload bytes, the first selects the map
        kKindEscape = 8 << 8,   // map escape; the target map is in the kind's low bits
    };

    // Gets the table entry for byte b in map (0 one-byte, 2=0F, 3=0F38, 4=0F3A; 1 unused).
    // Returns opcode flags in low byte, byte kind (prefix/REX/VEX/escape, if any) in high byte.
    constexpr uint16_t entryFor(int map, int b) {
        if (map == 0) {
            if (b == 0x66) {
                return kKindOpSize;
            }

            if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x26 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x64 || b == 0x65) {
                return kKindPrefix;
            }

            if ((b & 0xF0) == 0x40) {
                return kKindRex;
            }

            if (b == 0xC5) {
                return kKindVex2;
            }

            if (b == 0xC4) {
                return kKindVex3;
            }

            if (b == 0x0F) {
                return kKindEscape | (2 << 8);
            }

            return map1Flags(b);
        }

        if (map == 2) {
            if (b == 0x38) {
                return kKindEscape | (3 << 8);
            }

            if (b == 0x3A) {
                return kKindEscape | (4 << 8);
            }

            return map2Flags(b);
        }

        if (map == 3) {
            return kModRM;
        }

        return kModRM | kImm8;  // map 4 (0F3A)
    }

    // opcode flags and byte kinds for every (map, byte) pair, filled in at compile time
    struct FlagTables {
        uint16_t t[5][256];

        constexpr FlagTables() : t() {
            for (int map = 0; map < 5; map++) {
                for (int b = 0; b < 256; b++) {
                    t[map][b] = entryFor(map, b);
                }
            }
        }
    };

    // compile-time constant table of opcode flags and byte kinds, indexed by map and byte
    inline constexpr FlagTables kFlags;
}

class X64Decoder {
 public:
    // Resets to a fresh Opcode-phase state (all zero, nothing seen), as if newly constructed.
    void reset() {
        *this = X64Decoder{};
    }

    // Feeds the next byte through the parser, advancing the phase and any in-progress field.
    // Call phase()/fieldPos() first to know where b falls.
    void push(uint8_t b) {
        switch (m_phase) {
            case X64Phase::Opcode:
                opcodeByte(b);
                break;

            case X64Phase::Vex:
                if (--m_remaining == 0) {
                    // The opcode byte follows, in the VEX-selected map.
                    m_phase = X64Phase::Opcode;
                }
                break;

            case X64Phase::ModRM:
                modrmByte(b);
                break;

            case X64Phase::Sib:
                // mod == 00 with base == 101 has a disp32 and no base register.
                if ((b & 7) == 5 && (m_modrm >> 6) == 0) {
                    m_dispBytes = 4;
                }

                afterAddressing();
                break;

            case X64Phase::Disp:
                if (--m_remaining == 0) {
                    startImm();
                } else {
                    m_fieldPos++;
                }
                break;

            case X64Phase::Imm:
                if (--m_remaining == 0) {
                    finish();
                } else {
                    m_fieldPos++;
                }
                break;
        }
    }

    // Returns where the next pushed byte falls.
    X64Phase phase() const {
        return m_phase;
    }

    // Gets the index within the current field (nonzero only inside a multi-byte Vex/Disp/Imm field).
    uint32_t fieldPos() const {
        return m_fieldPos;
    }

    // Gets the opcode of the instruction in progress: map << 8 | opcode byte; 0 before the opcode.
    uint32_t opcode() const {
        return m_opcode;
    }

    // Gets the ModRM byte of the instruction in progress; valid from the SIB phase on, else 0.
    uint32_t modrm() const {
        return m_modrm;
    }

    // Gets the opcode (same encoding as opcode()) of the last completed instruction.
    uint32_t prevOpcode() const {
        return m_prevOpcode;
    }

    // Gets the opcode of the instruction before that.
    uint32_t prevPrevOpcode() const {
        return m_prevPrevOpcode;
    }

    // Gets whether the current displacement is RIP-relative.
    bool ripRelative() const {
        return m_ripRelative;
    }

    // Gets whether the current instruction carries a REX.W prefix (64-bit operand size).
    bool rexW() const {
        return (m_rex & 8) != 0;
    }

    // Gets the number of bytes left in the current field, counting the byte about to be pushed.
    uint32_t remaining() const {
        return m_remaining;
    }

    // Gets the size of the current instruction's displacement field, or 0 if it has none.
    uint32_t dispBytes() const {
        return m_dispBytes;
    }

    // Gets whether the current immediate is a lone rel32 (a call/jmp/jcc target).
    bool isRel32() const {
        return m_flags == x64Detail::kRel32;
    }

 private:
    // Handles a byte in the Opcode phase. REX, VEX or map escape re-enter the phase.
    // Invalid opcodes are treated as one-byte instructions. Real opcodes move on to ModRM or immediate.
    void opcodeByte(uint8_t b) {
        using namespace x64Detail;

        if (m_map == 0xFF) {
            // First VEX3 payload byte selects the map; the second is consumed in the Vex phase.
            m_map = (b & 0x1F) == 2 ? 3 : (b & 0x1F) == 3 ? 4 : 2;
            m_phase = X64Phase::Vex;
            m_remaining = 1;

            return;
        }

        // Legacy prefixes and REX stay in the opcode phase.
        const uint32_t entry = kFlags.t[m_map][b];
        const uint32_t kind = entry & 0xFF00;

        if (kind) {
            if (kind == kKindOpSize) {
                m_opSize16 = true;
            } else if (kind == kKindRex) {
                m_rex = b;
            } else if (kind == kKindVex2) {
                m_map = 2;
                m_phase = X64Phase::Vex;
                m_remaining = 1;
            } else if (kind == kKindVex3) {
                m_map = 0xFF;
                m_phase = X64Phase::Vex;
                m_remaining = 2;
            } else if (kind & kKindEscape) {
                m_map = (kind >> 8) & 7;
            }

            return;
        }

        m_opcode = (m_map << 8) | b;
        m_flags = static_cast<uint8_t>(entry);

        if (m_flags & kInvalid) {
            finish();
            return;
        }

        if (m_flags & kModRM) {
            m_phase = X64Phase::ModRM;
            m_fieldPos = 0;
            return;
        }

        startImm();
    }

    // ModRM handler: derives displacement size, RIP-relativity and whether a SIB byte follows
    __forceinline void modrmByte(uint8_t b) {
        m_modrm = b;

        const uint32_t mod = b >> 6;
        const uint32_t rm = b & 7;

        // Group 3 (F6h/F7h): only TEST (reg 0, 1) carries an immediate.
        if ((m_opcode == 0xF6 || m_opcode == 0xF7) && ((b >> 3) & 7) < 2) {
            m_flags |= m_opcode == 0xF6 ? x64Detail::kImm8 : x64Detail::kImmZ;
        }

        m_dispBytes = 0;
        m_ripRelative = false;

        if (mod == 3) {
            afterAddressing();
            return;
        }

        if (mod == 1) {
            m_dispBytes = 1;
        } else if (mod == 2) {
            m_dispBytes = 4;
        } else if (rm == 5) {
            m_dispBytes = 4;
            m_ripRelative = true;
        }

        if (rm == 4) {
            m_phase = X64Phase::Sib;
            return;
        }

        afterAddressing();
    }

    // Enters the displacement phase if the addressing mode has one, else the immediate.
    void afterAddressing() {
        if (m_dispBytes > 0) {
            m_phase = X64Phase::Disp;
            m_remaining = m_dispBytes;
            m_fieldPos = 0;

            return;
        }

        startImm();
    }

    // Enters the immediate phase sized from the opcode flags.
    // Ends the instruction if it has none.
    void startImm() {
        uint32_t bytes = 0;

        if (m_flags & x64Detail::kImm8) {
            bytes += 1;
        }

        if (m_flags & x64Detail::kImm16) {
            bytes += 2;
        }

        if (m_flags & x64Detail::kImmZ) {
            bytes += m_opSize16 ? 2 : 4;
        }

        if (m_flags & x64Detail::kImmV) {
            if (m_opcode >= 0xA0 && m_opcode <= 0xA3) {
                bytes += 8;  // moffs
            } else {
                bytes += rexW() ? 8 : (m_opSize16 ? 2 : 4);
            }
        }

        if (m_flags & x64Detail::kRel8) {
            bytes += 1;
        }

        if (m_flags & x64Detail::kRel32) {
            bytes += 4;
        }

        if (bytes == 0) {
            finish();
            return;
        }

        m_phase = X64Phase::Imm;
        m_remaining = bytes;
        m_fieldPos = 0;
    }

    // Completes the current instruction by shifting it into the opcode history.
    // The instruction state is then cleared to prepare for the next instruction.
    __declspec(noinline) void finish() {
        m_prevPrevOpcode = m_prevOpcode;
        m_prevOpcode = m_opcode;
        m_phase = X64Phase::Opcode;
        m_map = 0;
        m_opcode = 0;
        m_modrm = 0;
        m_flags = 0;
        m_rex = 0;
        m_opSize16 = false;
        m_ripRelative = false;
        m_fieldPos = 0;
        m_remaining = 0;
        m_dispBytes = 0;
    }

    X64Phase m_phase;           // where the next pushed byte falls
    uint32_t m_map;             // 0 one-byte, 2 = 0Fh, 3 = 0F38h, 4 = 0F3Ah, 0xFFh = VEX3 map pending
    uint32_t m_opcode;          // map << 8 | opcode byte of the instruction in progress; 0 before the opcode
    uint32_t m_modrm;           // the ModRM byte, valid from the SIB phase on; 0 before that
    uint32_t m_prevOpcode;      // opcode of the last completed instruction
    uint32_t m_prevPrevOpcode;  // opcode of the instruction before that
    uint8_t  m_flags;           // length-relevant flags of the current opcode (x64Detail enum)
    uint8_t  m_rex;             // the REX prefix byte, 0 if none was seen
    bool     m_opSize16;        // the 66 operand-size-override prefix was seen
    bool     m_ripRelative;     // the current displacement is RIP-relative
    uint32_t m_fieldPos;        // index within the current multi-byte field (Vex/Disp/Imm)
    uint32_t m_remaining;       // bytes left in the current field
    uint32_t m_dispBytes;       // size of the displacement field, 0 if none
};
