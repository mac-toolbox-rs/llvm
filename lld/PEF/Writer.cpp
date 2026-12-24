//===- Writer.cpp ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Lays the live csects out as one PEF code section and one PEF data section,
// applies the relocations, and writes the PEF container.
//
// The code section holds the code csects, then a glue stub for each imported
// function that the program calls. The data section holds the ordinary data,
// the TOC, a TOC slot for each glue stub, and then the zeroed data, which
// takes no room in the file.
//
// The word that r2 points to, at the start of the TOC or 32 KiB into it, is
// not used. An exception table names a type by the offset of its TOC entry
// from r2, and the offset 0 there means catch (...).
//
// The Code Fragment Manager loads each section anywhere, so every word that
// holds an address needs a loader relocation: such words are only allowed in
// the data section. Code reaches data through the TOC (r2), and other code
// with relative branches.
//
// A PEF container has no place for symbols or debug information. With
// --debug-file they go to a file of their own, for a debugger on another
// machine: an XCOFF file with the two sections as they are in the container,
// a symbol for every csect and global name, and the objects' DWARF sections
// linked to match.
//
//===----------------------------------------------------------------------===//

#include "Config.h"
#include "MacFile.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Path.h"
#include <map>

using namespace llvm;
using namespace llvm::XCOFF;
using namespace llvm::support::endian;
using lld::xcoff::SymRef;

namespace lld::pef {
namespace {
constexpr uint32_t nop = 0x60000000;
constexpr uint32_t restoreTOC = 0x80410014; // lwz r2, 20(r1)

// How far r2 points into a TOC that is larger than this.
constexpr uint32_t tocReach = 0x8000;

// Glue for a call to an imported function: load its descriptor from the TOC,
// save r2, and jump to its code with its TOC in r2.
constexpr uint32_t glue[] = {
    0x81820000, // lwz   r12, slot(r2)
    0x90410014, // stw   r2, 20(r1)
    0x800c0000, // lwz   r0, 0(r12)
    0x804c0004, // lwz   r2, 4(r12)
    0x7c0903a6, // mtctr r0
    0x4e800420, // bctr
};

// A branch that does not reach its target (32 MiB) goes through a thunk: load
// the target's address from the TOC and jump. The TOC does not change.
constexpr uint32_t thunk[] = {
    0x3d820000, // addis r12, r2, slot@u
    0x818c0000, // lwz   r12, slot@l(r12)
    0x7d8903a6, // mtctr r12
    0x4e800420, // bctr
};
// How much code shares one block of thunks, and how far a direct branch goes.
constexpr uint32_t thunkGroup = 0x1000000;
constexpr int64_t branchReach = 0x1f00000;

// What a relocation refers to.
struct Target {
  enum Kind { Csect, Import, Null } kind = Null;
  InputCsect *csect = nullptr;
  uint32_t offset = 0;
  ImportSym *import = nullptr;
  bool code = false; // the code of an imported function, not its descriptor
};

// What the loader adds to a word of the data section.
struct Fixup {
  enum Kind { Code, Data, Import } kind;
  ImportSym *import = nullptr;
};

class Writer {
public:
  void run();

private:
  Target resolve(const ObjFile *f, uint32_t symIdx);
  bool isCode(const InputCsect *c) const { return c->out == OutKind::Text; }
  void layout();
  void mergeTOC();
  void applyRelocs(InputCsect *c);
  uint8_t *at(const InputCsect *c, uint32_t off);
  std::vector<uint16_t> relocInstructions();
  std::vector<uint8_t> makeLoader();
  std::vector<uint8_t> makePEF();
  void setStack();
  void setMemoryPlan();
  void checkMemory();
  std::vector<uint8_t> makeDebugFile();

  std::vector<InputCsect *> code, data, toc, bss;
  DenseMap<InputCsect *, InputCsect *> alias; // merged TOC entries
  std::vector<ImportSym *> glued;             // imports that need glue
  DenseMap<ImportSym *, uint32_t> glueAddr;   // in the code section
  DenseMap<ImportSym *, uint32_t> glueSlot;   // in the data section
  // Thunks: for each group of code, the targets (a csect and an offset, or an
  // import's glue) and the thunks' addresses.
  using Dest = std::tuple<const void *, uint32_t>;
  struct Group {
    uint32_t end = 0; // the first csect index after the group
    uint32_t base = 0;
    std::map<Dest, uint32_t> index;
    std::vector<std::pair<Target, uint32_t>> dests; // and the TOC slot
  };
  std::vector<Group> groups;
  DenseMap<const InputCsect *, uint32_t> groupOf;
  uint32_t destAddr(const Target &t) {
    return t.kind == Target::Import ? glueAddr.lookup(t.import)
                                    : t.csect->outAddr + t.offset;
  }
  static Dest destKey(const Target &t) {
    return t.kind == Target::Import ? Dest(t.import, 0)
                                    : Dest(t.csect, t.offset);
  }
  uint32_t tocBase = 0; // where r2 points, in the data section
  uint32_t tocBias = 0;
  uint32_t dataInit = 0; // size of the data that the file holds
  uint32_t dataSize = 0; // with the zeroed data
  std::vector<uint8_t> codeImg, dataImg;
  std::map<uint32_t, Fixup> fixups; // by offset in the data section
  DenseSet<Symbol *> undefined;     // already reported
};

std::string where(const InputCsect *c, uint32_t off = 0) {
  return (toString(c->file) + ": " + c->name + "+0x" + utohexstr(off)).str();
}

Target Writer::resolve(const ObjFile *f, uint32_t symIdx) {
  const SymRef &ref = f->syms[symIdx];
  Target t;
  if (!ref.sym) {
    // A csect or a label that only this object sees.
    if (!ref.csect) {
      error(toString(f) + ": reference to an absolute symbol");
      return t;
    }
    t.kind = Target::Csect;
    t.csect = ref.csect;
    t.offset = ref.value - ref.csect->oldAddr;
    return t;
  }
  Symbol *s = ref.sym;
  switch (s->kind) {
  case Symbol::Defined:
    t.kind = Target::Csect;
    t.csect = s->csect;
    t.offset = s->offset;
    break;
  case Symbol::Imported: {
    ImportRef r = ctx.imports.lookup(s);
    t.kind = Target::Import;
    t.import = r.sym;
    t.code = r.code;
    // Imports are numbered in the order in which the program uses them.
    if (r.sym->index < 0) {
      r.sym->index = ctx.used.size();
      ctx.used.push_back(r.sym);
    }
    break;
  }
  case Symbol::Absolute:
    error(toString(f) + ": reference to absolute symbol " + s->name);
    break;
  default:
    // A symbol that nothing defines is 0 when every reference to it is weak.
    if (s->referencedStrongly && undefined.insert(s).second) {
      Symbol *desc = s->name.starts_with(".")
                         ? xcoff::symtabFind(s->name.drop_front())
                         : nullptr;
      if (desc && desc->kind == Symbol::Defined)
        error(toString(f) + ": " + s->name + " has no code entry point");
      else
        error("undefined symbol: " + s->name + "\n>>> referenced by " +
              toString(f));
    }
    break;
  }
  return t;
}

// Decide which section each live csect goes to.
void Writer::layout() {
  auto classify = [&](InputCsect *c) {
    if (!c->live)
      return;
    if (c->symType == XTY_CM || c->smc == XMC_BS || c->smc == XMC_UC) {
      c->out = OutKind::Bss;
      bss.push_back(c);
      return;
    }
    switch (c->smc) {
    case XMC_TC0:
    case XMC_TC:
    case XMC_TD:
    case XMC_TE:
      c->out = OutKind::Toc;
      toc.push_back(c);
      return;
    case XMC_PR:
    case XMC_RO:
    case XMC_DB:
    case XMC_GL:
    case XMC_XO:
    case XMC_SV:
      if (c->out == OutKind::Text) {
        code.push_back(c);
        return;
      }
      break;
    default:
      break;
    }
    c->out = OutKind::Data;
    data.push_back(c);
  };
  // The tables first, their pieces together (Driver.cpp, makeTables).
  llvm::DenseSet<InputCsect *> parts(ctx.tableParts.begin(),
                                     ctx.tableParts.end());
  for (InputCsect *c : ctx.tableParts)
    classify(c);
  for (ObjFile *f : xcoff::ctx.objects)
    for (InputCsect *c : f->csects)
      if (!parts.count(c))
        classify(c);

  uint32_t pos = 0;
  for (InputCsect *c : data) {
    pos = alignTo(pos, 1u << c->alignLog2);
    c->outAddr = pos;
    pos += c->size;
  }
  pos = alignTo(pos, 4);
  tocBase = pos;

  mergeTOC();
  // The TOC anchors first: they are empty, and r2 points to them.
  llvm::stable_sort(toc, [](const InputCsect *a, const InputCsect *b) {
    return a->isTOCAnchor() && !b->isTOCAnchor();
  });
  // Entries of the large code model (XMC_TE) go last: their offsets have 32
  // bits, so they need not be near r2.
  auto far =
      std::stable_partition(toc.begin(), toc.end(), [](const InputCsect *c) {
        return c->smc != XMC_TE;
      });
  std::vector<InputCsect *> farToc(far, toc.end());
  for (InputCsect *c : ArrayRef<InputCsect *>(toc).drop_back(farToc.size())) {
    // Leave out the word that r2 points to (see the top of this file).
    if (!c->isTOCAnchor() && (pos == tocBase || pos == tocBase + tocReach))
      pos += 4;
    c->outAddr = pos;
    pos += c->size;
  }

  // Glue and its TOC slot, for each imported function that the code calls.
  auto scan = [&](InputCsect *c) {
    if (!c->live || alias.count(c))
      return;
    for (const xcoff::Reloc &r : c->relocs) {
      if (r.type != R_BR && r.type != R_RBR)
        continue;
      Target t = resolve(c->file, r.symIdx);
      if (t.kind == Target::Import && !glueSlot.count(t.import)) {
        glueSlot[t.import] = 0;
        glued.push_back(t.import);
      }
    }
  };
  for (ObjFile *f : xcoff::ctx.objects)
    for (InputCsect *c : f->csects)
      scan(c);
  llvm::sort(glued, [](const ImportSym *a, const ImportSym *b) {
    return a->index < b->index;
  });
  for (size_t i = 0; i < glued.size(); ++i) {
    glueSlot[glued[i]] = pos;
    pos += 4;
  }

  // The code: groups, each with its thunks after it, and the glue. A new thunk
  // moves the code after it, so repeat until no branch needs another one.
  uint32_t glueBase = 0;
  auto place = [&] {
    uint32_t p = 0, i = 0;
    for (Group &g : groups) {
      for (; i < g.end; ++i) {
        p = alignTo(p, 1u << code[i]->alignLog2);
        code[i]->outAddr = p;
        p += code[i]->size;
      }
      p = alignTo(p, 4);
      g.base = p;
      p += sizeof(thunk) * g.dests.size();
    }
    glueBase = p;
    for (size_t i = 0; i < glued.size(); ++i)
      glueAddr[glued[i]] = glueBase + sizeof(glue) * i;
  };
  uint32_t groupSize = 0;
  groups.emplace_back();
  for (size_t i = 0; i < code.size(); ++i) {
    if (groupSize > thunkGroup) {
      groups.emplace_back();
      groupSize = 0;
    }
    groupSize += code[i]->size + (1u << code[i]->alignLog2);
    groupOf[code[i]] = groups.size() - 1;
    groups.back().end = i + 1;
  }
  place();
  for (bool more = glueBase > (uint32_t)branchReach; more;) {
    more = false;
    for (InputCsect *c : code) {
      Group &g = groups[groupOf[c]];
      for (const xcoff::Reloc &r : c->relocs) {
        if (r.type != R_BR && r.type != R_RBR)
          continue;
        Target t = resolve(c->file, r.symIdx);
        if (t.kind == Target::Null ||
            (t.kind == Target::Csect && !isCode(t.csect)))
          continue;
        int64_t d =
            (int64_t)destAddr(t) - (c->outAddr + (r.vaddr - c->oldAddr));
        if (std::abs(d) < branchReach)
          continue;
        if (g.index.try_emplace(destKey(t), g.dests.size()).second) {
          g.dests.push_back({t, 0});
          more = true;
        }
      }
    }
    if (more)
      place();
  }
  uint32_t codeSize = glueBase + sizeof(glue) * glued.size();

  // The 16-bit TOC offsets are signed. When the TOC is larger than 32 KiB,
  // r2 points 32 KiB into it, so that the offsets reach 64 KiB of TOC.
  uint32_t tocSize = pos - tocBase;
  if (tocSize > 0x10000)
    error("the TOC is larger than 64 KiB (" + Twine(tocSize) + " bytes)");
  tocBias = tocSize > tocReach ? tocReach : 0;
  tocBase += tocBias;

  for (InputCsect *c : farToc) {
    c->outAddr = pos;
    pos += c->size;
  }
  for (Group &g : groups)
    for (auto &d : g.dests) {
      d.second = pos;
      pos += 4;
    }
  for (auto [c, first] : alias)
    c->outAddr = first->outAddr;

  dataInit = pos;
  for (InputCsect *c : bss) {
    pos = alignTo(pos, 1u << c->alignLog2);
    c->outAddr = pos;
    pos += c->size;
  }
  dataSize = alignTo(pos, 4);

  codeImg.assign(codeSize, 0);
  dataImg.assign(dataInit, 0);
}

// Each object has its own TOC entry for each symbol that it uses. Entries
// that hold the same word are merged into one, as the AIX binder does.
void Writer::mergeTOC() {
  // What the word is: the kind of target, the target, the offset in it and
  // the addend.
  using Key = std::tuple<int, const void *, uint32_t, uint32_t, bool>;
  std::map<Key, InputCsect *> firstOf;
  std::vector<InputCsect *> kept;
  for (InputCsect *c : toc) {
    bool plain = (c->smc == XMC_TC || c->smc == XMC_TE) && c->size == 4 &&
                 c->relocs.size() == 1 && c->relocs[0].type == R_POS &&
                 c->relocs[0].bitLength() == 32 &&
                 c->relocs[0].vaddr == c->oldAddr && c->data.size() == 4;
    if (!plain) {
      kept.push_back(c);
      continue;
    }
    const xcoff::Reloc &r = c->relocs[0];
    Target t = resolve(c->file, r.symIdx);
    uint32_t addend = read32be(c->data.data()) - c->file->syms[r.symIdx].value;
    Key key;
    if (t.kind == Target::Csect)
      key = {0, t.csect, t.offset, addend, c->smc == XMC_TE};
    else if (t.kind == Target::Import)
      key = {1, t.import, t.code, addend, c->smc == XMC_TE};
    else
      key = {2, nullptr, 0, addend, c->smc == XMC_TE};
    auto [it, inserted] = firstOf.try_emplace(key, c);
    if (inserted)
      kept.push_back(c);
    else
      alias[c] = it->second;
  }
  toc = std::move(kept);
}

uint8_t *Writer::at(const InputCsect *c, uint32_t off) {
  return (isCode(c) ? codeImg.data() : dataImg.data()) + c->outAddr + off;
}

void Writer::applyRelocs(InputCsect *c) {
  const ObjFile *f = c->file;
  // A word that is the difference of two symbols has an R_POS and an R_NEG
  // at the same address. It needs no loader relocation.
  DenseMap<uint32_t, uint32_t> negs;
  for (const xcoff::Reloc &r : c->relocs)
    if (r.type == R_NEG)
      negs[r.vaddr] = r.symIdx;

  // The offset of a target in its section. A reference to the TOC anchor
  // means where r2 points.
  auto address = [&](const Target &t) {
    return t.csect->outAddr + t.offset + (t.csect->isTOCAnchor() ? tocBias : 0);
  };

  for (const xcoff::Reloc &r : c->relocs) {
    uint32_t off = r.vaddr - c->oldAddr;
    uint8_t *p = at(c, off);
    unsigned bits = r.bitLength();
    Target t = resolve(f, r.symIdx);
    uint32_t symValue = f->syms[r.symIdx].value;

    if (r.type == R_NEG && bits == 32)
      continue; // with its R_POS

    if (r.type == R_POS && bits == 32 && negs.count(r.vaddr)) {
      Target n = resolve(f, negs[r.vaddr]);
      if (t.kind != Target::Csect || n.kind != Target::Csect) {
        error(where(c, off) + ": difference with a symbol that is not in " +
              "the program");
        continue;
      }
      if (isCode(t.csect) != isCode(n.csect)) {
        error(where(c, off) + ": difference of symbols in two sections");
        continue;
      }
      uint32_t addend =
          read32be(p) - (symValue - f->syms[negs[r.vaddr]].value);
      write32be(p, address(t) - address(n) + addend);
      continue;
    }

    if (t.kind == Target::Null) {
      if (r.type == R_POS && bits == 32 && !isCode(c)) {
        write32be(p, 0);
        continue;
      }
      // A call to an undefined weak function: the code tests the function's
      // address (a TOC word, 0 here) first, so the call never runs.
      if ((r.type == R_BR || r.type == R_RBR) && bits == 26)
        continue;
      error(where(c, off) + ": undefined weak symbol used here");
      continue;
    }

    switch (r.type) {
    case R_POS: {
      if (bits != 32)
        break;
      if (isCode(c)) {
        error(where(c, off) + ": absolute pointer in code");
        continue;
      }
      uint32_t slot = c->outAddr + off;
      if (t.kind == Target::Import) {
        if (t.code) {
          error(where(c, off) + ": pointer to the code of import " +
                t.import->name);
          continue;
        }
        fixups[slot] = {Fixup::Import, t.import};
        continue;
      }
      // The word holds S + A, with S the symbol's value in this object's
      // symbol table (also for a symbol it only refers to): keep A.
      write32be(p, address(t) + read32be(p) - symValue);
      fixups[slot] = {isCode(t.csect) ? Fixup::Code : Fixup::Data};
      continue;
    }
    case R_TOC:
    case R_TRL:
    case R_TRLA: {
      if (bits != 16)
        break;
      if (t.kind != Target::Csect || isCode(t.csect) ||
          t.csect->out == OutKind::Bss) {
        error(where(c, off) + ": TOC reference to a symbol outside the TOC");
        continue;
      }
      int64_t v = (int64_t)t.csect->outAddr + t.offset - tocBase;
      if (!isInt<16>(v)) {
        error(where(c, off) + ": TOC offset out of range");
        continue;
      }
      write16be(p, v);
      continue;
    }
    case R_TOCU:
    case R_TOCL: {
      if (bits != 16)
        break;
      if (t.kind != Target::Csect || isCode(t.csect) ||
          t.csect->out == OutKind::Bss) {
        error(where(c, off) + ": TOC reference to a symbol outside the TOC");
        continue;
      }
      int64_t v = (int64_t)t.csect->outAddr + t.offset - tocBase;
      write16be(p, r.type == R_TOCU ? (v + 0x8000) >> 16 : v);
      continue;
    }
    case R_BR:
    case R_RBR: {
      if (bits != 26)
        break;
      uint32_t dest;
      if (t.kind == Target::Import) {
        dest = glueAddr.lookup(t.import);
        // The instruction after the call restores r2, which the glue saved.
        if (off + 8 > c->size) {
          error(where(c, off) + ": call to import " + t.import->name +
                " has no nop after it");
          continue;
        }
        uint32_t next = read32be(p + 4);
        if (next == nop) {
          write32be(p + 4, restoreTOC);
        } else if (next != restoreTOC) {
          error(where(c, off) + ": call to import " + t.import->name +
                " has no nop after it");
          continue;
        }
      } else {
        if (!isCode(t.csect)) {
          error(where(c, off) + ": branch to data");
          continue;
        }
        dest = t.csect->outAddr + t.offset;
      }
      int64_t disp = (int64_t)dest - (c->outAddr + off);
      if (std::abs(disp) >= branchReach) {
        const Group &g = groups[groupOf.lookup(c)];
        auto it = g.index.find(destKey(t));
        if (it != g.index.end())
          disp =
              (int64_t)g.base + sizeof(thunk) * it->second - (c->outAddr + off);
      }
      if (!isInt<26>(disp)) {
        error(where(c, off) + ": branch out of range");
        continue;
      }
      write32be(p, (read32be(p) & 0xfc000003) | (disp & 0x03fffffc));
      continue;
    }
    default:
      break;
    }
    error(where(c, off) + ": unsupported relocation type 0x" +
          utohexstr(r.type) + " of " + Twine(bits) + " bits");
  }
}

// Encode the fixups as PEF relocation instructions. The loader keeps a
// position in the data section, which each instruction moves forward.
std::vector<uint16_t> Writer::relocInstructions() {
  std::vector<uint16_t> out;
  uint32_t pos = 0;
  for (auto it = fixups.begin(); it != fixups.end();) {
    uint32_t addr = it->first;
    const Fixup &fx = it->second;
    if (addr & 3) {
      error("unaligned pointer at data+0x" + utohexstr(addr));
      return out;
    }
    if (addr != pos) {
      uint32_t gap = addr - pos;
      if (gap <= 4096) {
        out.push_back(0x8000 | (gap - 1)); // RelocIncrPosition
      } else {
        if (addr >= 1u << 26) {
          error("the data section is too large");
          return out;
        }
        out.push_back(0xa000 | (addr >> 16)); // RelocSetPosition
        out.push_back(addr);
      }
      pos = addr;
    }
    if (fx.kind == Fixup::Import) {
      unsigned idx = fx.import->index;
      if (idx < 512) {
        out.push_back(0x6000 | idx); // RelocSmByImport
      } else {
        out.push_back(0xa400 | (idx >> 16)); // RelocLgByImport
        out.push_back(idx);
      }
      pos += 4;
      ++it;
      continue;
    }
    // A run of words that all get the address of the same section.
    unsigned n = 0;
    while (it != fixups.end() && n < 512 && it->first == addr + 4 * n &&
           it->second.kind == fx.kind) {
      ++n;
      ++it;
    }
    // RelocBySectC or RelocBySectD
    out.push_back((fx.kind == Fixup::Code ? 0x4000 : 0x4200) | (n - 1));
    pos += 4 * n;
  }
  return out;
}

// The hash word of an exported name: its length, and a hash of its letters.
static uint32_t exportHash(StringRef name) {
  int32_t h = 0;
  for (uint8_t c : name)
    h = ((int32_t)((uint32_t)h << 1) - (h >> 16)) ^ c;
  return (uint32_t)name.size() << 16 | ((h ^ (h >> 16)) & 0xffff);
}

std::vector<uint8_t> Writer::makeLoader() {
  // PEF wants the imported symbols grouped by library. Number them so.
  std::vector<StringRef> libs;
  for (ImportSym *s : ctx.used)
    if (!llvm::is_contained(libs, s->lib))
      libs.push_back(s->lib);
  std::vector<ImportSym *> syms;
  std::vector<uint32_t> firstOfLib;
  for (StringRef lib : libs) {
    firstOfLib.push_back(syms.size());
    for (ImportSym *s : ctx.used)
      if (s->lib == lib)
        syms.push_back(s);
  }
  firstOfLib.push_back(syms.size());
  for (size_t i = 0; i < syms.size(); ++i)
    syms[i]->index = i;

  std::string strings;
  auto addString = [&](StringRef s) {
    uint32_t off = strings.size();
    strings += s;
    strings.push_back('\0');
    return off;
  };
  std::vector<uint32_t> libNames;
  for (StringRef lib : libs)
    libNames.push_back(addString(lib));
  std::vector<uint32_t> symWords;
  for (ImportSym *s : syms) {
    uint32_t cls = s->func ? 2 : 1; // a descriptor (TVector), or data
    if (s->weak)
      cls |= 0x80;
    symWords.push_back(cls << 24 | addString(s->name));
  }

  StringMap<uint32_t> exportStrings;
  for (const std::string &name : ctx.arg.exportNames)
    exportStrings[name] = addString(name);

  std::vector<uint16_t> relocs = relocInstructions();

  uint32_t libsOff = 56;
  uint32_t symsOff = libsOff + 24 * libs.size();
  uint32_t relHdrOff = symsOff + 4 * syms.size();
  uint32_t relOff = relHdrOff + (relocs.empty() ? 0 : 12);
  uint32_t stringsOff = relOff + 2 * relocs.size();
  uint32_t hashOff = alignTo(stringsOff + strings.size(), 4);

  // The export hash table, the hash words and the exported symbols follow. A
  // program that exports nothing has one empty hash bucket.
  struct Export {
    uint32_t hash, bucket, nameOff;
    uint8_t cls;
    uint32_t value;
    uint16_t section;
  };
  std::vector<Export> exports;
  uint32_t power = 0;
  while (power < 16 && (ctx.arg.exportNames.size() >> power) > 4)
    ++power;
  for (const std::string &name : ctx.arg.exportNames) {
    Symbol *s = xcoff::symtabFind(name);
    uint32_t h = exportHash(name);
    exports.push_back(
        {h, (h ^ (h >> power)) & ((1u << power) - 1), exportStrings[name],
         (uint8_t)(isCode(s->csect)                 ? 0
                   : s->csect->smc == XCOFF::XMC_DS ? 2
                                                    : 1),
         s->csect->outAddr + s->offset, (uint16_t)(isCode(s->csect) ? 0 : 1)});
  }
  llvm::stable_sort(exports, [](const Export &a, const Export &b) {
    return a.bucket < b.bucket;
  });
  uint32_t keysOff = hashOff + (4u << power);
  uint32_t expOff = keysOff + 4 * exports.size();

  std::vector<uint8_t> l(expOff + 10 * exports.size());
  uint8_t *p = l.data();
  if (ctx.arg.entry.empty()) {
    write32be(p + 0, -1); // no main symbol
  } else {
    Symbol *entry = xcoff::symtabFind(ctx.arg.entry);
    write32be(p + 0, 1); // the main symbol is in the data section
    write32be(p + 4, entry->csect->outAddr + entry->offset);
  }
  write32be(p + 8, -1); // no initialization function
  write32be(p + 16, -1); // no termination function
  write32be(p + 24, libs.size());
  write32be(p + 28, syms.size());
  write32be(p + 32, relocs.empty() ? 0 : 1);
  write32be(p + 36, relOff);
  write32be(p + 40, stringsOff);
  write32be(p + 44, hashOff);
  write32be(p + 48, power);
  write32be(p + 52, exports.size());
  for (uint32_t b = 0, i = 0; b < (1u << power); ++b) {
    uint32_t first = i;
    while (i < exports.size() && exports[i].bucket == b)
      ++i;
    write32be(p + hashOff + 4 * b,
              (i - first) << 18 | (i == first ? 0 : first));
  }
  for (size_t i = 0; i < exports.size(); ++i) {
    const Export &e = exports[i];
    write32be(p + keysOff + 4 * i, e.hash);
    uint8_t *q = p + expOff + 10 * i;
    write32be(q, (uint32_t)e.cls << 24 | e.nameOff);
    write32be(q + 4, e.value);
    write16be(q + 8, e.section);
  }
  for (size_t i = 0; i < libs.size(); ++i) {
    uint8_t *e = p + libsOff + 24 * i;
    write32be(e + 0, libNames[i]);
    write32be(e + 12, firstOfLib[i + 1] - firstOfLib[i]);
    write32be(e + 16, firstOfLib[i]);
    e[20] = syms[firstOfLib[i]]->weak ? 0x40 : 0;
  }
  for (size_t i = 0; i < syms.size(); ++i)
    write32be(p + symsOff + 4 * i, symWords[i]);
  if (!relocs.empty()) {
    write16be(p + relHdrOff, 1); // the data section
    write32be(p + relHdrOff + 4, relocs.size());
    write32be(p + relHdrOff + 8, 0);
    for (size_t i = 0; i < relocs.size(); ++i)
      write16be(p + relOff + 2 * i, relocs[i]);
  }
  memcpy(p + stringsOff, strings.data(), strings.size());
  return l;
}

std::vector<uint8_t> Writer::makePEF() {
  std::vector<uint8_t> loader = makeLoader();
  struct Section {
    ArrayRef<uint8_t> body;
    uint32_t total;
    uint8_t kind, share;
  };
  Section sections[] = {
      {codeImg, (uint32_t)codeImg.size(), 0, 4}, // code, shared globally
      {dataImg, dataSize, 1, 1},                 // data, one per process
      {loader, (uint32_t)loader.size(), 4, 4},
  };
  std::vector<uint8_t> out(40 + 28 * std::size(sections));
  memcpy(&out[0], "Joy!peffpwpc", 12);
  write32be(&out[12], 1); // format version
  write16be(&out[32], std::size(sections));
  write16be(&out[34], 2); // sections that the loader instantiates
  for (size_t i = 0; i < std::size(sections); ++i) {
    const Section &s = sections[i];
    out.resize(alignTo(out.size(), 16));
    uint32_t off = out.size();
    out.insert(out.end(), s.body.begin(), s.body.end());
    uint8_t *h = &out[40 + 28 * i];
    write32be(h + 0, -1); // no name
    write32be(h + 8, s.total);
    write32be(h + 12, s.body.size()); // unpacked size
    write32be(h + 16, s.body.size()); // size in the container
    write32be(h + 20, off);
    h[24] = s.kind;
    h[25] = s.share;
    h[26] = 4; // aligned to 16 bytes
  }
  return out;
}

// Write --stack and --stack-paint into the C library's __mac_stack_config
// (magic 'STAK', size, flags), from which its start-up makes the stack.
void Writer::setStack() {
  constexpr uint32_t magic = 0x5354414b;
  Symbol *s = xcoff::symtabFind("__mac_stack_config");
  if (!s || s->kind != Symbol::Defined || !s->csect->live ||
      isCode(s->csect) || s->csect->out == OutKind::Bss) {
    if (ctx.arg.stackPaint)
      error("--stack-paint needs the C library (its __mac_stack_config)");
    return;
  }
  uint32_t at = s->csect->outAddr + s->offset;
  if (at + 12 > dataImg.size() || read32be(&dataImg[at]) != magic) {
    error("__mac_stack_config does not start with its magic number");
    return;
  }
  write32be(&dataImg[at + 4], ctx.arg.stack);
  write32be(&dataImg[at + 8], ctx.arg.stackPaint ? 1 : 0);
}

// The bytes that a defined symbol's object takes: to the end of its csect
// or, when other symbols of the object file are defined further on in the
// same csect (an object without -fdata-sections), to the next of them.
// XCOFF gives a label no size of its own.
static uint32_t objectSize(const Symbol *s) {
  const InputCsect *c = s->csect;
  uint32_t end = c->size;
  if (c->file)
    for (const xcoff::SymRef &r : c->file->syms)
      if (r.csect == c && r.valid && !r.absolute && r.value > c->oldAddr) {
        uint32_t off = r.value - c->oldAddr;
        if (off > s->offset && off < end)
          end = off;
      }
  return end > s->offset ? end - s->offset : 0;
}

// Resolve the C library's memory plan (its __mac_memory_config, in the data
// or, defined read-only, in the code), write it back, and take the SIZE
// resource's partition from it. A program without the structure keeps the
// partition that --size and --min-size give. What the program takes of the
// partition is its data section: the code is loaded outside it.
void Writer::setMemoryPlan() {
  Symbol *s = xcoff::symtabFind(memoryConfigName);
  if (!s || s->kind != Symbol::Defined || !s->csect || !s->csect->live ||
      s->csect->out == OutKind::Bss || s->csect->out == OutKind::Discard)
    return;
  bool threads = false;
  for (StringRef name : {"pthread_create", ".pthread_create"}) {
    Symbol *t = xcoff::symtabFind(name);
    threads |= t && t->kind == Symbol::Defined && t->csect && t->csect->live;
  }
  std::vector<uint8_t> &img = isCode(s->csect) ? codeImg : dataImg;
  uint32_t at = s->csect->outAddr + s->offset;
  MutableArrayRef<uint8_t> config;
  if (at <= img.size())
    config = MutableArrayRef<uint8_t>(img).drop_front(at).take_front(
        objectSize(s));
  Config &c = ctx.arg;
  applyMemoryPlan(MemCpu::PPC, config, c.memory, dataSize, c.stack, threads,
                  c.sizeGiven, c.sizeKB, c.minSizeKB);
}

// Stop when the partition options cannot work, or when the minimum partition
// cannot hold the data section, the stack and the least heap. The code is
// loaded outside the partition.
void Writer::checkMemory() {
  const Config &c = ctx.arg;
  if (c.sizeKB == 0) {
    error("--size 0: the partition must be at least 1 KiB");
    return;
  }
  if (c.minSizeKB && (*c.minSizeKB == 0 || *c.minSizeKB > c.sizeKB)) {
    error("--min-size " + Twine(*c.minSizeKB) +
          ": the minimum partition must be from 1 to --size (" +
          Twine(c.sizeKB) + ") KiB");
    return;
  }
  uint32_t least = c.minSizeKB.value_or(c.sizeKB);
  uint64_t need = (uint64_t)dataSize + c.stack + minHeap;
  if (need <= (uint64_t)least * 1024)
    return;
  error("a partition of " + Twine(least) +
        " KiB cannot hold the program's data section (" + Twine(dataSize) +
        " bytes), " +
        (c.stack ? "the stack (" + Twine(c.stack) + " bytes) and " : Twine()) +
        Twine(minHeap / 1024) +
        " KiB of heap: give --size (and --min-size) of at least " +
        Twine((need + 1023) / 1024) + " KiB" +
        (c.stack ? ", or a smaller --stack" : ""));
}

// The addresses that the debug file gives the two PEF sections. They are
// AIX's, and are not 0 so that an address of 0 in the DWARF means "removed".
// A debugger moves each section to where the Code Fragment Manager put it.
constexpr uint32_t debugTextBase = 0x10000000;
constexpr uint32_t debugDataBase = 0x20000000;

// Make the debug file: an XCOFF file that holds
//
//   .text    the code section, at debugTextBase
//   .data    the data section's initialized part, at debugDataBase
//   .bss     its zeroed part, right after .data
//   .dw*     the DWARF sections of every object that has live csects, one
//            object's after another's, with their relocations applied
//
// and a symbol table: a csect symbol for each csect and each glue stub, and
// a label for each global name inside a csect.
//
// An address in the DWARF of a csect that was removed becomes 0, or 1 in the
// range and location lists, where a pair of zeros ends a list.
std::vector<uint8_t> Writer::makeDebugFile() {
  auto debugAddr = [&](const InputCsect *c, uint32_t off) {
    return (isCode(c) ? debugTextBase : debugDataBase) + c->outAddr + off;
  };

  // Link the DWARF sections.
  struct Dwarf {
    uint32_t subtype;
    StringRef name;
    std::vector<uint8_t> body;
  };
  std::vector<Dwarf> dwarf;
  bool warned = false;
  for (ObjFile *f : xcoff::ctx.objects) {
    if (f->debugSections.empty() ||
        llvm::none_of(f->csects, [](InputCsect *c) { return c->live; }))
      continue;
    // Where each of the object's sections goes: the output section, and the
    // offset in it.
    std::vector<std::pair<size_t, uint32_t>> place;
    for (const xcoff::DebugSection &d : f->debugSections) {
      size_t i = 0;
      while (i < dwarf.size() && dwarf[i].subtype != d.subtype)
        ++i;
      if (i == dwarf.size())
        dwarf.push_back({d.subtype, d.name, {}});
      place.push_back({i, (uint32_t)dwarf[i].body.size()});
      dwarf[i].body.insert(dwarf[i].body.end(), d.data.begin(), d.data.end());
    }
    for (size_t di = 0; di < f->debugSections.size(); ++di) {
      const xcoff::DebugSection &d = f->debugSections[di];
      Dwarf &out = dwarf[place[di].first];
      uint32_t tombstone =
          d.subtype == SSUBTYP_DWRNGES || d.subtype == SSUBTYP_DWLOC ? 1 : 0;
      for (const xcoff::Reloc &r : d.relocs) {
        if (r.type != R_POS || r.bitLength() != 32 ||
            (uint64_t)r.vaddr + 4 > d.data.size() ||
            r.symIdx >= f->syms.size()) {
          if (!warned)
            warn(toString(f) + ": " + d.name + "+0x" + utohexstr(r.vaddr) +
                 ": unsupported relocation in debug information");
          warned = true;
          continue;
        }
        uint8_t *p = &out.body[place[di].second + r.vaddr];
        const SymRef &ref = f->syms[r.symIdx];
        if (ref.dwarf >= 0) {
          // An offset in one of the object's own DWARF sections.
          write32be(p, read32be(p) + place[ref.dwarf].second);
          continue;
        }
        const InputCsect *c = nullptr;
        uint32_t off = 0;
        if (ref.sym) {
          if (ref.sym->kind == Symbol::Defined) {
            c = ref.sym->csect;
            off = ref.sym->offset;
          }
        } else if (ref.csect) {
          c = ref.csect;
          off = ref.value - c->oldAddr;
        }
        if (!c || !c->live || c->out == OutKind::Discard)
          write32be(p, tombstone);
        else
          write32be(p, debugAddr(c, off) + read32be(p) - ref.value);
      }
    }
  }

  // The symbols.
  struct Sym {
    StringRef name;
    uint32_t value;
    int16_t section;
    uint8_t storage;
    uint8_t type; // XTY_* and the alignment
    uint8_t smc;
    uint32_t length; // of a csect; for a label, the index of its csect
  };
  constexpr int16_t snText = 1, snData = 2, snBss = 3;
  std::vector<Sym> syms;
  DenseMap<const InputCsect *, uint32_t> csectSym;
  std::optional<uint32_t> anchorSym;
  for (const std::vector<InputCsect *> *list : {&code, &data, &toc, &bss}) {
    for (const InputCsect *c : *list) {
      // Every object has a TOC anchor, and all are at one address: a file
      // has one.
      if (c->isTOCAnchor() && anchorSym) {
        csectSym[c] = *anchorSym;
        continue;
      }
      if (c->isTOCAnchor())
        anchorSym = syms.size();
      csectSym[c] = syms.size();
      int16_t sn =
          isCode(c) ? snText : c->out == OutKind::Bss ? snBss : snData;
      uint8_t type = c->out == OutKind::Bss ? XTY_CM : XTY_SD;
      // The anchor's value is what r2 holds.
      uint32_t value = debugAddr(c, 0) + (c->isTOCAnchor() ? tocBias : 0);
      syms.push_back({c->name, value, sn, C_HIDEXT,
                      (uint8_t)(c->alignLog2 << 3 | type), c->smc, c->size});
    }
  }
  std::vector<std::string> glueNames;
  glueNames.reserve(glued.size());
  for (ImportSym *s : glued) {
    glueNames.push_back("." + s->name);
    syms.push_back({glueNames.back(), debugTextBase + glueAddr[s], snText,
                    C_HIDEXT, 2 << 3 | XTY_SD, XMC_GL, sizeof(glue)});
  }
  std::vector<const Symbol *> globals;
  for (const auto &e : xcoff::ctx.symtab)
    if (e.second->kind == Symbol::Defined && csectSym.count(e.second->csect))
      globals.push_back(e.second);
  llvm::sort(globals, [](const Symbol *a, const Symbol *b) {
    return a->name < b->name;
  });
  for (const Symbol *s : globals) {
    uint32_t owner = csectSym[s->csect];
    if (s->offset == 0 && s->name == s->csect->name) {
      syms[owner].storage = C_EXT;
      continue;
    }
    // A csect symbol takes two entries of the symbol table.
    syms.push_back({s->name, debugAddr(s->csect, s->offset),
                    syms[owner].section, C_EXT, XTY_LD, s->csect->smc,
                    2 * owner});
  }

  // Lay the file out.
  struct Section {
    StringRef name;
    uint32_t addr, size, flags;
    ArrayRef<uint8_t> body;
  };
  std::vector<Section> sections = {
      {".text", debugTextBase, (uint32_t)codeImg.size(), STYP_TEXT, codeImg},
      {".data", debugDataBase, dataInit, STYP_DATA, dataImg},
      {".bss", debugDataBase + dataInit, dataSize - dataInit, STYP_BSS, {}},
  };
  for (const Dwarf &d : dwarf)
    sections.push_back({d.name, 0, (uint32_t)d.body.size(),
                        STYP_DWARF | d.subtype, d.body});

  constexpr uint32_t fileHeaderSize = 20, sectionHeaderSize = 40;
  uint64_t pos = fileHeaderSize + sectionHeaderSize * sections.size();
  std::vector<uint32_t> offsets;
  for (const Section &s : sections) {
    pos = alignTo(pos, 4);
    offsets.push_back(s.body.empty() ? 0 : pos);
    pos += s.body.size();
  }
  uint64_t symOff = alignTo(pos, 2);
  uint64_t stringsOff = symOff + 2 * SymbolTableEntrySize * syms.size();
  std::string strings(4, '\0');
  std::vector<uint32_t> nameOff;
  for (const Sym &s : syms) {
    nameOff.push_back(s.name.size() > NameSize ? strings.size() : 0);
    if (s.name.size() > NameSize) {
      strings += s.name;
      strings.push_back('\0');
    }
  }
  if (stringsOff + strings.size() > UINT32_MAX) {
    error("the debug file would be larger than 4 GiB");
    return {};
  }
  write32be(&strings[0], strings.size());

  std::vector<uint8_t> out(stringsOff + strings.size());
  uint8_t *p = out.data();
  write16be(p + 0, XCOFF32);
  write16be(p + 2, sections.size());
  write32be(p + 8, symOff);
  write32be(p + 12, 2 * syms.size());
  for (size_t i = 0; i < sections.size(); ++i) {
    const Section &s = sections[i];
    uint8_t *h = p + fileHeaderSize + sectionHeaderSize * i;
    memcpy(h, s.name.data(), std::min<size_t>(s.name.size(), NameSize));
    write32be(h + 8, s.addr);
    write32be(h + 12, s.addr);
    write32be(h + 16, s.size);
    write32be(h + 20, offsets[i]);
    write32be(h + 36, s.flags);
    if (!s.body.empty())
      memcpy(p + offsets[i], s.body.data(), s.body.size());
  }
  for (size_t i = 0; i < syms.size(); ++i) {
    const Sym &s = syms[i];
    uint8_t *e = p + symOff + 2 * SymbolTableEntrySize * i;
    if (s.name.size() > NameSize)
      write32be(e + 4, nameOff[i]);
    else
      memcpy(e, s.name.data(), s.name.size());
    write32be(e + 8, s.value);
    write16be(e + 12, s.section);
    e[16] = s.storage;
    e[17] = 1; // one auxiliary entry: the csect's
    uint8_t *aux = e + SymbolTableEntrySize;
    write32be(aux + 0, s.length);
    aux[10] = s.type;
    aux[11] = s.smc;
  }
  memcpy(p + stringsOff, strings.data(), strings.size());
  return out;
}

void writeFile(StringRef path, ArrayRef<uint8_t> bytes) {
  Expected<std::unique_ptr<FileOutputBuffer>> bufOr =
      FileOutputBuffer::create(path, bytes.size());
  if (!bufOr) {
    error("cannot open " + path + ": " + toString(bufOr.takeError()));
    return;
  }
  memcpy((*bufOr)->getBufferStart(), bytes.data(), bytes.size());
  if (Error e = (*bufOr)->commit())
    error("cannot write " + path + ": " + toString(std::move(e)));
}

void Writer::run() {
  layout();
  if (errorCount())
    return;

  for (std::vector<InputCsect *> *list : {&code, &data, &toc})
    for (InputCsect *c : *list)
      if (!c->data.empty())
        memcpy(at(c, 0), c->data.data(), c->size);

  // The linker's entries of the constructor and destructor tables:
  // pointers to descriptors.
  for (InputCsect *c : ctx.tableParts) {
    uint32_t slot = c->outAddr;
    for (Symbol *s : ctx.tableSlots.lookup(c)) {
      write32be(&dataImg[slot], s->csect->outAddr + s->offset);
      fixups[slot] = {Fixup::Data};
      slot += 4;
    }
  }

  // The thunks, and the words that hold their targets.
  for (const Group &g : groups)
    for (size_t n = 0; n < g.dests.size(); ++n) {
      uint32_t slot = g.dests[n].second, v = slot - tocBase;
      uint8_t *p = codeImg.data() + g.base + sizeof(thunk) * n;
      write32be(p, thunk[0] | ((v + 0x8000) >> 16 & 0xffff));
      write32be(p + 4, thunk[1] | (v & 0xffff));
      write32be(p + 8, thunk[2]);
      write32be(p + 12, thunk[3]);
      write32be(dataImg.data() + slot, destAddr(g.dests[n].first));
      fixups[slot] = {Fixup::Code};
    }
  for (ImportSym *s : glued) {
    uint32_t slot = glueSlot[s];
    fixups[slot] = {Fixup::Import, s};
    uint8_t *g = &codeImg[glueAddr[s]];
    for (size_t i = 0; i < std::size(glue); ++i)
      write32be(g + 4 * i, glue[i]);
    write16be(g + 2, slot - tocBase);
  }

  // In link order: it is the order in which the imports are numbered.
  for (ObjFile *f : xcoff::ctx.objects)
    for (InputCsect *c : f->csects)
      if (c->live && c->out != OutKind::Bss && !alias.count(c))
        applyRelocs(c);
  if (errorCount())
    return;
  setStack();
  if (errorCount())
    return;
  setMemoryPlan();
  if (errorCount())
    return;
  if (!ctx.arg.shared)
    checkMemory();
  if (errorCount())
    return;

  std::vector<uint8_t> pef = makePEF();
  if (errorCount())
    return;

  const Config &c = ctx.arg;
  if (!c.pefFile.empty())
    writeFile(c.pefFile, pef);
  // A library is a bare PEF container: it has no partition of its own.
  if (c.shared && !c.outputFile.empty()) {
    writeFile(c.outputFile, pef);
  } else if (!c.outputFile.empty()) {
    std::string name = c.name;
    if (name.empty())
      name = sys::path::stem(c.outputFile).str();
    Resource resources[] = {
        {"cfrg", 0,
         makeCfrg(c.fragmentName.empty() ? name : c.fragmentName, c.stack)},
        {"SIZE", -1,
         makeSize(c.sizeKB, c.minSizeKB.value_or(c.sizeKB), c.backgroundOnly)},
    };
    writeFile(c.outputFile,
              makeMacBinary(name, c.type, c.creator, pef,
                            makeResourceFork(resources)));
  }

  if (!c.debugFile.empty()) {
    std::vector<uint8_t> debug = makeDebugFile();
    if (errorCount())
      return;
    writeFile(c.debugFile, debug);
  }

  if (!c.mapFile.empty()) {
    std::error_code ec;
    raw_fd_ostream os(c.mapFile, ec);
    if (ec) {
      error("cannot open " + c.mapFile + ": " + ec.message());
      return;
    }
    auto list = [&](StringRef section, const std::vector<InputCsect *> &v) {
      for (InputCsect *cs : v)
        os << section << ' ' << format_hex_no_prefix(cs->outAddr, 8) << ' '
           << format_hex_no_prefix(cs->size, 8) << ' ' << cs->name << ' '
           << toString(cs->file) << '\n';
    };
    list("code", code);
    list("data", data);
    list("toc", toc);
    list("bss", bss);
    for (ImportSym *s : glued)
      os << "glue " << format_hex_no_prefix(glueAddr[s], 8) << ' '
         << format_hex_no_prefix(sizeof(glue), 8) << ' ' << s->name << ' '
         << s->lib << '\n';
  }

  if (c.verbose) {
    std::vector<StringRef> libs;
    for (ImportSym *s : ctx.used)
      if (!llvm::is_contained(libs, s->lib))
        libs.push_back(s->lib);
    message("code " + Twine(codeImg.size()) + ", data " + Twine(dataSize) +
            ", " + Twine(ctx.used.size()) + " imports from " +
            (libs.empty() ? "nothing" : join(libs, ", ")));
  }
}
} // namespace

void writeResult() { Writer().run(); }
} // namespace lld::pef
