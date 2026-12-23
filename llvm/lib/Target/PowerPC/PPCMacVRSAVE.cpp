//===-- PPCMacVRSAVE.cpp - Keep VRSAVE for classic Mac OS -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// VRSAVE (SPR 256) has a bit for each AltiVec register, the most significant
// bit for v0. Mac OS 9 saves only the registers whose bit is set when it
// switches from one preemptive task to another; the others have other contents
// when the task runs again. So a function that uses AltiVec registers has to
// set their bits, and to put the caller's value back when it returns, as
// Apple's and Metrowerks' compilers did. AIX and Linux ignore VRSAVE.
//
// This takes three passes:
//
//  1. PPCMacVRSAVEInsert, before register allocation, saves VRSAVE in a virtual
//     register at the start of the function, sets it, sets it again after each
//     call, and restores it in each block that returns. The registers are not
//     known yet: UPDATE_VRSAVE stands for the OR with their mask.
//  2. PPCMacVRSAVEPlace, after register allocation, moves each setting after a
//     call up to that call: the allocator puts its reloads in between, and
//     their registers must not be in use while VRSAVE lacks them.
//  3. PPCMacVRSAVEExpand replaces UPDATE_VRSAVE. It runs just before the code
//     is emitted, because the scheduler after register allocation can still
//     rename registers.
//
// PPCInstrInfo::isSchedulingBoundary keeps the schedulers from moving vector
// instructions out of the part of the function in which the bits are set.
//
// An argument in a vector register is covered by the caller's bits until ours
// are set, and a result by the caller's after ours are gone: the caller names
// the register too.
//
// VRSAVE is set again after calls because the Thread Manager does not switch it
// with its cooperative threads: after a call that yields, it holds what the
// other thread left there. The same goes for the places where an exception is
// caught and setjmp returns again, which skip the callees' restores.
//
//===----------------------------------------------------------------------===//

#include "PPC.h"
#include "PPCInstrInfo.h"
#include "PPCSubtarget.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Analysis.h"

using namespace llvm;

#define DEBUG_TYPE "ppc-mac-vrsave"

static bool isVectorReg(Register Reg, const MachineRegisterInfo &MRI) {
  if (Reg.isPhysical())
    return PPC::VRRCRegClass.contains(Reg);
  const TargetRegisterClass *RC = Reg ? MRI.getRegClassOrNull(Reg) : nullptr;
  return RC && PPC::VRRCRegClass.hasSubClassEq(RC);
}

/// Whether \p MI names an AltiVec register. A call's register mask does not
/// count: it is the callee that uses those registers.
static bool usesVectorReg(const MachineInstr &MI,
                          const MachineRegisterInfo &MRI) {
  if (MI.isDebugInstr())
    return false;
  return any_of(MI.operands(), [&](const MachineOperand &MO) {
    return MO.isReg() && isVectorReg(MO.getReg(), MRI);
  });
}

static bool insertVRSAVE(MachineFunction &MF) {
  const PPCSubtarget &ST = MF.getSubtarget<PPCSubtarget>();
  if (!ST.getTargetTriple().isOSMacOSClassic() || !ST.hasAltivec() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return false;

  MachineRegisterInfo &MRI = MF.getRegInfo();
  if (none_of(MF, [&](const MachineBasicBlock &MBB) {
        return any_of(MBB, [&](const MachineInstr &MI) {
          return usesVectorReg(MI, MRI);
        });
      }))
    return false;

  const PPCInstrInfo *TII = ST.getInstrInfo();
  Register Caller = MRI.createVirtualRegister(&PPC::GPRCRegClass);
  Register Ours = MRI.createVirtualRegister(&PPC::GPRCRegClass);

  // The entry block has no predecessors, so this runs once, before anything
  // else.
  MachineBasicBlock &Entry = MF.front();
  MachineBasicBlock::iterator Start = Entry.begin();
  DebugLoc DL;
  BuildMI(Entry, Start, DL, TII->get(PPC::MFVRSAVE), Caller);
  BuildMI(Entry, Start, DL, TII->get(PPC::UPDATE_VRSAVE), Ours).addReg(Caller);
  BuildMI(Entry, Start, DL, TII->get(PPC::MTVRSAVE)).addReg(Ours);

  for (MachineBasicBlock &MBB : MF) {
    if (MBB.isEHPad()) {
      MachineBasicBlock::iterator I = MBB.SkipPHIsLabelsAndDebug(MBB.begin());
      BuildMI(MBB, I, MBB.findDebugLoc(I), TII->get(PPC::MTVRSAVE))
          .addReg(Ours);
    }
    // Nothing follows the last call of a block without a way out.
    bool Returns = !MBB.succ_empty() || MBB.isReturnBlock();
    for (MachineInstr &MI : make_early_inc_range(MBB))
      if (Returns && MI.isCall() && !MI.isTerminator())
        BuildMI(MBB, std::next(MI.getIterator()), MI.getDebugLoc(),
                TII->get(PPC::MTVRSAVE))
            .addReg(Ours);

    if (!MBB.isReturnBlock())
      continue;
    MachineBasicBlock::iterator Term = MBB.getFirstTerminator();
    // A tail call hands its vector arguments over in registers that our caller
    // may not have marked. Leave our bits set then: too many do no harm.
    if (Term != MBB.end() && Term->isCall() && usesVectorReg(*Term, MRI))
      continue;
    BuildMI(MBB, Term, MBB.findDebugLoc(Term), TII->get(PPC::MTVRSAVE))
        .addReg(Caller)
        .setMIFlag(MachineInstr::FrameDestroy); // for placeVRSAVE
  }
  return true;
}

/// Moves \p Set, the MTVRSAVE after a call or in a landing pad, up to that call
/// or label, if vector instructions have come between them. What it takes to
/// have its operand in a register (a reload or a copy) moves with it.
static bool placeVRSAVE(MachineInstr &Set, const MachineRegisterInfo &MRI,
                        const TargetRegisterInfo &TRI) {
  MachineBasicBlock &MBB = *Set.getParent();
  bool Vectors = false;
  SmallVector<MachineInstr *, 2> Needed; // in reverse order
  SmallVector<Register, 2> Wanted = {Set.getOperand(0).getReg()};
  MachineBasicBlock::iterator To = Set.getIterator();
  while (To != MBB.begin()) {
    MachineInstr &MI = *std::prev(To);
    if (MI.isCall() || MI.isPosition())
      break;
    // The function's first setting.
    if (MI.getOpcode() == PPC::MTVRSAVE || MI.getOpcode() == PPC::UPDATE_VRSAVE)
      return false;
    --To;
    Vectors |= usesVectorReg(MI, MRI);
    if (any_of(Wanted,
               [&](Register R) { return MI.modifiesRegister(R, &TRI); })) {
      Needed.push_back(&MI);
      for (const MachineOperand &MO : MI.uses())
        if (MO.isReg() && MO.getReg().isPhysical())
          Wanted.push_back(MO.getReg());
    }
  }
  if (!Vectors)
    return false;

  // Between a call and the setting there are only the allocator's reloads and
  // copies, and none of them has another use for the registers.
  for (MachineInstr *MI : reverse(Needed)) {
    if (MI->getIterator() == To)
      ++To;
    else
      MBB.splice(To, &MBB, MI->getIterator());
  }
  MBB.splice(To, &MBB, Set.getIterator());
  return true;
}

static bool placeVRSAVE(MachineFunction &MF) {
  const PPCSubtarget &ST = MF.getSubtarget<PPCSubtarget>();
  if (!ST.getTargetTriple().isOSMacOSClassic() || !ST.hasAltivec())
    return false;
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : make_early_inc_range(MBB))
      if (MI.getOpcode() == PPC::MTVRSAVE &&
          !MI.getFlag(MachineInstr::FrameDestroy))
        Changed |= placeVRSAVE(MI, MF.getRegInfo(), *ST.getRegisterInfo());
  return Changed;
}

static bool expandVRSAVE(MachineFunction &MF) {
  const PPCSubtarget &ST = MF.getSubtarget<PPCSubtarget>();
  if (!ST.getTargetTriple().isOSMacOSClassic() || !ST.hasAltivec())
    return false;

  // The update is in the entry block, but a pass may have split that.
  MachineInstr *Update = nullptr;
  uint32_t Mask = 0;
  const TargetRegisterInfo *TRI = ST.getRegisterInfo();
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      if (MI.isDebugInstr())
        continue;
      if (MI.getOpcode() == PPC::UPDATE_VRSAVE) {
        assert(!Update && "VRSAVE is updated once");
        Update = &MI;
        continue;
      }
      for (const MachineOperand &MO : MI.operands())
        if (MO.isReg() && MO.getReg().isPhysical() &&
            PPC::VRRCRegClass.contains(MO.getReg()))
          Mask |= 0x80000000u >> TRI->getEncodingValue(MO.getReg());
    }
  }
  if (!Update)
    return false;

  const PPCInstrInfo *TII = ST.getInstrInfo();
  MachineBasicBlock &MBB = *Update->getParent();
  const DebugLoc &DL = Update->getDebugLoc();
  Register Dst = Update->getOperand(0).getReg();
  Register Src = Update->getOperand(1).getReg();
  if (Mask >> 16) {
    BuildMI(MBB, Update, DL, TII->get(PPC::ORIS), Dst)
        .addReg(Src)
        .addImm(Mask >> 16);
    Src = Dst;
  }
  // Without any bits left this is a copy, if one is needed.
  if ((Mask & 0xFFFF) || Src != Dst)
    BuildMI(MBB, Update, DL, TII->get(PPC::ORI), Dst)
        .addReg(Src)
        .addImm(Mask & 0xFFFF);
  Update->eraseFromParent();
  return true;
}

namespace {
struct PPCMacVRSAVEInsertLegacy : public MachineFunctionPass {
  static char ID;
  PPCMacVRSAVEInsertLegacy() : MachineFunctionPass(ID) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    return insertVRSAVE(MF);
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
};

struct PPCMacVRSAVEPlaceLegacy : public MachineFunctionPass {
  static char ID;
  PPCMacVRSAVEPlaceLegacy() : MachineFunctionPass(ID) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    return placeVRSAVE(MF);
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }
};

struct PPCMacVRSAVEExpandLegacy : public MachineFunctionPass {
  static char ID;
  PPCMacVRSAVEExpandLegacy() : MachineFunctionPass(ID) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    return expandVRSAVE(MF);
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }
};
} // namespace

INITIALIZE_PASS(PPCMacVRSAVEInsertLegacy, "ppc-mac-vrsave-insert",
                "PowerPC classic Mac OS VRSAVE insertion", false, false)
INITIALIZE_PASS(PPCMacVRSAVEPlaceLegacy, "ppc-mac-vrsave-place",
                "PowerPC classic Mac OS VRSAVE placement", false, false)
INITIALIZE_PASS(PPCMacVRSAVEExpandLegacy, "ppc-mac-vrsave-expand",
                "PowerPC classic Mac OS VRSAVE expansion", false, false)

char PPCMacVRSAVEInsertLegacy::ID = 0;
char PPCMacVRSAVEPlaceLegacy::ID = 0;
char PPCMacVRSAVEExpandLegacy::ID = 0;

FunctionPass *llvm::createPPCMacVRSAVEInsertLegacyPass() {
  return new PPCMacVRSAVEInsertLegacy();
}
FunctionPass *llvm::createPPCMacVRSAVEPlaceLegacyPass() {
  return new PPCMacVRSAVEPlaceLegacy();
}
FunctionPass *llvm::createPPCMacVRSAVEExpandLegacyPass() {
  return new PPCMacVRSAVEExpandLegacy();
}

PreservedAnalyses
PPCMacVRSAVEInsertPass::run(MachineFunction &MF,
                            MachineFunctionAnalysisManager &MFAM) {
  if (!insertVRSAVE(MF))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

PreservedAnalyses
PPCMacVRSAVEPlacePass::run(MachineFunction &MF,
                           MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(this, MF);
  if (!placeVRSAVE(MF))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

PreservedAnalyses
PPCMacVRSAVEExpandPass::run(MachineFunction &MF,
                            MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(this, MF);
  if (!expandVRSAVE(MF))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
