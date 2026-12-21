//===-- M68kInstrAtomics.td - Atomics Instructions ---------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

// An atomic load or store of up to 32 bits is a move, which an interrupt
// cannot split. The addressing modes are tried in the order of the plain
// moves' (PC-relative and absolute before (An)), so that an access to a
// global does not first load its address into a register.
foreach size = [8, 16, 32] in {
  defvar AtomicLoad = !cast<SDPatternOperator>("atomic_load_"#size);
  defvar AtomicStore = !cast<SDPatternOperator>("atomic_store_"#size);
  defvar VT = !cast<MxType>("MxType"#size).VT;

  foreach mode = [["k", "PCI"], ["q", "PCD"], ["f", "ARII"], ["p", "ARID"],
                  ["b", "AL"], ["j", "ARI"]] in
  def : Pat<(AtomicLoad !cast<ComplexPattern>("MxCP_"#mode[1]):$ptr),
            (!cast<MxInst>("MOV"#size#"d"#mode[0])
               !cast<MxMemOp>("Mx"#mode[1]#size):$ptr)>;

  foreach mode = [["f", "ARII"], ["p", "ARID"], ["b", "AL"], ["j", "ARI"]] in {
    defvar Ptr = !cast<ComplexPattern>("MxCP_"#mode[1]);
    defvar Mem = !cast<MxMemOp>("Mx"#mode[1]#size);
    // clr.b, clr.w and clr.l: one instruction too (the 68000 reads the
    // operand first, within the instruction).
    def : Pat<(AtomicStore (VT 0), Ptr:$ptr),
              (!cast<MxInst>("CLR"#size#mode[0]) Mem:$ptr)>;
    def : Pat<(AtomicStore (VT imm:$val), Ptr:$ptr),
              (!cast<MxInst>("MOV"#size#mode[0]#"i") Mem:$ptr, imm:$val)>;
    def : Pat<(AtomicStore !cast<MxRegOp>("MxDRD"#size):$val, Ptr:$ptr),
              (!cast<MxInst>("MOV"#size#mode[0]#"d") Mem:$ptr,
                                                     !cast<MxRegOp>("MxDRD"#size):$val)>;
  }
}

let Predicates = [AtLeastM68020] in {
// CAS compares $dc with the operand and sets the condition codes from that.
let Defs = [CCR] in {
class MxCASARIOp<bits<2> size_encoding, MxType type>
    : MxInst<(outs type.ROp:$out),
             (ins type.ROp:$dc, type.ROp:$du, !cast<MxMemOp>("MxARI"#type.Size):$mem),
             "cas."#type.Prefix#" $dc, $du, $mem"> {
  let Inst = (ascend
                (descend 0b00001, size_encoding, 0b011, MxEncAddrMode_j<"mem">.EA),
                (descend 0b0000000, (operand "$du", 3), 0b000, (operand "$dc", 3))
              );
  let Constraints = "$out = $dc";
  let mayLoad = 1;
  let mayStore = 1;
}

def CASARI8  : MxCASARIOp<0x1, MxType8d>;
def CASARI16 : MxCASARIOp<0x2, MxType16d>;
def CASARI32 : MxCASARIOp<0x3, MxType32d>;

class MxCASARIDOp<bits<2> size_encoding, MxType type>
    : MxInst<(outs type.ROp:$out),
             (ins type.ROp:$dc, type.ROp:$du, !cast<MxMemOp>("MxARID"#type.Size):$mem),
             "cas."#type.Prefix#" $dc, $du, $mem"> {
  let Inst = (ascend
                (descend 0b00001, size_encoding, 0b011, MxEncAddrMode_p<"mem">.EA),
                (descend 0b0000000, (operand "$du", 3), 0b000, (operand "$dc", 3)),
                MxEncAddrMode_p<"mem">.Supplement
              );
  let Constraints = "$out = $dc";
  let mayLoad = 1;
  let mayStore = 1;
}

def CASARID8  : MxCASARIDOp<0x1, MxType8d>;
def CASARID16 : MxCASARIDOp<0x2, MxType16d>;
def CASARID32 : MxCASARIDOp<0x3, MxType32d>;

class MxCASARIIOp<bits<2> size_encoding, MxType type>
    : MxInst<(outs type.ROp:$out),
             (ins type.ROp:$dc, type.ROp:$du, !cast<MxMemOp>("MxARII"#type.Size):$mem),
             "cas."#type.Prefix#" $dc, $du, $mem"> {
  let Inst = (ascend
                (descend 0b00001, size_encoding, 0b011, MxEncAddrMode_f<"mem">.EA),
                (descend 0b0000000, (operand "$du", 3), 0b000, (operand "$dc", 3)),
                MxEncAddrMode_f<"mem">.Supplement
              );
  let Constraints = "$out = $dc";
  let mayLoad = 1;
  let mayStore = 1;
}

def CASARII8  : MxCASARIIOp<0x1, MxType8d>;
def CASARII16 : MxCASARIIOp<0x2, MxType16d>;
def CASARII32 : MxCASARIIOp<0x3, MxType32d>;

class MxCASALOp<bits<2> size_encoding, MxType type>
    : MxInst<(outs type.ROp:$out),
             (ins type.ROp:$dc, type.ROp:$du, !cast<MxMemOp>("MxAL"#type.Size):$mem),
             "cas."#type.Prefix#" $dc, $du, $mem"> {
  let Inst = (ascend
                (descend 0b00001, size_encoding, 0b011, MxEncAddrMode_abs<"mem", true>.EA),
                (descend 0b0000000, (operand "$du", 3), 0b000, (operand "$dc", 3)),
                MxEncAddrMode_abs<"mem", true>.Supplement
              );
  let Constraints = "$out = $dc";
  let mayLoad = 1;
  let mayStore = 1;
}

def CASAL8  : MxCASALOp<0x1, MxType8d>;
def CASAL16 : MxCASALOp<0x2, MxType16d>;
def CASAL32 : MxCASALOp<0x3, MxType32d>;
} // let Defs = [CCR]

foreach mode = ["ARI", "ARII", "ARID", "AL"] in {
foreach size = [8, 16, 32] in {
  def : Pat<(!cast<SDPatternOperator>("atomic_cmp_swap_i"#size) !cast<ComplexPattern>("MxCP_"#mode):$ptr,
                                                                !cast<MxRegOp>("MxDRD"#size):$cmp,
                                                                !cast<MxRegOp>("MxDRD"#size):$new),
            (!cast<MxInst>("CAS"#mode#size) !cast<MxRegOp>("MxDRD"#size):$cmp,
                                       !cast<MxRegOp>("MxDRD"#size):$new,
                                       !cast<MxMemOp>("Mx"#mode#size):$ptr)>;
} // size
} // addr mode
} // let Predicates = [AtLeastM68020]
