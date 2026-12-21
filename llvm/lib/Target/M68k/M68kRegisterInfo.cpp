//===-- M68kRegisterInfo.cpp - CPU0 Register Information --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the CPU0 implementation of the TargetRegisterInfo class.
///
//===----------------------------------------------------------------------===//

#include "M68kRegisterInfo.h"

#include "M68k.h"
#include "M68kMachineFunction.h"
#include "M68kSubtarget.h"

#include "MCTargetDesc/M68kMCTargetDesc.h"

#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

#define GET_REGINFO_TARGET_DESC
#include "M68kGenRegisterInfo.inc"

#define DEBUG_TYPE "m68k-reg-info"

using namespace llvm;

// Pin the vtable to this file.
void M68kRegisterInfo::anchor() {}

M68kRegisterInfo::M68kRegisterInfo(const M68kSubtarget &ST)
    // The return address column of the call frame information is the
    // program counter (DWARF register 24), as in GCC.
    : M68kGenRegisterInfo(M68k::PC, 0, 0, M68k::PC), Subtarget(ST) {
  StackPtr = M68k::SP;
  if (ST.getTargetTriple().isOSAmigaOS() || ST.getTargetTriple().isOSOS9()) {
    // AmigaOS passes the library base in A6 to every OS call, so A6 can't
    // hold the frame. Amiga compilers use A5 for the frame pointer, and A4
    // for the small-data base.
    // OS-9 keeps the data area base in A6.
    FramePtr = M68k::A5;
    GlobalBasePtr = M68k::A4;
  } else {
    FramePtr = M68k::A6;
    GlobalBasePtr = M68k::A5;
  }
  BasePtr = M68k::A4;
}

//===----------------------------------------------------------------------===//
// Callee Saved Registers methods
//===----------------------------------------------------------------------===//

const MCPhysReg *
M68kRegisterInfo::getCalleeSavedRegs(const MachineFunction *MF) const {
  // An interrupt handler returns to code that expects every register
  // unchanged: it saves whatever it uses, also the registers that the
  // functions it calls may change.
  if (MF && MF->getFunction().getCallingConv() == CallingConv::M68k_INTR)
    return CSR_M68k_INTR_SaveList;
  return CSR_STD_SaveList;
}

const uint32_t *
M68kRegisterInfo::getCallPreservedMask(const MachineFunction &MF,
                                       CallingConv::ID CC) const {
  if (CC == CallingConv::M68k_Pascal)
    return CSR_M68k_Pascal_RegMask;
  return CSR_STD_RegMask;
}

// Keep only the data registers of RC when Idx is the low word.
static const TargetRegisterClass *
lowWordInDataRegs(const TargetRegisterInfo &TRI, const TargetRegisterClass *RC,
                  unsigned Idx) {
  if (!RC || Idx != M68k::MxSubRegIndex16Lo)
    return RC;
  return TRI.getCommonSubClass(RC, &M68k::DR32RegClass);
}

const TargetRegisterClass *
M68kRegisterInfo::getSubClassWithSubReg(const TargetRegisterClass *RC,
                                        unsigned Idx) const {
  return lowWordInDataRegs(
      *this, M68kGenRegisterInfo::getSubClassWithSubReg(RC, Idx), Idx);
}

const TargetRegisterClass *
M68kRegisterInfo::getMatchingSuperRegClass(const TargetRegisterClass *A,
                                           const TargetRegisterClass *B,
                                           unsigned Idx) const {
  return lowWordInDataRegs(
      *this, M68kGenRegisterInfo::getMatchingSuperRegClass(A, B, Idx), Idx);
}

const TargetRegisterClass *
M68kRegisterInfo::getRegsForTailCall(const MachineFunction &MF) const {
  return &M68k::XR32_TCRegClass;
}

unsigned
M68kRegisterInfo::getMatchingMegaReg(unsigned Reg,
                                     const TargetRegisterClass *RC) const {
  for (MCPhysReg Super : superregs(Reg))
    if (RC->contains(Super))
      return Super;
  return 0;
}

const TargetRegisterClass *
M68kRegisterInfo::getMaximalPhysRegClass(unsigned reg, MVT VT) const {
  assert(Register::isPhysicalRegister(reg) &&
         "reg must be a physical register");

  // Pick the most sub register class of the right type that contains
  // this physreg.
  const TargetRegisterClass *BestRC = nullptr;
  for (const TargetRegisterClass &RC : regclasses()) {
    if ((VT == MVT::Other || isTypeLegalForClass(RC, VT)) && RC.contains(reg) &&
        (!BestRC ||
         (BestRC->hasSubClass(&RC) && RC.getNumRegs() > BestRC->getNumRegs())))
      BestRC = &RC;
  }

  assert(BestRC && "Couldn't find the register class");
  return BestRC;
}

int M68kRegisterInfo::getRegisterOrder(unsigned Reg,
                                       const TargetRegisterClass &TRC) const {
  for (unsigned i = 0; i < TRC.getNumRegs(); ++i) {
    if (regsOverlap(Reg, TRC.getRegister(i))) {
      return i;
    }
  }
  return -1;
}

int M68kRegisterInfo::getSpillRegisterOrder(unsigned Reg) const {
  int Result = getRegisterOrder(Reg, *getRegClass(M68k::SPILLRegClassID));
  assert(Result >= 0 && "Can not determine spill order");
  return Result;
}

BitVector M68kRegisterInfo::getReservedRegs(const MachineFunction &MF) const {
  const M68kFrameLowering *TFI = getFrameLowering(MF);

  BitVector Reserved(getNumRegs());

  // Set a register's and its sub-registers and aliases as reserved.
  auto setBitVector = [&Reserved, this](unsigned Reg) {
    for (MCRegAliasIterator I(Reg, this, /* self */ true); I.isValid(); ++I) {
      Reserved.set(*I);
    }
    for (MCPhysReg I : subregs_inclusive(Reg)) {
      Reserved.set(I);
    }
  };

  // Registers reserved by users
  for (size_t Reg = 0, Total = getNumRegs(); Reg != Total; ++Reg) {
    if (MF.getSubtarget<M68kSubtarget>().isRegisterReservedByUser(Reg))
      setBitVector(Reg);
  }

  setBitVector(M68k::PC);
  setBitVector(M68k::SP);

  // On classic Mac OS, A5 points to the application's globals and jump
  // table, and the Toolbox reads it at any time, interrupts included.
  if (MF.getSubtarget<M68kSubtarget>().getTargetTriple().isOSMacOSClassic())
    setBitVector(M68k::A5);

  // On OS-9, A6 points into the data area of the process for all its code,
  // signal handlers included.
  if (MF.getSubtarget<M68kSubtarget>().isTargetOS9())
    setBitVector(M68k::A6);

  if (TFI->hasFP(MF)) {
    setBitVector(FramePtr);
  }

  // Set the base-pointer register and its aliases as reserved if needed.
  if (hasBasePointer(MF)) {
    CallingConv::ID CC = MF.getFunction().getCallingConv();
    const uint32_t *RegMask = getCallPreservedMask(MF, CC);
    if (MachineOperand::clobbersPhysReg(RegMask, getBaseRegister()))
      report_fatal_error("Stack realignment in presence of dynamic allocas is "
                         "not supported with"
                         "this calling convention.");

    setBitVector(getBaseRegister());
  }

  return Reserved;
}

// The width of the displacement at operand DispIdx of MI: 8 bits in
// (d8,An,Xn), whose memory operand has three parts, and 16 in (d16,An).
static unsigned getFrameIndexDispBits(const MachineInstr &MI,
                                      unsigned DispIdx) {
  unsigned Opc = MI.getOpcode();
  for (unsigned L = 0, Idx = 0; Idx <= DispIdx && Idx < MI.getNumOperands();
       ++L) {
    unsigned Size = M68k::getLogicalOperandSize(Opc, L);
    if (Idx == DispIdx)
      return Size == 3 ? 8 : 16;
    if (!Size)
      break;
    Idx += Size;
  }
  return 16;
}

bool M68kRegisterInfo::eliminateFrameIndex(MachineBasicBlock::iterator II,
                                           int SPAdj, unsigned FIOperandNum,
                                           RegScavenger *RS) const {
  MachineInstr &MI = *II;
  MachineFunction &MF = *MI.getParent()->getParent();
  const M68kFrameLowering *TFI = getFrameLowering(MF);

  // We have either (i,An,Rn) or (i,An) EA form
  // NOTE Base contains the FI and we need to backtrace a bit to get Disp
  MachineOperand &Disp = MI.getOperand(FIOperandNum - 1);
  MachineOperand &Base = MI.getOperand(FIOperandNum);

  int Imm = (int)(Disp.getImm());
  int FIndex = (int)(Base.getIndex());

  // FIXME tail call: implement jmp from mem
  bool AfterFPPop = false;

  unsigned BasePtr;
  if (TFI->isRealignedCalleeSavedSlot(MF, FIndex))
    BasePtr = FramePtr;
  else if (hasBasePointer(MF))
    BasePtr = (FIndex < 0 ? FramePtr : getBaseRegister());
  else if (hasStackRealignment(MF))
    BasePtr = (FIndex < 0 ? FramePtr : StackPtr);
  else if (AfterFPPop)
    BasePtr = StackPtr;
  else
    BasePtr = (TFI->hasFP(MF) ? FramePtr : StackPtr);

  Base.ChangeToRegister(BasePtr, false);

  // Now add the frame object offset to the offset from FP.
  int64_t FIOffset;
  Register IgnoredFrameReg;
  if (AfterFPPop) {
    // Tail call jmp happens after FP is popped.
    const MachineFrameInfo &MFI = MF.getFrameInfo();
    FIOffset = MFI.getObjectOffset(FIndex) - TFI->getOffsetOfLocalArea();
  } else {
    FIOffset =
        TFI->getFrameIndexReference(MF, FIndex, IgnoredFrameReg).getFixed();
  }

  if (BasePtr == StackPtr)
    FIOffset += SPAdj;

  int64_t Offset = FIOffset + Imm;
  if (isIntN(getFrameIndexDispBits(MI, FIOperandNum - 1), Offset)) {
    Disp.ChangeToImmediate(Offset);
    return false;
  }

  // The offset does not fit the displacement, which would silently keep its
  // low bits. Form the address in a register, which the register scavenger
  // allocates, and use it with no displacement. The condition codes can be
  // live here, between a compare and its branch: MOVEA and ADDA leave them
  // alone, and the forms used here say so.
  if (!requiresFrameIndexScavenging(MF))
    report_fatal_error("M68k: frame offset out of range of its displacement");
  MachineBasicBlock &MBB = *MI.getParent();
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  const DebugLoc &DL = MI.getDebugLoc();
  // An LEA forms the address in its own destination.
  if (MI.getOpcode() == M68k::LEA32p) {
    Register Dst = MI.getOperand(0).getReg();
    if (Dst != BasePtr)
      BuildMI(MBB, II, DL, TII.get(M68k::MOVA32aa_KeepCCR), Dst)
          .addReg(BasePtr);
    BuildMI(MBB, II, DL, TII.get(M68k::ADDA32ai_KeepCCR), Dst)
        .addReg(Dst)
        .addImm(Offset);
    MI.eraseFromParent();
    return true;
  }
  Register Addr = MF.getRegInfo().createVirtualRegister(&M68k::AR32RegClass);
  BuildMI(MBB, II, DL, TII.get(M68k::MOVA32aa_KeepCCR), Addr).addReg(BasePtr);
  BuildMI(MBB, II, DL, TII.get(M68k::ADDA32ai_KeepCCR), Addr)
      .addReg(Addr, RegState::Kill)
      .addImm(Offset);
  Base.ChangeToRegister(Addr, /*isDef=*/false, /*isImp=*/false,
                        /*isKill=*/true);
  Disp.ChangeToImmediate(0);
  return false;
}

bool M68kRegisterInfo::requiresRegisterScavenging(
    const MachineFunction &MF) const {
  return requiresFrameIndexScavenging(MF);
}

bool M68kRegisterInfo::requiresFrameIndexScavenging(
    const MachineFunction &MF) const {
  // Decide once: the prologue and epilogue inserter asks again after it has
  // grown the frame, and must get the same answer.
  std::optional<bool> &LargeFrame =
      MF.getInfo<M68kMachineFunctionInfo>()->getLargeFrame();
  if (LargeFrame)
    return *LargeFrame;
  // The offsets reach as far as the frame, the callee-saved registers, the
  // return address and the frame pointer (which the estimate leaves out:
  // allow 128 bytes for them), and the incoming arguments above. While the
  // arguments of a call are pushed, they reach the size of those too.
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  int64_t Reach = MFI.estimateStackSize(MF) + 128;
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  int64_t CallFrame = 0;
  for (const MachineBasicBlock &MBB : MF)
    for (const MachineInstr &MI : MBB)
      if (MI.getOpcode() == TII.getCallFrameSetupOpcode())
        CallFrame = std::max<int64_t>(CallFrame, TII.getFrameSize(MI));
  Reach += CallFrame;
  int64_t Args = 0;
  for (int I = MFI.getObjectIndexBegin(); I < 0; ++I)
    Args = std::max(Args, MFI.getObjectOffset(I) + MFI.getObjectSize(I));
  LargeFrame = !isInt<16>(Reach + Args);
  return *LargeFrame;
}

bool M68kRegisterInfo::trackLivenessAfterRegAlloc(
    const MachineFunction &MF) const {
  return true;
}

static bool CantUseSP(const MachineFrameInfo &MFI) {
  return MFI.hasVarSizedObjects() || MFI.hasOpaqueSPAdjustment();
}

bool M68kRegisterInfo::hasBasePointer(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();

  if (!Subtarget.getCLOpts().use_base_pointer)
    return false;

  // When we need stack realignment, we can't address the stack from the frame
  // pointer.  When we have dynamic allocas or stack-adjusting inline asm, we
  // can't address variables from the stack pointer.  MS inline asm can
  // reference locals while also adjusting the stack pointer.  When we can't
  // use both the SP and the FP, we need a separate base pointer register.
  bool CantUseFP = hasStackRealignment(MF);
  return CantUseFP && CantUseSP(MFI);
}

bool M68kRegisterInfo::canRealignStack(const MachineFunction &MF) const {
  if (!TargetRegisterInfo::canRealignStack(MF))
    return false;

  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const MachineRegisterInfo *MRI = &MF.getRegInfo();

  // Stack realignment requires a frame pointer.  If we already started
  // register allocation with frame pointer elimination, it is too late now.
  if (!MRI->canReserveReg(FramePtr))
    return false;

  // If a base pointer is necessary. Check that it isn't too late to reserve it.
  if (CantUseSP(MFI))
    return MRI->canReserveReg(BasePtr);

  return true;
}

Register M68kRegisterInfo::getFrameRegister(const MachineFunction &MF) const {
  const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering();
  return TFI->hasFP(MF) ? FramePtr : StackPtr;
}

const TargetRegisterClass *M68kRegisterInfo::intRegClass(unsigned size) const {
  return &M68k::DR32RegClass;
}
