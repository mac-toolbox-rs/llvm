//===-- M68kDisassembler.cpp - Disassembler for M68k ------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file is part of the M68k Disassembler.
//
//===----------------------------------------------------------------------===//

#include "M68k.h"
#include "M68kRegisterInfo.h"
#include "M68kSubtarget.h"
#include "MCTargetDesc/M68kMCCodeEmitter.h"
#include "MCTargetDesc/M68kMCTargetDesc.h"
#include "TargetInfo/M68kTargetInfo.h"

#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDecoder.h"
#include "llvm/MC/MCDecoderOps.h"
#include "llvm/MC/MCDisassembler/MCDisassembler.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;
using namespace llvm::MCD;

#define DEBUG_TYPE "m68k-disassembler"

typedef MCDisassembler::DecodeStatus DecodeStatus;

static const unsigned RegisterDecode[] = {
    M68k::D0,    M68k::D1,  M68k::D2,  M68k::D3,  M68k::D4,  M68k::D5,
    M68k::D6,    M68k::D7,  M68k::A0,  M68k::A1,  M68k::A2,  M68k::A3,
    M68k::A4,    M68k::A5,  M68k::A6,  M68k::SP,  M68k::FP0, M68k::FP1,
    M68k::FP2,   M68k::FP3, M68k::FP4, M68k::FP5, M68k::FP6, M68k::FP7,
    M68k::FPIAR, M68k::FPS, M68k::FPC};

static DecodeStatus DecodeRegisterClass(MCInst &Inst, uint64_t RegNo,
                                        uint64_t Address, const void *Decoder) {
  if (RegNo >= 24)
    return DecodeStatus::Fail;
  Inst.addOperand(MCOperand::createReg(RegisterDecode[RegNo]));
  return DecodeStatus::Success;
}

// A data register. Many instructions encode one in a 4-bit field, the
// register number with the D/A bit above it (mode 000 or 001 of an effective
// address), and a set D/A bit names an address register, which they do not
// take: `not.w %a0`, `seq %a0` (the first word of dbeq), `cmp.b %a0, %d0`.
static DecodeStatus DecodeDataRegister(MCInst &Inst, uint64_t RegNo,
                                       uint64_t Address, const void *Decoder) {
  if (RegNo >= 8)
    return DecodeStatus::Fail;
  return DecodeRegisterClass(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeDR32RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeDataRegister(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeDR16RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeDataRegister(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeDR8RegisterClass(MCInst &Inst, uint64_t RegNo,
                                           uint64_t Address,
                                           const void *Decoder) {
  return DecodeDataRegister(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeAR32RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeRegisterClass(Inst, RegNo | 8ULL, Address, Decoder);
}

static DecodeStatus DecodeAR16RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeRegisterClass(Inst, RegNo | 8ULL, Address, Decoder);
}

static DecodeStatus DecodeXR32RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeRegisterClass(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeXR16RegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeRegisterClass(Inst, RegNo, Address, Decoder);
}

static DecodeStatus DecodeFPDRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const void *Decoder) {
  return DecodeRegisterClass(Inst, RegNo | 16ULL, Address, Decoder);
}
#define DecodeFPDR32RegisterClass DecodeFPDRRegisterClass
#define DecodeFPDR64RegisterClass DecodeFPDRRegisterClass
#define DecodeFPDR80RegisterClass DecodeFPDRRegisterClass

static DecodeStatus DecodeFPCSCRegisterClass(MCInst &Inst, uint64_t RegNo,
                                             uint64_t Address,
                                             const void *Decoder) {
  return DecodeRegisterClass(Inst, (RegNo >> 1) + 24, Address, Decoder);
}
#define DecodeFPICRegisterClass DecodeFPCSCRegisterClass

static DecodeStatus DecodeCCRCRegisterClass(MCInst &Inst,
                                            const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createReg(M68k::CCR));
  return DecodeStatus::Success;
}

static DecodeStatus DecodeSRCRegisterClass(MCInst &Inst,
                                           const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createReg(M68k::SR));
  return DecodeStatus::Success;
}

static DecodeStatus DecodeImm32(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const void *Decoder) {
  Inst.addOperand(MCOperand::createImm(M68k::swapWord<uint32_t>(Imm)));
  return DecodeStatus::Success;
}

// A byte immediate: the low half of its extension word. The high half is
// ignored, as by the CPU; GNU as fills it with the sign of the byte.
static DecodeStatus DecodeImm8Word(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                   const void *Decoder) {
  assert(isUInt<16>(Imm));
  Inst.addOperand(MCOperand::createImm(Imm & 0xff));
  return DecodeStatus::Success;
}

// A signed field: a displacement, or the data of moveq.
template <unsigned N>
static DecodeStatus DecodeSImm(MCInst &Inst, uint64_t Imm, uint64_t Address,
                               const void *Decoder) {
  assert(isUInt<N>(Imm));
  Inst.addOperand(MCOperand::createImm(SignExtend64<N>(Imm)));
  return DecodeStatus::Success;
}

// The count of a shift or rotate by an immediate: 1 to 7, and 0 for 8.
static DecodeStatus DecodeShiftImm(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                   const void *Decoder) {
  assert(isUInt<3>(Imm));
  Inst.addOperand(MCOperand::createImm(Imm == 0 ? 8 : Imm));
  return DecodeStatus::Success;
}

// The register mask of movem with a predecrement operand is in the opposite
// order, bit 0 for %a7 to bit 15 for %d0. The MCInst holds it in the usual
// order, bit 0 for %d0, as M68kMCCodeEmitter::encodeInverseMoveMask expects.
static DecodeStatus DecodeInverseMoveMask(MCInst &Inst, uint64_t Imm,
                                          uint64_t Address,
                                          const void *Decoder) {
  assert(isUInt<16>(Imm));
  Inst.addOperand(MCOperand::createImm(reverseBits<uint16_t>(Imm)));
  return DecodeStatus::Success;
}

static DecodeStatus DecodeScale(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const void *Decoder) {
  assert(isUInt<2>(Imm));
  Inst.addOperand(MCOperand::createImm(1LL << Imm));
  return DecodeStatus::Success;
}

// The top 5 bits of a brief extension word: D/A and the register number, then
// W/L, clear for a word index, which is the register's low word (WDn, WAn).
static DecodeStatus DecodeBriefIndex(MCInst &Inst, uint64_t Imm,
                                     uint64_t Address,
                                     const MCDisassembler *Decoder) {
  assert(isUInt<5>(Imm));
  MCRegister Reg = RegisterDecode[Imm >> 1];
  if (!(Imm & 1))
    Reg = Decoder->getContext().getRegisterInfo()->getSubReg(
        Reg, M68k::MxSubRegIndex16Lo);
  Inst.addOperand(MCOperand::createReg(Reg));
  return DecodeStatus::Success;
}

static DecodeStatus DecodeIndexRegister(MCInst &Inst, uint64_t IndexReg,
                                        uint64_t Address, const void *Decoder) {
  // 4 bits actual RegNo + 1 bit index suppress
  assert(isUInt<5>(IndexReg));
  if (IndexReg & 0b10000) {
    // Index suppress, fill in with NoReg
    Inst.addOperand(MCOperand::createReg(M68k::NoRegister));
    return DecodeStatus::Success;
  }

  return DecodeXR32RegisterClass(Inst, IndexReg & 0b1111, Address, Decoder);
}

#include "M68kGenDisassemblerTables.inc"

#undef DecodeFPDR32RegisterClass
#undef DecodeFPDR64RegisterClass
#undef DecodeFPDR80RegisterClass
#undef DecodeFPICRegisterClass

/// A disassembler class for M68k.
struct M68kDisassembler : public MCDisassembler {
  M68kDisassembler(const MCSubtargetInfo &STI, MCContext &Ctx)
      : MCDisassembler(STI, Ctx) {}
  virtual ~M68kDisassembler() {}

  DecodeStatus getInstruction(MCInst &Instr, uint64_t &Size,
                              ArrayRef<uint8_t> Bytes, uint64_t Address,
                              raw_ostream &CStream) const override;
};

DecodeStatus M68kDisassembler::getInstruction(MCInst &Instr, uint64_t &Size,
                                              ArrayRef<uint8_t> Bytes,
                                              uint64_t Address,
                                              raw_ostream &CStream) const {
  // An instruction is at least one word.
  if (Bytes.size() < 2) {
    Size = Bytes.size();
    return DecodeStatus::Fail;
  }

  // The decoder reads the extension words of the instruction it tries, which
  // can be past the end of the buffer: an instruction at the end of a section,
  // or a word that would be a longer instruction if it were whole. Let it read
  // zeros there, and fail an instruction that does not fit.
  auto MakeUp = [&](APInt &Insn, unsigned InstrBits) {
    unsigned Idx = Insn.getBitWidth() >> 3;
    unsigned RoundUp = alignTo(InstrBits, Align(16));
    if (RoundUp > Insn.getBitWidth())
      Insn = Insn.zext(RoundUp);
    RoundUp = RoundUp >> 3;
    for (; Idx < RoundUp; Idx += 2) {
      uint16_t Word =
          Idx + 2 <= Bytes.size() ? support::endian::read16be(&Bytes[Idx]) : 0;
      Insn.insertBits(Word, Idx * 8, 16);
    }
  };
  APInt Insn(16, support::endian::read16be(Bytes.data()));
  // 2 bytes of data are consumed, so set Size to 2
  // If we don't do this, disassembler may generate result even
  // the encoding is invalid. We need to let it fail correctly.
  Size = 2;
  DecodeStatus Result = decodeInstruction(DecoderTable80, Instr, Insn, Address,
                                          this, STI, MakeUp);
  if (Result != DecodeStatus::Success)
    return Result;

  uint64_t Length = InstrLenTable[Instr.getOpcode()] >> 3;
  if (Length > Bytes.size()) {
    Instr.clear();
    return DecodeStatus::Fail;
  }
  // DIVS.L and DIVU.L name their register twice in the extension word, as
  // the quotient (Dq) and the remainder (Dr). The decoder reads one of the
  // two; when they differ, the instruction is DIVSL.L or DIVUL.L, which this
  // backend does not have.
  unsigned Opc = Instr.getOpcode();
  if (Opc == M68k::SDIVd32d32 || Opc == M68k::UDIVd32d32) {
    uint16_t Ext = support::endian::read16be(&Bytes[2]);
    if (((Ext >> 12) & 7) != (Ext & 7)) {
      Instr.clear();
      return DecodeStatus::Fail;
    }
  }
  Size = Length;
  return Result;
}

static MCDisassembler *createM68kDisassembler(const Target &T,
                                              const MCSubtargetInfo &STI,
                                              MCContext &Ctx) {
  return new M68kDisassembler(STI, Ctx);
}

extern "C" LLVM_EXTERNAL_VISIBILITY void LLVMInitializeM68kDisassembler() {
  // Register the disassembler.
  TargetRegistry::RegisterMCDisassembler(getTheM68kTarget(),
                                         createM68kDisassembler);
}
