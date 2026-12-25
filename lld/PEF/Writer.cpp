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
#include "lld/Common/Args.h"
#include "lld/Common/CommonLinkerContext.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/CachedHashString.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/GlobPattern.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <deque>
#include <map>
#include <optional>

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

// --segment-size: the code that need not be resident is cut into segments, each
// a PEF container of its own after the program's in the data fork, which the C
// library (segment.c) has the Code Fragment Manager prepare when the program
// first calls into it.
//
// A segment has code only. Its functions use the program's data and TOC, so a
// call into a segment is a thunk, which loads the function's address from a
// word of the data section (its slot: the first word of its descriptor, or a
// word of its own) and jumps there. While the segment is not in memory, the
// slot holds the address of the function's stub, in the resident code:
constexpr uint32_t stub[] = {
    0x3d820000, // addis r12, r2, slot@u
    0x398c0000, // addi  r12, r12, slot@l
    0x38000000, // li    r0, segment
    0x48000000, // b     __mac_segment_fault
};
// which loads the segment, writes the real addresses into the slots, and jumps
// through this one. A function pointer is the address of a descriptor, so it
// stays the same whether the segment is in memory or not.
//
// A segment starts with a header of 4 words: 'SEGT', how many slots belong to
// functions, how many to other things (jump tables), and where the table of
// slots is. The table has two words for each slot, its offset in the data
// section and the target's in the segment. The stubs of the functions are in
// the order of the table.
constexpr uint32_t segmentMagic = 0x53454754;
constexpr uint32_t segmentHeader = 16;
// The words of the C library's struct for one segment (segment.c): the
// container's place in the data fork and its size, the first stub, and three
// words that the library uses.
constexpr uint32_t segmentEntry = 24;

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

// A file to write, in pieces: a program can have hundreds of megabytes, which
// should not be in memory twice. A piece belongs to someone else, unless it
// is moved in.
struct Pieces {
  std::vector<ArrayRef<uint8_t>> list;
  std::deque<std::vector<uint8_t>> owned;
  uint64_t size = 0;

  void add(ArrayRef<uint8_t> piece) {
    list.push_back(piece);
    size += piece.size();
  }
  void add(std::vector<uint8_t> &&piece) {
    owned.push_back(std::move(piece));
    add(ArrayRef<uint8_t>(owned.back()));
  }
  void align(uint64_t to) {
    add(std::vector<uint8_t>(alignTo(size, to) - size));
  }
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
  void copyContents();
  void makePEF(Pieces &pef);
  void setStack();
  void setMemoryPlan();
  void checkMemory();
  std::vector<uint8_t> makeDebugFile();

  std::vector<InputCsect *> code, data, toc, bss;
  DenseMap<InputCsect *, InputCsect *> alias; // merged TOC entries
  DenseMap<const ObjFile *, uint32_t> anchors; // each object's TOC address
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

  // A segment: its code, its thunks, and the slots of what it holds.
  struct Segment {
    std::vector<InputCsect *> code;
    Group group;
    struct Slot {
      uint32_t data; // offset in the data section
      Dest dest;
    };
    std::vector<Slot> funcs, others;
    uint32_t stubs = 0; // the first stub, in the resident code
    uint32_t table = 0; // offset of the table of slots
    uint32_t size = 0;
    uint32_t fileOffset = 0, fileSize = 0;
    std::vector<uint8_t> img;
  };
  std::vector<Segment> segments;
  // The segment of a csect, counted from 1. What is not here is resident.
  DenseMap<const InputCsect *, uint32_t> segmentOf;
  std::map<Dest, uint32_t> slotOf; // the slot that thunks to a function load
  std::map<Dest, uint32_t> stubOf; // the stub of a function in a segment
  uint32_t segmentTable = 0;       // in the data section
  uint32_t ownSlots = 0;           // where the slots outside descriptors start
  uint32_t segOf(const InputCsect *c) const { return segmentOf.lookup(c); }
  uint32_t segOf(const Target &t) const {
    return t.kind == Target::Csect ? segOf(t.csect) : 0;
  }
  Group &groupFor(const InputCsect *c) {
    uint32_t s = segOf(c);
    return s ? segments[s - 1].group : groups[groupOf.lookup(c)];
  }
  void assignSegments();
  void placeSegments(uint64_t &pos);
  void writeSegments();
  void addSegments(Pieces &pef);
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
    // A symbol that nothing defines is 0 where the reference to it is weak.
    // Another object can have a strong one, in code that was removed.
    if (!ref.weak && undefined.insert(s).second) {
      Symbol *desc = s->name.starts_with(".")
                         ? xcoff::symtabFind(s->name.drop_front())
                         : nullptr;
      if (desc && desc->kind == Symbol::Defined)
        error(toString(f) + ": " + s->name + " has no code entry point");
      else
        error("undefined symbol: " + s->name + "\n>>> referenced by " +
              toString(f) +
              (ctx.arg.importFiles.empty()
                   ? "\n>>> no import index was read: a function of Mac OS "
                     "needs --imports"
                   : ""));
    }
    break;
  }
  return t;
}

// Decide which section each live csect goes to.
void Writer::layout() {
  // The loader aligns a section to 16 bytes, whatever its header asks for.
  bool warned = false;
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
  auto checkAlign = [&](const InputCsect *c) {
    if (c->alignLog2 <= 4 || warned)
      return;
    warned = true;
    warn(where(c) + ": needs an alignment of " + Twine(1ull << c->alignLog2) +
         " bytes, but Mac OS aligns the data section to 16 only");
  };
  // The tables first, their pieces together (Driver.cpp, makeTables).
  llvm::DenseSet<InputCsect *> parts(ctx.tableParts.begin(),
                                     ctx.tableParts.end());
  for (InputCsect *c : ctx.tableParts)
    classify(c);
  for (ObjFile *f : xcoff::ctx.objects) {
    for (InputCsect *c : f->csects) {
      if (!parts.count(c))
        classify(c);
      if (c->isTOCAnchor())
        anchors[f] = c->oldAddr;
    }
  }

  if (ctx.arg.segmentSize)
    assignSegments();

  // Give c the next address. Positions have 64 bits, to find a section that is
  // too large before anything is written.
  uint64_t pos = 0;
  auto put = [&](InputCsect *c) {
    pos = alignTo(pos, 1ull << c->alignLog2);
    c->outAddr = pos;
    pos += c->size;
  };
  auto tooLarge = [&](StringRef section) {
    if (pos <= 0x7fffffff)
      return false;
    error("the " + section + " section is too large (" + Twine(pos) +
          " bytes)");
    return true;
  };
  for (InputCsect *c : code)
    put(c);
  if (tooLarge("code"))
    return;
  pos = 0;

  for (InputCsect *c : data) {
    checkAlign(c);
    put(c);
  }
  if (tooLarge("data"))
    return;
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
    checkAlign(c);
    if (!c->isTOCAnchor())
      pos = alignTo(pos, 1ull << c->alignLog2);
    // Leave out the word that r2 points to (see the top of this file).
    if (!c->isTOCAnchor() && (pos == tocBase || pos == tocBase + tocReach))
      pos = alignTo(pos + 4, 1ull << c->alignLog2);
    c->outAddr = pos;
    pos += c->size;
  }
  pos = alignTo(pos, 4);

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
  for (bool more = glueBase > (uint32_t)branchReach || !segments.empty();
       more;) {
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
        if (std::abs(d) < branchReach && !segOf(t))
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
  // The thunks of the segments, for every call that leaves one.
  for (Segment &seg : segments)
    for (InputCsect *c : seg.code)
      for (const xcoff::Reloc &r : c->relocs) {
        if (r.type != R_BR && r.type != R_RBR)
          continue;
        Target t = resolve(c->file, r.symIdx);
        if (t.kind == Target::Null ||
            (t.kind == Target::Csect && !isCode(t.csect)) ||
            (t.kind == Target::Csect && segOf(t) == segOf(c) &&
             !ctx.arg.segmentTrace))
          continue;
        if (seg.group.index.try_emplace(destKey(t), seg.group.dests.size())
                .second)
          seg.group.dests.push_back({t, 0});
      }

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
  if (segments.empty()) {
    for (Group &g : groups)
      for (auto &d : g.dests) {
        d.second = pos;
        pos += 4;
      }
  } else {
    placeSegments(pos);
    for (Segment &seg : segments) {
      seg.stubs = codeSize;
      for (Segment::Slot &slot : seg.funcs) {
        stubOf.try_emplace(slot.dest, codeSize);
        codeSize += sizeof(stub);
      }
    }
  }
  for (auto [c, first] : alias)
    c->outAddr = first->outAddr;

  if (tooLarge("data"))
    return;
  dataInit = pos;
  for (InputCsect *c : bss) {
    checkAlign(c);
    put(c);
  }
  if (tooLarge("data"))
    return;
  dataSize = alignTo(pos, 4);

  codeImg.assign(codeSize, 0);
  dataImg.assign(dataInit, 0);
}

// Choose the code that stays in memory, and pack the rest into segments.
//
// Resident is: what the routine that loads a segment uses; the C library and
// the compiler's runtime (also interrupt-level code calls them); what
// --resident names; read-only data; and a function that something other than a
// descriptor or a branch refers to. The rest goes into segments in link order,
// which keeps the functions of an object, and the objects of a library,
// together, or in the order that --segment-order gives. That order matters: a
// program uses a part of nearly every object, so in link order most segments
// are needed soon. A program linked with --segment-trace, in which every call
// goes through a slot, writes the functions that it uses in the order of their
// first call.
void Writer::assignSegments() {
  DenseSet<const InputCsect *> resident;
  std::vector<GlobPattern> globs;
  std::vector<std::string> patterns = {"*libc.a*",
                                       "*libmacos.a*",
                                       "*libmacrt.a*",
                                       "*libunwind*",
                                       "*libmacconsole.a*",
                                       "*libmactask.a*",
                                       "*libcompiler_builtins*"};
  llvm::append_range(patterns, ctx.arg.residentGlobs);
  for (const std::string &g : patterns) {
    Expected<GlobPattern> pat = GlobPattern::create(saver().save(g));
    if (!pat) {
      error("--resident " + g + ": " + toString(pat.takeError()));
      return;
    }
    globs.push_back(std::move(*pat));
  }
  auto matches = [&](StringRef name) {
    return llvm::any_of(globs,
                        [&](const GlobPattern &g) { return g.match(name); });
  };
  DenseMap<const ObjFile *, bool> fileResident;
  for (InputCsect *c : code) {
    if (!c->file) {
      resident.insert(c);
      continue;
    }
    auto [it, isNew] = fileResident.try_emplace(c->file, false);
    if (isNew)
      it->second = matches(c->file->archiveName) || matches(toString(c->file));
    if (it->second || matches(c->name))
      resident.insert(c);
  }

  // What the loading of a segment reaches.
  std::vector<const InputCsect *> work;
  DenseSet<const InputCsect *> seen;
  auto reach = [&](const InputCsect *c) {
    if (c && c->live && seen.insert(c).second)
      work.push_back(c);
  };
  reach(xcoff::symtabFind(segmentFaultName)->csect);
  if (!ctx.arg.entry.empty()) {
    // Not what the entry point reaches: that is the program.
    const InputCsect *e = xcoff::symtabFind(ctx.arg.entry)->csect;
    for (const xcoff::Reloc &r : e->relocs) {
      Target t = resolve(e->file, r.symIdx);
      if (t.kind == Target::Csect)
        resident.insert(t.csect);
    }
  }
  while (!work.empty()) {
    const InputCsect *c = work.back();
    work.pop_back();
    resident.insert(c);
    for (const xcoff::Reloc &r : c->relocs) {
      const SymRef &ref = c->file->syms[r.symIdx];
      if (!ref.sym)
        reach(ref.csect);
      else if (ref.sym->kind == Symbol::Defined)
        reach(ref.sym->csect);
    }
  }
  for (const std::string &name : ctx.arg.exportNames) {
    const InputCsect *c = xcoff::symtabFind(name)->csect;
    if (isCode(c))
      resident.insert(c);
  }

  // A jump table is read-only data that holds differences between its own
  // address and one function's: it goes where the function goes. Any other
  // difference, and a pointer that is not in a descriptor, makes a function
  // resident.
  DenseMap<const InputCsect *, const InputCsect *> tableOwner;
  auto movable = [&](const InputCsect *c) {
    return isCode(c) && c->smc == XMC_PR && !resident.count(c);
  };
  for (ObjFile *f : xcoff::ctx.objects)
    for (InputCsect *c : f->csects) {
      if (!c->live || c->out == OutKind::Bss)
        continue;
      DenseSet<uint32_t> negs;
      for (const xcoff::Reloc &r : c->relocs)
        if (r.type == R_NEG)
          negs.insert(r.vaddr);
      const InputCsect *owner = nullptr;
      bool several = false;
      for (const xcoff::Reloc &r : c->relocs) {
        if (r.type != R_POS && r.type != R_NEG)
          continue;
        const SymRef &ref = f->syms[r.symIdx];
        const InputCsect *t =
            !ref.sym
                ? ref.csect
                : (ref.sym->kind == Symbol::Defined ? ref.sym->csect : nullptr);
        if (!t || t == c || !isCode(t))
          continue;
        if (!negs.count(r.vaddr)) {
          if (c->smc != XMC_DS && movable(t))
            resident.insert(t);
          continue;
        }
        if (c->smc != XMC_RO || !isCode(c) || t->smc != XMC_PR ||
            (owner && owner != t))
          several = true;
        if (several) {
          resident.insert(t);
          if (owner)
            resident.insert(owner);
        }
        owner = t;
      }
      if (owner && !several)
        tableOwner[c] = owner;
    }

  // Pack. A function that is larger than a segment gets one of its own.
  std::vector<InputCsect *> stay;
  DenseMap<const InputCsect *, std::vector<InputCsect *>> tables;
  for (InputCsect *c : code) {
    auto it = tableOwner.find(c);
    if (it != tableOwner.end() && movable(it->second))
      tables[it->second].push_back(c);
    else if (!movable(c))
      stay.push_back(c);
  }
  // --segment-order: the functions that the file names come first, in its
  // order, and all others after them, in segments of their own.
  std::vector<InputCsect *> order;
  size_t named = 0;
  if (!ctx.arg.segmentOrder.empty()) {
    auto mbOrErr = MemoryBuffer::getFile(ctx.arg.segmentOrder, /*IsText=*/true);
    if (auto ec = mbOrErr.getError()) {
      error("cannot open " + ctx.arg.segmentOrder + ": " + ec.message());
      return;
    }
    DenseMap<CachedHashStringRef, uint32_t> rank;
    for (StringRef line : args::getLines((*mbOrErr)->getMemBufferRef()))
      rank.try_emplace(CachedHashStringRef(line), rank.size());
    std::vector<std::pair<uint32_t, InputCsect *>> hot;
    std::vector<InputCsect *> cold;
    for (InputCsect *c : code) {
      if (!movable(c))
        continue;
      auto it = rank.find(CachedHashStringRef(c->name));
      if (it == rank.end())
        cold.push_back(c);
      else
        hot.push_back({it->second, c});
    }
    llvm::stable_sort(hot, llvm::less_first());
    for (auto &[r, c] : hot)
      order.push_back(c);
    named = order.size();
    llvm::append_range(order, cold);
  } else {
    llvm::copy_if(code, std::back_inserter(order), movable);
  }

  uint32_t fill = 0;
  for (size_t i = 0; i < order.size(); ++i) {
    InputCsect *c = order[i];
    std::vector<InputCsect *> unit = {c};
    if (auto it = tables.find(c); it != tables.end())
      llvm::append_range(unit, it->second);
    uint32_t size = 0;
    for (InputCsect *u : unit)
      size += alignTo(u->size, 1u << u->alignLog2);
    if (segments.empty() || fill + size > ctx.arg.segmentSize ||
        (i == named && i > 0)) {
      segments.emplace_back();
      fill = 0;
    }
    fill += size;
    for (InputCsect *u : unit) {
      segments.back().code.push_back(u);
      segmentOf[u] = segments.size();
    }
  }
  if (segments.size() > 32767)
    error("--segment-size: more than 32767 segments");
  code = std::move(stay);
}

// Give each function that is called from outside its segment, or that has a
// descriptor, its slot, and lay the segments out. pos is the end of the data
// so far.
void Writer::placeSegments(uint64_t &pos) {
  // The descriptors, and the TOC entries of jump tables.
  for (std::vector<InputCsect *> *list : {&data, &toc})
    for (InputCsect *c : *list) {
      if (alias.count(c))
        continue;
      for (const xcoff::Reloc &r : c->relocs) {
        if (r.type != R_POS || r.bitLength() != 32)
          continue;
        Target t = resolve(c->file, r.symIdx);
        uint32_t s = segOf(t);
        if (!s)
          continue;
        uint32_t off = r.vaddr - c->oldAddr;
        Dest dest(t.csect, t.offset + read32be(c->data.data() + off) -
                               c->file->syms[r.symIdx].value);
        uint32_t slot = c->outAddr + off;
        if (t.csect->smc != XMC_PR) {
          segments[s - 1].others.push_back({slot, dest});
          continue;
        }
        segments[s - 1].funcs.push_back({slot, dest});
        slotOf.try_emplace(dest, slot);
      }
    }

  // The words for the thunks: one for each target, unless it is a function
  // whose descriptor serves.
  ownSlots = pos;
  auto slots = [&](Group &g) {
    for (auto &[t, slot] : g.dests) {
      Dest key = destKey(t);
      auto [it, isNew] = slotOf.try_emplace(key, pos);
      if (isNew) {
        pos += 4;
        if (uint32_t s = segOf(t))
          segments[s - 1].funcs.push_back({it->second, key});
      }
      slot = it->second;
    }
  };
  for (Group &g : groups)
    slots(g);
  for (Segment &seg : segments)
    slots(seg.group);
  segmentTable = pos;
  pos += segmentEntry * segments.size();

  for (Segment &seg : segments) {
    uint32_t p = segmentHeader;
    for (InputCsect *c : seg.code) {
      p = alignTo(p, 1u << c->alignLog2);
      c->outAddr = p;
      p += c->size;
    }
    p = alignTo(p, 4);
    seg.group.base = p;
    p += sizeof(thunk) * seg.group.dests.size();
    seg.table = p;
    p += 8 * (seg.funcs.size() + seg.others.size());
    seg.size = p;
    seg.img.assign(p, 0);
  }
}

// Write the thunks, the stubs, the slots and the tables.
void Writer::writeSegments() {
  auto thunks = [&](const Group &g, uint8_t *img) {
    for (size_t n = 0; n < g.dests.size(); ++n) {
      uint32_t v = g.dests[n].second - tocBase;
      uint8_t *p = img + g.base + sizeof(thunk) * n;
      write32be(p, thunk[0] | ((v + 0x8000) >> 16 & 0xffff));
      write32be(p + 4, thunk[1] | (v & 0xffff));
      write32be(p + 8, thunk[2]);
      write32be(p + 12, thunk[3]);
    }
  };
  for (const Group &g : groups)
    thunks(g, codeImg.data());
  for (Segment &seg : segments)
    thunks(seg.group, seg.img.data());
  // The slots that are not in descriptors; applyRelocs writes the others.
  auto fill = [&](const Group &g) {
    for (const auto &[t, slot] : g.dests) {
      if (slot < ownSlots)
        continue;
      write32be(&dataImg[slot], segOf(t) ? stubOf.at(destKey(t)) : destAddr(t));
      fixups[slot] = {Fixup::Code};
    }
  };
  for (const Group &g : groups)
    fill(g);
  for (Segment &seg : segments)
    fill(seg.group);

  Symbol *fault = xcoff::symtabFind(("." + segmentFaultName).str());
  if (!fault || fault->kind != Symbol::Defined || !fault->csect->live) {
    error("--segment-size: ." + segmentFaultName + " is not defined");
    return;
  }
  uint32_t faultAddr = fault->csect->outAddr + fault->offset;
  for (size_t i = 0; i < segments.size(); ++i) {
    Segment &seg = segments[i];
    uint8_t *h = seg.img.data();
    write32be(h, segmentMagic);
    write32be(h + 4, seg.funcs.size());
    write32be(h + 8, seg.others.size());
    write32be(h + 12, seg.table);
    uint8_t *q = h + seg.table;
    uint32_t at = seg.stubs;
    auto entry = [&](const Segment::Slot &slot) {
      auto *c = static_cast<const InputCsect *>(std::get<0>(slot.dest));
      write32be(q, slot.data);
      write32be(q + 4, c->outAddr + std::get<1>(slot.dest));
      q += 8;
    };
    for (const Segment::Slot &slot : seg.funcs) {
      entry(slot);
      uint32_t v = slot.data - tocBase;
      uint8_t *p = &codeImg[at];
      write32be(p, stub[0] | ((v + 0x8000) >> 16 & 0xffff));
      write32be(p + 4, stub[1] | (v & 0xffff));
      write32be(p + 8, stub[2] | i);
      int64_t disp = (int64_t)faultAddr - (at + 12);
      if (!isInt<26>(disp)) {
        error("--segment-size: the resident code is larger than 32 MiB");
        return;
      }
      write32be(p + 12, stub[3] | (disp & 0x03fffffc));
      at += sizeof(stub);
    }
    for (const Segment::Slot &slot : seg.others)
      entry(slot);
    uint32_t e = segmentTable + segmentEntry * i;
    write32be(&dataImg[e + 8], seg.stubs);
    fixups[e + 8] = {Fixup::Code};
  }

  // The C library's structure: its magic number, the number of segments, their
  // table, and the start of the data section.
  Symbol *config = xcoff::symtabFind(segmentConfigName);
  uint32_t at = config->csect->outAddr + config->offset;
  if (config->csect->out != OutKind::Data || at + 16 > dataImg.size() ||
      read32be(&dataImg[at]) != segmentMagic) {
    error(segmentConfigName + " does not start with its magic number");
    return;
  }
  write32be(&dataImg[at + 4],
            segments.size() | (ctx.arg.segmentTrace ? 0x80000000u : 0));
  write32be(&dataImg[at + 8], segmentTable);
  fixups[at + 8] = {Fixup::Data};
  write32be(&dataImg[at + 12], 0);
  fixups[at + 12] = {Fixup::Data};
}

// Put the segments after the program's container, and their places into its
// data section, which is not compressed. (pef refers to dataImg.)
void Writer::addSegments(Pieces &pef) {
  for (size_t i = 0; i < segments.size(); ++i) {
    Segment &seg = segments[i];
    pef.align(4096);
    seg.fileOffset = pef.size;
    // A container with a code section and an empty loader section, whose main
    // symbol is the start of the code.
    constexpr uint32_t loaderOff = 40 + 2 * 28;
    constexpr uint32_t codeOff = alignTo<16>(loaderOff + 60);
    std::vector<uint8_t> h(codeOff);
    memcpy(&h[0], "Joy!peffpwpc", 12);
    write32be(&h[12], 1);
    write16be(&h[32], 2);
    write16be(&h[34], 1);
    auto section = [&](uint8_t *p, uint32_t size, uint32_t off, uint8_t kind) {
      write32be(p, -1);
      write32be(p + 8, size);
      write32be(p + 12, size);
      write32be(p + 16, size);
      write32be(p + 20, off);
      p[24] = kind;
      p[25] = 4; // shared globally
      p[26] = 4; // aligned to 16 bytes
    };
    section(&h[40], seg.size, codeOff, 0);
    section(&h[68], 60, loaderOff, 4);
    uint8_t *l = &h[loaderOff];
    write32be(l + 8, -1);
    write32be(l + 16, -1);
    for (unsigned o : {36, 40, 44})
      write32be(l + o, 56);
    pef.add(std::move(h));
    pef.add(seg.img);
    seg.fileSize = pef.size - seg.fileOffset;
    uint8_t *e = &dataImg[segmentTable + segmentEntry * i];
    write32be(e, seg.fileOffset);
    write32be(e + 4, seg.fileSize);
  }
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
  if (uint32_t s = segOf(c))
    return segments[s - 1].img.data() + c->outAddr + off;
  return (isCode(c) ? codeImg.data() : dataImg.data()) + c->outAddr + off;
}

void Writer::applyRelocs(InputCsect *c) {
  const ObjFile *f = c->file;
  // A word that is the difference of two symbols has an R_POS and an R_NEG
  // at the same address. It needs no loader relocation.
  DenseMap<uint32_t, uint32_t> negs;
  DenseSet<uint32_t> words;
  for (const xcoff::Reloc &r : c->relocs) {
    if (r.bitLength() != 32)
      continue;
    if (r.type == R_POS && !words.insert(r.vaddr).second)
      error(where(c, r.vaddr - c->oldAddr) + ": two pointers in one place");
    else if (r.type == R_NEG && !negs.try_emplace(r.vaddr, r.symIdx).second)
      error(where(c, r.vaddr - c->oldAddr) + ": two symbols are subtracted");
  }
  for (auto [vaddr, sym] : negs)
    if (!words.count(vaddr))
      error(where(c, vaddr - c->oldAddr) +
            ": a symbol is subtracted from a word that is not a pointer");

  // The offset of a target in its section. A reference to the TOC anchor
  // means where r2 points.
  auto address = [&](const Target &t) {
    return t.csect->outAddr + t.offset + (t.csect->isTOCAnchor() ? tocBias : 0);
  };

  for (const xcoff::Reloc &r : c->relocs) {
    uint32_t off = r.vaddr - c->oldAddr;
    uint8_t *p = at(c, off);
    unsigned bits = r.bitLength();
    if (r.type == R_REF)
      continue; // only keeps its target in the program
    Target t = resolve(f, r.symIdx);
    const SymRef &ref = f->syms[r.symIdx];
    uint32_t symValue = ref.value;

    if (r.type == R_NEG && bits == 32)
      continue; // with its R_POS

    if (r.type == R_POS && bits == 32 && negs.count(r.vaddr)) {
      Target n = resolve(f, negs[r.vaddr]);
      if (t.kind != Target::Csect || n.kind != Target::Csect) {
        error(where(c, off) + ": difference with a symbol that is not in " +
              "the program");
        continue;
      }
      if (isCode(t.csect) != isCode(n.csect) || segOf(t) != segOf(n)) {
        error(where(c, off) + ": difference of symbols in two sections");
        continue;
      }
      uint32_t addend = read32be(p) - (symValue - f->syms[negs[r.vaddr]].value);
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
      uint32_t addend = read32be(p) - symValue;
      if (segOf(t)) {
        // The address of the function's stub, until its segment is in memory.
        // A jump table, which only a function of the segment uses, has none.
        auto it = stubOf.find(Dest(t.csect, t.offset + addend));
        if (it == stubOf.end()) {
          write32be(p, 0);
          continue;
        }
        write32be(p, it->second);
        fixups[slot] = {Fixup::Code};
        continue;
      }
      write32be(p, address(t) + addend);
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
      // The field holds the offset in the object's own TOC. What it has more
      // than that is an addend.
      int64_t addend = 0;
      // The object's own TOC starts at its anchor.
      auto anchor = anchors.find(f);
      if (ref.csect && anchor != anchors.end())
        addend = SignExtend64<16>(read16be(p) - (symValue - anchor->second));
      int64_t v = (int64_t)t.csect->outAddr + t.offset + addend - tocBase;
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
      int64_t addend = 0;
      if (t.kind == Target::Import) {
        dest = glueAddr.lookup(t.import);
        if (!(read32be(p) & 1)) {
          // The import would return to this function's caller, with the
          // library's TOC in r2.
          error(where(c, off) + ": branch to import " + t.import->name +
                " that is not a call");
          continue;
        }
        if ((read32be(p) - (symValue - r.vaddr)) & 0x03fffffc) {
          error(where(c, off) + ": call to import " + t.import->name +
                " plus an offset");
          continue;
        }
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
        // As for the TOC: what the field has more than the distance in the
        // object is an addend.
        int64_t old = (int64_t)symValue - r.vaddr;
        if (isInt<26>(old))
          addend = SignExtend64<26>((read32be(p) & 0x03fffffc) - old);
        dest += addend;
      }
      int64_t disp = (int64_t)dest - (c->outAddr + off);
      if (std::abs(disp) >= branchReach || segOf(t) != segOf(c) ||
          (segOf(t) && ctx.arg.segmentTrace)) {
        const Group &g = groupFor(c);
        auto it = g.index.find(destKey(t));
        if (it != g.index.end()) {
          if (addend) {
            error(where(c, off) + ": branch to an offset from a function that "
                                  "it does not reach directly");
            continue;
          }
          disp =
              (int64_t)g.base + sizeof(thunk) * it->second - (c->outAddr + off);
        }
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
    if (addr < pos) {
      error("two pointers overlap at data+0x" + utohexstr(addr));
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
  for (StringRef lib : libs) {
    std::optional<std::string> name = toMacRoman(lib);
    if (!name)
      error("the library name " + lib +
            " has a character that Mac OS Roman does not have");
    libNames.push_back(addString(name.value_or("")));
  }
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
  write32be(p + 8, -1);  // no initialization function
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

void Writer::makePEF(Pieces &pef) {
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
  uint32_t size = alignTo(40 + 28 * std::size(sections), 16);
  std::vector<uint8_t> out(size);
  memcpy(&out[0], "Joy!peffpwpc", 12);
  write32be(&out[12], 1); // format version
  write16be(&out[32], std::size(sections));
  write16be(&out[34], 2); // sections that the loader instantiates
  for (size_t i = 0; i < std::size(sections); ++i) {
    const Section &s = sections[i];
    size = alignTo(size, 16);
    uint32_t off = size;
    size += s.body.size();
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
  pef.add(std::move(out));
  pef.add(codeImg);
  pef.align(16);
  pef.add(dataImg);
  pef.align(16);
  pef.add(std::move(loader));
}

// Write --stack, --stack-paint and whether main runs in a preemptive task
// into the C library's __mac_stack_config (magic 'STAK', size, flags), from
// which its start-up makes the stack and runs main.
void Writer::setStack() {
  constexpr uint32_t magic = 0x5354414b;
  Symbol *s = xcoff::symtabFind("__mac_stack_config");
  if (!s || s->kind != Symbol::Defined || !s->csect->live || isCode(s->csect) ||
      s->csect->out == OutKind::Bss) {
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
  write32be(&dataImg[at + 8], (ctx.arg.stackPaint ? 1 : 0) |
                                  (*ctx.arg.mainTask ? 2 : 0));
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
    config =
        MutableArrayRef<uint8_t>(img).drop_front(at).take_front(objectSize(s));
  Config &c = ctx.arg;
  applyMemoryPlan(MemCpu::PPC, config, c.memory, dataSize, c.stack, threads,
                  c.sizeGiven, c.sizeKB, c.minSizeKB);
}

// Stop when the partition options cannot work, or when the minimum partition
// cannot hold the data section. That it also holds the stack and the least
// heap is an error for a program that says how it uses the partition (the
// options for that, or the C library's structures), and else a warning. The
// code is loaded outside the partition with virtual memory, else it enlarges
// the partition.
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
  auto has = [](StringRef name) {
    Symbol *s = xcoff::symtabFind(name);
    return s && s->kind == Symbol::Defined && s->csect->live;
  };
  bool strict = c.minSizeKB || c.stack || dataSize > (uint64_t)least * 1024 ||
                has(memoryConfigName) || has("__mac_stack_config");
  auto report = [&](const Twine &msg) { strict ? error(msg) : warn(msg); };
  report("a partition of " + Twine(least) +
         " KiB cannot hold the program's data section (" + Twine(dataSize) +
         " bytes), " +
         (c.stack ? "the stack (" + Twine(c.stack) + " bytes) and " : Twine()) +
         Twine(minHeap / 1024) + " KiB of heap: give --size " +
         (c.minSizeKB ? "and --min-size " : "") + "of at least " +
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
      int16_t sn = isCode(c) ? snText : c->out == OutKind::Bss ? snBss : snData;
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
    sections.push_back(
        {d.name, 0, (uint32_t)d.body.size(), STYP_DWARF | d.subtype, d.body});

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

void writeFile(StringRef path, const Pieces &file) {
  std::error_code ec;
  raw_fd_ostream os(path, ec, sys::fs::OF_None);
  if (ec) {
    error("cannot open " + path + ": " + ec.message());
    return;
  }
  for (ArrayRef<uint8_t> piece : file.list)
    os.write(reinterpret_cast<const char *>(piece.data()), piece.size());
  os.close();
  if (os.has_error()) {
    error("cannot write " + path + ": " + os.error().message());
    os.clear_error();
    // Not half a program.
    if (sys::fs::is_regular_file(path))
      sys::fs::remove(path);
  }
}

// Copy the csects to their places in the program. The code comes from the
// files, one object at a time, when it is not in memory.
void Writer::copyContents() {
  std::vector<std::tuple<StringRef, uint64_t, ObjFile *>> files;
  for (ObjFile *f : xcoff::ctx.objects) {
    bool left = false;
    for (InputCsect *c : f->csects) {
      if (!c->live || c->out == OutKind::Bss || alias.count(c))
        continue;
      if (!c->data.empty())
        memcpy(at(c, 0), c->data.data(), c->size);
      left |= c->dataOffset != 0;
    }
    if (left) {
      auto [path, start] = ctx.textOf.lookup(f);
      files.emplace_back(path, start, f);
    }
  }
  // Each file is opened once, and read from its start to its end.
  llvm::sort(files, [](const auto &a, const auto &b) {
    return std::tie(std::get<0>(a), std::get<1>(a)) <
           std::tie(std::get<0>(b), std::get<1>(b));
  });
  std::vector<uint8_t> buf;
  for (size_t i = 0; i < files.size();) {
    StringRef path = std::get<0>(files[i]);
    Expected<sys::fs::file_t> fd = sys::fs::openNativeFileForRead(path);
    if (!fd) {
      error("cannot open " + path + ": " + toString(fd.takeError()));
      return;
    }
    for (; i < files.size() && std::get<0>(files[i]) == path; ++i) {
      uint64_t start = std::get<1>(files[i]);
      ObjFile *f = std::get<2>(files[i]);
      uint32_t from = UINT32_MAX, to = 0;
      auto each = [&](auto fn) {
        for (InputCsect *c : f->csects)
          if (c->live && c->dataOffset && !alias.count(c))
            fn(c);
      };
      each([&](InputCsect *c) {
        from = std::min(from, c->dataOffset);
        to = std::max(to, c->dataOffset + c->size);
      });
      if (buf.size() < to - from)
        buf.resize(to - from);
      if (!readAt(*fd, buf.data(), to - from, start + from)) {
        error("cannot read " + toString(f));
        break;
      }
      each([&](InputCsect *c) {
        memcpy(at(c, 0), &buf[c->dataOffset - from], c->size);
      });
    }
    (void)sys::fs::closeFile(*fd);
    if (errorCount())
      return;
  }
}

void Writer::run() {
  layout();
  if (errorCount())
    return;

  copyContents();
  if (errorCount())
    return;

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
  if (!segments.empty())
    writeSegments();
  for (const Group &g : groups)
    for (size_t n = 0; n < g.dests.size() && segments.empty(); ++n) {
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

  Pieces pef;
  makePEF(pef);
  if (errorCount())
    return;

  const Config &c = ctx.arg;
  Pieces file;
  uint32_t mainSize = 0;
  if (!segments.empty()) {
    mainSize = pef.size;
    addSegments(pef);
  }
  // A library is a bare PEF container: it has no partition of its own.
  if (!c.outputFile.empty() && !c.shared) {
    Resource resources[] = {
        {"cfrg", 0,
         makeCfrg(c.fragmentName.empty() ? c.name : c.fragmentName, c.stack,
                  mainSize)},
        {"SIZE", -1,
         makeSize(c.sizeKB, c.minSizeKB.value_or(c.sizeKB), c.backgroundOnly)},
    };
    std::vector<uint8_t> fork = makeResourceFork(resources);
    file.add(
        makeMacBinaryHeader(c.name, c.type, c.creator, pef.size, fork.size()));
    if (errorCount())
      return;
    for (ArrayRef<uint8_t> piece : pef.list)
      file.add(piece);
    file.align(128);
    file.add(std::move(fork));
    file.align(128);
  }

  // The program comes last: when another output fails, there is none.
  if (!c.debugFile.empty()) {
    std::vector<uint8_t> debug = makeDebugFile();
    if (errorCount())
      return;
    Pieces symbols;
    symbols.add(std::move(debug));
    writeFile(c.debugFile, symbols);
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
    for (size_t i = 0; i < segments.size(); ++i)
      list("seg" + std::to_string(i + 1), segments[i].code);
    list("data", data);
    list("toc", toc);
    list("bss", bss);
    for (ImportSym *s : glued)
      os << "glue " << format_hex_no_prefix(glueAddr[s], 8) << ' '
         << format_hex_no_prefix(sizeof(glue), 8) << ' ' << s->name << ' '
         << s->lib << '\n';
  }
  if (errorCount())
    return;
  if (!c.pefFile.empty())
    writeFile(c.pefFile, pef);
  if (!c.outputFile.empty() && !errorCount())
    writeFile(c.outputFile, c.shared ? pef : file);
  if (errorCount())
    return;

  if (c.verbose) {
    std::vector<StringRef> libs;
    for (ImportSym *s : ctx.used)
      if (!llvm::is_contained(libs, s->lib))
        libs.push_back(s->lib);
    message("code " + Twine(codeImg.size()) + ", data " + Twine(dataSize) +
            ", " + Twine(ctx.used.size()) + " imports from " +
            (libs.empty() ? "nothing" : join(libs, ", ")));
    if (!segments.empty()) {
      uint64_t total = 0;
      for (const Segment &seg : segments)
        total += seg.size;
      message("segments " + Twine(segments.size()) + ", " + Twine(total) +
              " bytes; resident code " + Twine(codeImg.size()));
    }
  }
}
} // namespace

void writeResult() { Writer().run(); }
} // namespace lld::pef
