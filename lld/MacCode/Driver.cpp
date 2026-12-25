//===- Driver.cpp ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A linker for classic Mac OS on the 68000 family. It links the ELF objects
// that clang --target=m68k-apple-macos makes into one flat image at address
// 0: code, read-only data, data and zeroed bss, then a table of every
// absolute 32-bit pointer in the image. The image goes in the resource
// CODE 1; CODE 0 holds a jump table of one entry that sends the Segment
// Loader to __start, the first thing in the image, which adds the address
// the image was loaded at to each listed pointer and calls main. With
// --code-resource the image is one resource of another type instead (an INIT,
// a screen saver module), entered at its first byte.
//
// The image and its layout are the Mac SDK's (tools/link/codelink.py), whose
// command line this linker takes and whose output it reproduces:
//
// - One copy of each COMDAT group is kept, and a strong definition replaces
//   weak ones.
// - Sections that nothing reaches from __start or the constructor and
//   destructor tables are removed, and with them their frame descriptions
//   in .eh_frame.
// - The constructor and destructor tables come first in the data, between
//   __preinit_array_start, __init_array_start, __fini_array_start and their
//   _end symbols; every .eh_frame comes last in the read-only data, between
//   __eh_frame_start and __eh_frame_end.
//
// -o writes a Mac file in MacBinary form, with a SIZE resource beside the
// code. --code writes the code resource alone (CODE 1, or the resource that
// --code-resource names), for a tool that makes the Mac file itself.
//
// The SIZE resource's partition comes from --size and --min-size or, for a
// program over the Mac SDK's C library, from its memory plan
// (__mac_memory_config), which the linker resolves with --pool, --threads
// and the other options of ../PEF/MemoryPlan.h.
//
// --segment-size KB cuts the code into segments that are loaded when they are
// first called and freed when memory runs out (the Mac SDK's segment68.c).
// The image keeps the C library (every -l library), the constants, the data
// and a jump table; each segment is code of its own in the data fork, with
// its relocations. A jump table entry has 8 bytes: "jsr __mac_segment_fault"
// and the segment's number, or "jmp function" while the segment is loaded.
// The entry is also the address of the function, so function pointers stay
// good when a segment goes. This is the Segment Loader's design without its
// limits: no 32 KB offsets from A5, and no 16 MB of resources.
//
// The Mac file holds no symbols and no debug information. --debug-file
// writes them to a file of their own, for a debugger on another machine: an
// ELF file with the image, a symbol for every name, and the objects' DWARF
// sections linked to match.
//
//===----------------------------------------------------------------------===//

#include "lld/Common/Driver.h"
#include "../PEF/MacFile.h"
#include "../PEF/MemoryPlan.h"
#include "lld/Common/Args.h"
#include "lld/Common/CommonLinkerContext.h"
#include "lld/Common/ErrorHandler.h"
#include "lld/Common/Memory.h"
#include "lld/Common/Version.h"
#include "llvm/ADT/CachedHashString.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/Decompressor.h"
#include "llvm/Object/ELF.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/GlobPattern.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include <map>
#include <optional>

using namespace llvm;
using namespace llvm::ELF;
using namespace llvm::object;
using namespace llvm::opt;
using namespace llvm::support::endian;

namespace lld::maccode {
namespace {
// The options of Options.td and CommonOptions.td.
enum {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Options.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Options.inc"

class MacCodeOptTable : public opt::OptTable {
public:
  MacCodeOptTable() : opt::OptTable(optionTables()) {
    setDashDashParsing(true); // every argument after "--" is an input
  }
};

// The least stack that --stack accepts, and the heap that a program needs at
// the least, as the C library's start-up has them.
constexpr uint32_t minStack = 16 * 1024;
constexpr uint32_t minHeap = 32 * 1024;
constexpr StringLiteral stackConfig = "__mac_stack_config";

struct Config {
  std::string outputFile; // the Mac file, in MacBinary form
  std::string codeFile;   // the code resource alone
  std::string mapFile;
  std::string debugFile; // the symbols and the DWARF, as ELF
  std::string name;      // these three in Mac OS Roman
  std::string creator = "????";
  std::string type = "APPL";
  std::string codeResource; // its type, or empty for an application
  int16_t codeResourceID = 0;
  std::vector<std::string> searchPaths;
  uint32_t sizeKB = 1024;            // the partition the program asks for
  bool sizeGiven = false;            // --size was given
  std::optional<uint32_t> minSizeKB; // the least it accepts: sizeKB if unset
  pef::MemoryOptions memory;         // the C library's memory plan
  uint32_t stack = 0;                // the stack, 0: the C library's default
  bool stackPaint = false;
  bool backgroundOnly = false;
  uint32_t segmentKB = 0;            // --segment-size, 0: one image
  uint32_t segmentCacheKB = 0;       // --segment-cache, 0: what memory allows
  bool segmentTrace = false;         // --segment-trace: all calls by entries
  std::string segmentOrder;          // --segment-order: a file of names
  std::vector<std::string> resident; // --resident: glob patterns of names
  bool gc = true;
  bool verbose = false;
};

enum class Kind { Text, Rodata, Data, Bss };

struct Reloc {
  uint32_t off;
  uint32_t sym;
  uint32_t type;
  int32_t addend;
  bool operator<(const Reloc &o) const {
    return std::tie(off, sym, type, addend) <
           std::tie(o.off, o.sym, o.type, o.addend);
  }
};

// One CIE or FDE of an .eh_frame section.
struct EhRecord {
  uint32_t off, size;
  int cie; // of an FDE: the index of its CIE; -1 for a CIE
  std::vector<Reloc> relocs;
  bool live = false;
};

struct Obj;

// One allocated section of an object, as the linker places it.
struct Section {
  Obj *obj;
  StringRef name;
  Kind kind;
  uint32_t size;
  uint32_t align;
  ArrayRef<uint8_t> data;
  std::vector<uint8_t> rebuilt; // of .eh_frame without its dead records
  std::vector<Reloc> relocs;
  std::vector<EhRecord> fdes;
  uint32_t addr = 0;
  bool placed = false;
  bool retain = false; // SHF_GNU_RETAIN
  bool live = false;
  bool removed = false; // a duplicate COMDAT group, or nothing reaches it
  int segment = -1;     // its segment (addr is then an offset in it)
  int page = -1;        // its page of constants (the same)
  uint32_t index = 0;   // in its object
};

// A symbol's section index has 32 bits here (an object can have more sections
// than st_shndx can number), and these stand for the reserved values.
constexpr uint32_t secAbs = 0xffffffff;
constexpr uint32_t secCommon = 0xfffffffe;

struct Sym {
  StringRef name;
  uint32_t value;
  uint32_t size;
  uint8_t bind;
  uint32_t shndx; // SHN_UNDEF, secAbs, secCommon or a section
  uint8_t type;
  bool global() const { return bind != STB_LOCAL && !name.empty(); }
};

// A DWARF section of an object, for the debug file.
struct DebugSection {
  StringRef name;
  ArrayRef<uint8_t> data;
  std::vector<Reloc> relocs;
};

struct Obj {
  std::string path;
  bool library = false; // from a -l library
  std::vector<DebugSection> debug;
  std::vector<int> debugByIndex;   // by section index; -1: not a DWARF section
  std::vector<Section *> byIndex;  // by section index; null: not loaded
  std::vector<StringRef> secNames; // by section index
  std::vector<Section *> sections; // the loaded ones, in order
  std::vector<Sym> symbols;
  // The COMDAT groups: the index of the signature symbol, and the sections.
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> groups;

  // The section with this index, if it is (still) part of the link.
  Section *section(uint32_t idx) const {
    if (idx >= byIndex.size() || !byIndex[idx] || byIndex[idx]->removed)
      return nullptr;
    return byIndex[idx];
  }
};

// The definition the linker chose for a global name.
struct Def {
  StringRef name;
  uint8_t bind;
  const Sym *sym;
  Section *sec; // null: an absolute symbol
};

// The address of a symbol: in the image (and so relocated when the image is
// loaded), or absolute.
struct Value {
  StringRef name;
  bool rel;
  int64_t value;
};

// A member of an archive, which is linked when the program needs it.
struct Member {
  std::string label;
  MemoryBufferRef mb;
  Obj *obj = nullptr;
  bool linked = false;
  bool library = false;
  // Of an archive with an index: the member is read when it is linked.
  StringRef file = {};
  uint64_t start = 0, size = 0;
  SmallVector<StringRef, 0> defines = {};
};

struct Ctx {
  Config arg;
  std::vector<std::unique_ptr<MemoryBuffer>> buffers;
  std::vector<std::unique_ptr<Archive>> archives;
  std::vector<Obj *> objs;
  std::vector<Def> defs;
  StringMap<unsigned> defIndex;
  std::vector<Value> values; // in the order of the map file's ties
  StringMap<unsigned> valueIndex;

  void reset() { *this = Ctx(); }
  Def *def(StringRef name) {
    auto it = defIndex.find(name);
    return it == defIndex.end() ? nullptr : &defs[it->second];
  }
  Value *value(StringRef name) {
    auto it = valueIndex.find(name);
    return it == valueIndex.end() ? nullptr : &values[it->second];
  }
  void setValue(StringRef name, bool rel, int64_t v) {
    auto [it, isNew] = valueIndex.try_emplace(name, values.size());
    if (isNew)
      values.push_back({name, rel, v});
    else
      values[it->second] = {name, rel, v};
  }
};
Ctx ctx;

uint64_t alignUp(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

int tableOf(StringRef name);

std::optional<MemoryBufferRef> readFile(StringRef path) {
  auto mbOrErr = MemoryBuffer::getFile(path, /*IsText=*/false,
                                       /*RequiresNullTerminator=*/false);
  if (auto ec = mbOrErr.getError()) {
    error("cannot open " + path + ": " + ec.message());
    return std::nullopt;
  }
  MemoryBufferRef ref = (*mbOrErr)->getMemBufferRef();
  ctx.buffers.push_back(std::move(*mbOrErr));
  return ref;
}

// Read a part of a file. False when it is not there.
bool readAt(sys::fs::file_t fd, void *to, size_t size, uint64_t at) {
  MutableArrayRef<char> buf(static_cast<char *>(to), size);
  while (!buf.empty()) {
    Expected<size_t> n = sys::fs::readNativeFileSlice(fd, buf, at);
    if (!n) {
      consumeError(n.takeError());
      return false;
    }
    if (!*n)
      return false;
    buf = buf.drop_front(*n);
    at += *n;
  }
  return true;
}

bool isForeign(file_magic magic) {
  return magic == file_magic::bitcode || magic == file_magic::elf_relocatable ||
         magic == file_magic::macho_object || magic == file_magic::coff_object ||
         magic == file_magic::xcoff_object_32 ||
         magic == file_magic::xcoff_object_64;
}

void warnForeign(const Twine &label) {
  warn(label + ": not a 32-bit big-endian ELF file; it and other such "
               "members are not linked");
}

bool isELF32BE(StringRef b) {
  return b.size() >= 52 &&
         b.starts_with("\x7f"
                       "ELF") &&
         b[4] == ELFCLASS32 && b[5] == ELFDATA2MSB;
}

// Divide an .eh_frame section into its CIE and FDE records.
bool splitEhFrame(Obj &o, Section &sec) {
  ArrayRef<uint8_t> d = sec.data;
  DenseMap<uint32_t, int> cies;
  for (uint32_t off = 0; off + 4 <= d.size();) {
    uint32_t length = read32be(&d[off]);
    if (length == 0)
      break; // terminator
    if (length == 0xffffffff) {
      error(o.path + ": 64-bit .eh_frame record");
      return false;
    }
    if (off + 8 > d.size() || length > d.size() - off - 4) {
      error(o.path + ": .eh_frame record at 0x" + utohexstr(off, true) +
            " runs past the section");
      return false;
    }
    uint32_t id = read32be(&d[off + 4]);
    int cie = -1;
    if (id) {
      auto it = cies.find(off + 4 - id);
      if (it == cies.end()) {
        error(o.path + ": .eh_frame FDE at 0x" + utohexstr(off, true) +
              " has no CIE");
        return false;
      }
      cie = it->second;
    } else {
      cies[off] = sec.fdes.size();
    }
    EhRecord rec{off, 4 + length, cie, {}, false};
    for (const Reloc &r : sec.relocs)
      if (r.off >= off && r.off < off + 4 + length)
        rec.relocs.push_back(r);
    sec.fdes.push_back(std::move(rec));
    off += 4 + length;
  }
  return true;
}

// Read the sections, COMDAT groups, symbols and relocations of an object.
Obj *readObject(StringRef path, MemoryBufferRef mb) {
  using ELFT = ELF32BE;
  StringRef buf = mb.getBuffer();
  if (!isELF32BE(buf)) {
    error(path + ": not a 32-bit big-endian ELF file");
    return nullptr;
  }
  auto fail = [&](Error e) {
    error(path + ": " + toString(std::move(e)));
    return nullptr;
  };
  Expected<ELFFile<ELFT>> fOr = ELFFile<ELFT>::create(buf);
  if (!fOr)
    return fail(fOr.takeError());
  const ELFFile<ELFT> &f = *fOr;
  if (f.getHeader().e_type != ET_REL || f.getHeader().e_machine != EM_68K) {
    error(path + ": not an m68k relocatable object");
    return nullptr;
  }
  auto shdrsOr = f.sections();
  if (!shdrsOr)
    return fail(shdrsOr.takeError());
  auto shdrs = *shdrsOr;

  Obj *o = make<Obj>();
  o->path = path.str();
  o->byIndex.resize(shdrs.size());
  o->debugByIndex.assign(shdrs.size(), -1);
  const ELFT::Shdr *symtab = nullptr, *symtabShndx = nullptr;
  for (size_t i = 0; i < shdrs.size(); ++i) {
    const ELFT::Shdr &h = shdrs[i];
    auto secNameOr = f.getSectionName(h);
    if (!secNameOr)
      return fail(secNameOr.takeError());
    o->secNames.push_back(*secNameOr);
    if (h.sh_type == SHT_SYMTAB)
      symtab = &h;
    if (h.sh_type == SHT_SYMTAB_SHNDX)
      symtabShndx = &h;
    if (h.sh_type == SHT_GROUP) {
      auto dOr = f.getSectionContents(h);
      if (!dOr)
        return fail(dOr.takeError());
      ArrayRef<uint8_t> d = *dOr;
      if (d.size() >= 4 && (read32be(d.data()) & GRP_COMDAT)) {
        std::vector<uint32_t> members;
        for (size_t k = 4; k + 4 <= d.size(); k += 4)
          members.push_back(read32be(&d[k]));
        o->groups.push_back({h.sh_info, std::move(members)});
      }
      continue;
    }
    if (!ctx.arg.debugFile.empty() && !(h.sh_flags & SHF_ALLOC) &&
        h.sh_type == SHT_PROGBITS && h.sh_size) {
      auto nameOr = f.getSectionName(h);
      if (!nameOr)
        return fail(nameOr.takeError());
      if (nameOr->starts_with(".debug_")) {
        auto dOr = f.getSectionContents(h);
        if (!dOr)
          return fail(dOr.takeError());
        ArrayRef<uint8_t> data = *dOr;
        if (h.sh_flags & SHF_COMPRESSED) {
          Expected<Decompressor> dec = Decompressor::create(
              *nameOr, toStringRef(data), /*IsLE=*/false, /*Is64Bit=*/false);
          if (!dec)
            return fail(dec.takeError());
          size_t size = dec->getDecompressedSize();
          auto *out = lld::bAlloc().Allocate<uint8_t>(size);
          if (Error e = dec->decompress({out, size}))
            return fail(std::move(e));
          data = {out, size};
        }
        o->debugByIndex[i] = o->debug.size();
        o->debug.push_back({*nameOr, data, {}});
      }
      continue;
    }
    if (!(h.sh_flags & SHF_ALLOC) ||
        (h.sh_type != SHT_PROGBITS && h.sh_type != SHT_NOBITS &&
         h.sh_type != SHT_INIT_ARRAY && h.sh_type != SHT_FINI_ARRAY &&
         h.sh_type != SHT_PREINIT_ARRAY))
      continue;
    auto nameOr = f.getSectionName(h);
    if (!nameOr)
      return fail(nameOr.takeError());
    Section *s = make<Section>();
    s->obj = o;
    s->name = *nameOr;
    s->size = h.sh_size;
    s->align = std::max<uint32_t>(h.sh_addralign, 1);
    // Resource records are for the tool that runs the linker, which puts them
    // in the resource fork. Rust marks them so that they stay in the object.
    s->retain = (h.sh_flags & SHF_GNU_RETAIN) && s->name != ".mac_rsrc";
    if (h.sh_flags & SHF_EXECINSTR)
      s->kind = Kind::Text;
    else if (h.sh_type == SHT_NOBITS)
      s->kind = Kind::Bss;
    else if (h.sh_flags & SHF_WRITE || tableOf(s->name))
      // (a table section is data even when it is read-only, as picolibc's
      // .fini_array_onexit, a const pointer, is)
      s->kind = Kind::Data;
    else
      s->kind = Kind::Rodata;
    if (h.sh_type != SHT_NOBITS) {
      auto dOr = f.getSectionContents(h);
      if (!dOr)
        return fail(dOr.takeError());
      s->data = *dOr;
    }
    s->index = i;
    o->byIndex[i] = s;
    o->sections.push_back(s);
  }

  if (symtab) {
    auto symsOr = f.symbols(symtab);
    if (!symsOr)
      return fail(symsOr.takeError());
    auto strOr = f.getStringTableForSymtab(*symtab);
    if (!strOr)
      return fail(strOr.takeError());
    ArrayRef<ELFT::Word> shndxTable;
    if (symtabShndx) {
      auto tOr = f.getSHNDXTable(*symtabShndx, shdrs);
      if (!tOr)
        return fail(tOr.takeError());
      shndxTable = *tOr;
    }
    for (const ELFT::Sym &sym : *symsOr) {
      uint32_t shndx = sym.st_shndx;
      if (shndx == SHN_ABS) {
        shndx = secAbs;
      } else if (shndx == SHN_COMMON) {
        shndx = secCommon;
      } else {
        auto idxOr = f.getSectionIndex(sym, *symsOr, shndxTable);
        if (!idxOr)
          return fail(idxOr.takeError());
        if (shndx >= SHN_LORESERVE && shndx != SHN_XINDEX) {
          error(path + ": a symbol has the reserved section index 0x" +
                utohexstr(shndx, true));
          return nullptr;
        }
        shndx = *idxOr;
      }
      StringRef name;
      if (sym.st_name) {
        auto nOr = sym.getName(*strOr);
        if (!nOr)
          return fail(nOr.takeError());
        name = *nOr;
      }
      o->symbols.push_back({name, sym.st_value, sym.st_size, sym.getBinding(),
                            shndx, sym.getType()});
    }
  }

  for (const ELFT::Shdr &h : shdrs) {
    if (h.sh_type == SHT_RELA && h.sh_info < o->debugByIndex.size() &&
        o->debugByIndex[h.sh_info] >= 0) {
      auto relasOr = f.relas(h);
      if (!relasOr)
        return fail(relasOr.takeError());
      std::vector<Reloc> &out = o->debug[o->debugByIndex[h.sh_info]].relocs;
      out.reserve(relasOr->size());
      for (const ELFT::Rela &r : *relasOr)
        out.push_back(
            {r.r_offset, r.getSymbol(false), r.getType(false), r.r_addend});
      continue;
    }
    if (h.sh_type != SHT_RELA || h.sh_info >= o->byIndex.size() ||
        !o->byIndex[h.sh_info])
      continue;
    auto relasOr = f.relas(h);
    if (!relasOr)
      return fail(relasOr.takeError());
    for (const ELFT::Rela &r : *relasOr)
      o->byIndex[h.sh_info]->relocs.push_back(
          {r.r_offset, r.getSymbol(false), r.getType(false), r.r_addend});
  }
  for (Section *s : o->sections) {
    llvm::sort(s->relocs);
    if (s->name == ".eh_frame" && !splitEhFrame(*o, *s))
      return nullptr;
  }
  return o;
}

constexpr StringLiteral segmentFault = "__mac_segment_fault";
constexpr StringLiteral segmentConfig = "__mac_segment_config";

class LinkerDriver {
public:
  void linkerMain(ArrayRef<const char *> args);

private:
  bool parseArgs(ArrayRef<const char *> args);
  bool addByIndex(StringRef path);
  void addFile(StringRef path);
  void addLibrary(StringRef name);
  void addObject(Obj *o);
  void selectMembers();
  void dropDuplicateGroups();
  bool makeSymbolTable();
  Section *target(const Obj &o, uint32_t symIdx);
  void collectGarbage();
  bool makeSegments();
  bool layout();
  bool applyRelocs();
  bool segmentReloc(const Obj &o, Section *s, const Reloc &r, Section *t,
                    uint32_t off);
  bool finishSegments();
  enum class Ref { Self, Entry, Patch };
  Ref refInto(Section *from, const Reloc &r, Section *to, uint32_t off);
  bool isFunction(Section *s, uint32_t off);
  std::pair<Section *, uint32_t> pointee(const Obj &o, const Reloc &r);
  bool setStack();
  bool setMemoryPlan();
  bool checkMemory();
  void writeOutput();
  std::vector<uint8_t> makeDebugFile();

  std::vector<std::string> inputs; // files and "-l" names, in order
  std::vector<Member> pool;        // the members of all archives, in order
  DenseSet<CachedHashStringRef> defined, wanted;
  std::vector<Section *> placed;
  std::vector<uint8_t> image;
  std::vector<uint32_t> fixups;
  bool inLibrary = false; // addFile reads a -l library

  // --segment-size
  struct Segment {
    std::vector<Section *> sections;
    std::vector<uint8_t> code;
    std::vector<uint32_t> entries; // offsets of the functions with an entry
    uint32_t firstEntry = 0;
    std::vector<std::pair<uint32_t, uint32_t>> patches; // image, code
    std::vector<uint32_t> self, outer;                  // relocations
    std::map<uint32_t, std::vector<uint32_t>> near;     // the same, by page
  };
  // Constants that are loaded with the first segment that uses them.
  struct Page {
    std::vector<uint8_t> data;
    std::vector<uint32_t> self, outer;
    std::map<uint32_t, std::vector<uint32_t>> near;
  };
  std::vector<Page> pages;
  static constexpr uint32_t segmentRecord = 28; // segment68.c's struct segment
  static constexpr uint32_t pageRecord = 20;    // segment68.c's struct page
  uint32_t pageTable = 0;
  static constexpr uint32_t segmentHeader = 28; // segment68.c's struct header
  // The jump tables of switch statements that are part of their function.
  DenseMap<Section *, std::vector<Section *>> attached;
  void attachTables(const DenseSet<Section *> &movable);
  // Who uses a constant: owners, by number, or what stays in the image.
  struct Users {
    std::vector<int> by;
    bool resident = false;
  };
  DenseMap<Section *, Users> usersOf(function_ref<int(Section *)> of);
  void placeConstants();
  bool ownsConstants(Section *s);
  std::vector<Segment> segments;
  // Segment and offset, to the number of the entry in the jump table.
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> entries;
  DenseMap<Obj *, DenseSet<std::pair<uint32_t, uint32_t>>> functionStarts;
  StringMap<Section *> localFunctions;
  uint32_t jumpTable = 0, segmentTable = 0;
  std::vector<uint8_t> dataFork;
  // Where the text, the read-only data, the data and the bss start in the
  // image, and where the bss ends.
  uint64_t kindStart[5] = {};
};

// Read the command line into ctx.arg. Gives false when there is nothing to
// link.
bool LinkerDriver::parseArgs(ArrayRef<const char *> argsArr) {
  SmallVector<const char *, 64> argv(argsArr.begin() + 1, argsArr.end());
  cl::ExpansionContext ectx(saver().getAllocator(), cl::TokenizeGNUCommandLine);
  if (Error e = ectx.expandResponseFiles(argv)) {
    error(toString(std::move(e)));
    return false;
  }
  MacCodeOptTable table;
  unsigned missingIndex, missingCount;
  opt::InputArgList args = table.ParseArgs(argv, missingIndex, missingCount);
  if (missingCount)
    error("missing argument to " + StringRef(args.getArgString(missingIndex)));
  // The table skips an empty argument (a variable that is not set), and a link
  // without that input can seem to work.
  for (const char *arg : argv)
    if (!*arg && llvm::none_of(args, [&](const opt::Arg *a) {
          return llvm::is_contained(a->getValues(), arg);
        }))
      error("an argument is empty: an input needs a name");
  for (const opt::Arg *a : args.filtered(OPT_UNKNOWN)) {
    std::string s = a->getAsString(args), nearest;
    if (table.findNearest(s, nearest) > 1)
      error("unknown argument '" + s + "'");
    else
      error("unknown argument '" + s + "', did you mean '" + nearest + "'");
  }
  if (args.hasArg(OPT_help)) {
    table.printHelp(outs(), "code-ld [options] file...",
                    "LLD linker for classic Mac OS on 68k");
    return false;
  }
  if (args.hasArg(OPT_v, OPT_version)) {
    message(getLLDVersion() + " (classic Mac OS 68k linker)");
    if (args.hasArg(OPT_version))
      return false;
  }

  Config &c = ctx.arg;
  c.verbose = args.hasArg(OPT_verbose);
  c.backgroundOnly = args.hasArg(OPT_background_only);
  c.gc = args.hasFlag(OPT_gc_sections, OPT_no_gc_sections, true);
  c.stackPaint = args.hasArg(OPT_stack_paint);
  c.outputFile = args.getLastArgValue(OPT_o);
  c.mapFile = args.getLastArgValue(OPT_map);
  c.debugFile = args.getLastArgValue(OPT_debug_file);
  c.creator = pef::macRomanOption("--creator",
                                  args.getLastArgValue(OPT_creator, "????"));
  c.type =
      pef::macRomanOption("--type", args.getLastArgValue(OPT_type, "APPL"));
  c.searchPaths = args.getAllArgValues(OPT_L);
  c.codeFile = args.getLastArgValue(OPT_code_out);
  c.segmentOrder = args.getLastArgValue(OPT_segment_order);
  c.segmentTrace = args.hasArg(OPT_segment_trace);
  c.resident = args.getAllArgValues(OPT_resident);
  for (const opt::Arg *a : args.filtered(OPT_segment_size))
    if (StringRef(a->getValue()).getAsInteger(10, c.segmentKB) ||
        c.segmentKB > 16384)
      error("--segment-size " + StringRef(a->getValue()) +
            ": bad segment size");
  for (const opt::Arg *a : args.filtered(OPT_segment_cache))
    if (StringRef(a->getValue()).getAsInteger(10, c.segmentCacheKB) ||
        c.segmentCacheKB > 0x3fffff)
      error("--segment-cache " + StringRef(a->getValue()) +
            ": bad segment cache size");
  if (const opt::Arg *a = args.getLastArg(OPT_code_resource)) {
    auto [type, id] = StringRef(a->getValue()).split(',');
    c.codeResource = pef::fourCC(pef::macRomanOption("--code-resource", type));
    int64_t n;
    if (id.trim().getAsInteger(10, n))
      error("--code-resource needs TYPE,ID");
    else if (!isInt<16>(n))
      error("--code-resource: the ID must be from -32768 to 32767");
    else
      c.codeResourceID = n;
  }
  for (const opt::Arg *a : args.filtered(OPT_size)) {
    uint32_t kb;
    if (StringRef(a->getValue()).getAsInteger(10, kb) || kb > 0x3fffff)
      error("--size " + StringRef(a->getValue()) +
            ": bad memory partition size");
    else
      c.sizeKB = kb;
    c.sizeGiven = true;
  }
  for (const opt::Arg *a : args.filtered(OPT_min_size)) {
    uint32_t kb;
    if (StringRef(a->getValue()).getAsInteger(10, kb) || kb > 0x3fffff)
      error("--min-size " + StringRef(a->getValue()) +
            ": bad memory partition size");
    else
      c.minSizeKB = kb;
  }
  for (const opt::Arg *a : args.filtered(OPT_stack))
    if (StringRef(a->getValue()).getAsInteger(10, c.stack))
      error("--stack " + StringRef(a->getValue()) + ": bad stack size");
  for (const opt::Arg *a : args.filtered(OPT_grp_memory))
    pef::setMemoryOption(a->getOption().getPrefixedName(), a->getValue(),
                         c.memory);
  for (const opt::Arg *a : args.filtered(OPT_INPUT, OPT_l))
    inputs.push_back((a->getOption().matches(OPT_l) ? "-l" : "") +
                     std::string(a->getValue()));
  if (errorCount())
    return false;
  if (c.outputFile.empty() && c.codeFile.empty()) {
    error("no output file: give -o or --code");
    return false;
  }
  if (!c.segmentKB && (!c.segmentOrder.empty() || c.segmentTrace)) {
    error("--segment-order and --segment-trace need --segment-size");
    return false;
  }
  if (c.segmentKB && (!c.codeResource.empty() || !c.codeFile.empty() ||
                      !c.debugFile.empty())) {
    error("--segment-size does not go with --code-resource, --code or "
          "--debug-file");
    return false;
  }
  pef::checkOutputPaths({{"-o", c.outputFile},
                         {"--code", c.codeFile},
                         {"--map", c.mapFile},
                         {"--debug-file", c.debugFile}});
  if (!c.outputFile.empty())
    c.name = pef::macFileName(args.getLastArgValue(OPT_name), c.outputFile);
  if (inputs.empty())
    error("no input files");
  return errorCount() == 0;
}

void LinkerDriver::addObject(Obj *o) {
  ctx.objs.push_back(o);
  for (const Sym &s : o->symbols) {
    if (!s.global())
      continue;
    (s.shndx == SHN_UNDEF ? wanted : defined)
        .insert(CachedHashStringRef(s.name));
  }
}

// Add the members of an archive by its index, and read only what the program
// needs of it: a Mac that links has little memory. False when the archive has
// no index in the GNU format, or is not as it should be: then it is read whole.
bool LinkerDriver::addByIndex(StringRef path) {
  uint64_t fileSize;
  if (sys::fs::file_size(path, fileSize))
    return false;
  Expected<sys::fs::file_t> fdOr = sys::fs::openNativeFileForRead(path);
  if (!fdOr) {
    consumeError(fdOr.takeError());
    return false;
  }
  sys::fs::file_t fd = *fdOr;
  llvm::scope_exit close([&] { (void)sys::fs::closeFile(fd); });

  // The headers of small members are near each other: read them together.
  std::vector<char> window;
  uint64_t windowAt = 0;
  auto read = [&](void *to, size_t size, uint64_t at) {
    if (size > 8192)
      return readAt(fd, to, size, at);
    if (at < windowAt || at + size > windowAt + window.size()) {
      if (at > fileSize || size > fileSize - at)
        return false;
      window.resize(std::min<uint64_t>(8192, fileSize - at));
      windowAt = at;
      if (!readAt(fd, window.data(), window.size(), at)) {
        window.clear();
        return false;
      }
    }
    memcpy(to, window.data() + (at - windowAt), size);
    return true;
  };

  char magic[8];
  if (fileSize < sizeof magic || !read(magic, sizeof magic, 0) ||
      StringRef(magic, sizeof magic) != "!<arch>\n")
    return false;

  std::vector<Member> members;
  DenseMap<uint32_t, size_t> memberAt; // by the place of its header
  std::unique_ptr<WritableMemoryBuffer> index;
  std::string longNames, foreignLabel;
  for (uint64_t pos = 8; pos + 60 <= fileSize;) {
    char h[60];
    uint64_t size;
    if (!read(h, sizeof h, pos) || h[58] != '`' || h[59] != '\n' ||
        StringRef(h + 48, 10).rtrim().getAsInteger(10, size))
      return false;
    uint64_t header = pos, start = pos + 60;
    if (size > fileSize - start)
      return false;
    pos = start + alignTo(size, 2);
    StringRef name = StringRef(h, 16).rtrim();
    if (name == "/") {
      index = WritableMemoryBuffer::getNewUninitMemBuffer(size);
      if (!index || !read(index->getBufferStart(), size, start))
        return false;
      continue;
    }
    if (!index)
      return false;
    if (name == "//") {
      longNames.resize(size);
      if (!read(longNames.data(), size, start))
        return false;
      continue;
    }
    if (name.consume_front("/")) {
      uint64_t at;
      if (name.getAsInteger(10, at) || at >= longNames.size())
        return false;
      name = StringRef(longNames).substr(at).take_until([](char c) {
        return c == '\n';
      });
    }
    name.consume_back("/");
    char m[64];
    size_t have = std::min<uint64_t>(size, sizeof m);
    if (!read(m, have, start))
      return false;
    StringRef first(m, have);
    std::string label = (path + "(" + name + ")").str();
    if (isELF32BE(first)) {
      memberAt[header] = members.size();
      Member member;
      member.label = std::move(label);
      member.library = inLibrary;
      member.file = saver().save(path);
      member.start = start;
      member.size = size;
      members.push_back(std::move(member));
    } else if (foreignLabel.empty() && isForeign(identify_magic(first))) {
      foreignLabel = std::move(label);
    }
  }

  // The index: how many symbols, the place of each one's member, the names.
  if (!index)
    return false;
  StringRef d(index->getBufferStart(), index->getBufferSize());
  uint64_t count = d.size() < 4 ? 0 : read32be(d.data());
  if (d.size() < 4 || count > (d.size() - 4) / 4)
    return false;
  StringRef names = d.substr(4 + 4 * count);
  for (uint64_t i = 0; i < count; ++i) {
    size_t end = names.find('\0');
    if (end == StringRef::npos)
      return false;
    auto it = memberAt.find(read32be(d.data() + 4 + 4 * i));
    if (it != memberAt.end())
      members[it->second].defines.push_back(names.take_front(end));
    names = names.drop_front(end + 1);
  }
  if (!foreignLabel.empty())
    warnForeign(foreignLabel);
  for (Member &m : members)
    if (!m.defines.empty())
      pool.push_back(std::move(m));
  ctx.buffers.push_back(std::move(index));
  return true;
}

void LinkerDriver::addFile(StringRef path) {
  if (addByIndex(path))
    return;
  std::optional<MemoryBufferRef> mb = readFile(path);
  if (!mb)
    return;
  if (identify_magic(mb->getBuffer()) != file_magic::archive) {
    if (Obj *o = readObject(path, *mb))
      addObject(o);
    return;
  }
  Expected<std::unique_ptr<Archive>> aOr = Archive::create(*mb);
  if (!aOr) {
    error(path + ": " + toString(aOr.takeError()));
    return;
  }
  Error err = Error::success();
  bool foreign = false;
  for (const Archive::Child &child : (*aOr)->children(err)) {
    Expected<MemoryBufferRef> member = child.getMemoryBufferRef();
    if (!member) {
      error(path + ": " + toString(member.takeError()));
      continue;
    }
    // Other members, such as the metadata of a Rust library, are not for
    // the linker.
    std::string label =
        (path + "(" + member->getBufferIdentifier() + ")").str();
    file_magic magic = identify_magic(member->getBuffer());
    if (isELF32BE(member->getBuffer())) {
      pool.push_back({label, *member, nullptr, false, inLibrary});
    } else if (isForeign(magic)) {
      if (!foreign)
        warnForeign(label);
      foreign = true;
    }
  }
  if (err)
    error(path + ": " + toString(std::move(err)));
  ctx.archives.push_back(std::move(*aOr));
}

void LinkerDriver::addLibrary(StringRef name) {
  for (const std::string &dir : ctx.arg.searchPaths) {
    SmallString<128> p(dir);
    sys::path::append(p, "lib" + name + ".a");
    if (sys::fs::exists(p)) {
      inLibrary = true;
      addFile(p);
      inLibrary = false;
      return;
    }
  }
  error("unable to find library -l" + name);
}

// Link the archive members that the program needs. A member is linked when
// it defines a symbol that the objects linked so far refer to and none of
// them defines, until no more members are needed. The archives are searched
// together, each time from the first one: members may refer to each other in
// any order, and a symbol that two archives define (memcpy in the C library
// and in the runtime library) comes from the first.
//
// Unlike in the ELF linker, a weak reference links a member too: the C
// library refers so to parts of itself that a program gets when they exist.
void LinkerDriver::selectMembers() {
  for (bool changed = true; changed;) {
    changed = false;
    for (Member &m : pool) {
      if (m.linked)
        continue;
      bool indexed = !m.file.empty();
      if (!indexed && !m.obj && !(m.obj = readObject(m.label, m.mb)))
        return;
      auto isNeeded = [&](StringRef name) {
        CachedHashStringRef key(name);
        return wanted.count(key) && !defined.count(key);
      };
      bool needed =
          indexed ? llvm::any_of(m.defines, isNeeded)
                  : llvm::any_of(m.obj->symbols, [&](const Sym &s) {
                      return s.global() && s.shndx != SHN_UNDEF &&
                             isNeeded(s.name);
                    });
      if (!needed)
        continue;
      if (indexed) {
        auto mbOrErr = MemoryBuffer::getFileSlice(m.file, m.size, m.start);
        if (std::error_code ec = mbOrErr.getError()) {
          error("cannot read " + m.label + ": " + ec.message());
          return;
        }
        m.mb = (*mbOrErr)->getMemBufferRef();
        ctx.buffers.push_back(std::move(*mbOrErr));
        if (!(m.obj = readObject(m.label, m.mb)))
          return;
      }
      if (ctx.arg.verbose)
        message("linking " + m.label);
      m.obj->library = m.library;
      addObject(m.obj);
      m.linked = true;
      changed = true;
      break;
    }
  }
}

// Keep the first copy of each COMDAT group and remove the others.
void LinkerDriver::dropDuplicateGroups() {
  StringSet<> seen;
  for (Obj *o : ctx.objs) {
    for (auto &[symIdx, members] : o->groups) {
      StringRef sig;
      if (symIdx < o->symbols.size()) {
        const Sym &s = o->symbols[symIdx];
        sig = s.name;
        // The symbol of a section has no name: the section's is meant.
        if (sig.empty() && s.shndx < o->secNames.size())
          sig = o->secNames[s.shndx];
      }
      if (seen.insert(sig).second)
        continue;
      for (uint32_t i : members)
        if (i < o->byIndex.size() && o->byIndex[i])
          o->byIndex[i]->removed = true;
    }
  }
}

// Choose the definition of each global name. A strong definition replaces a
// weak one; two strong ones are an error. A symbol in a section that was
// removed (a duplicate COMDAT group) is left out, since the kept copy
// defines it too. So is a weak definition of a common symbol, which is the
// stronger of the two in ELF.
bool LinkerDriver::makeSymbolTable() {
  StringSet<> commons;
  for (Obj *o : ctx.objs)
    for (const Sym &sym : o->symbols)
      if (sym.bind == STB_GLOBAL && sym.shndx == secCommon)
        commons.insert(sym.name);
  for (Obj *o : ctx.objs) {
    for (const Sym &sym : o->symbols) {
      if (!sym.global() || sym.shndx == SHN_UNDEF || sym.shndx == secCommon)
        continue;
      if (sym.bind == STB_WEAK && commons.contains(sym.name))
        continue;
      Section *sec = nullptr;
      if (sym.shndx != secAbs) {
        sec = o->section(sym.shndx);
        if (!sec)
          continue;
      }
      auto [it, isNew] = ctx.defIndex.try_emplace(sym.name, ctx.defs.size());
      if (isNew) {
        ctx.defs.push_back({sym.name, sym.bind, &sym, sec});
        continue;
      }
      Def &old = ctx.defs[it->second];
      if (sym.bind == STB_WEAK)
        continue;
      if (old.bind == STB_GLOBAL) {
        error("duplicate symbol: " + sym.name + "\n>>> defined in " + o->path);
        return false;
      }
      old = {sym.name, sym.bind, &sym, sec};
    }
  }
  return true;
}

// The section that a relocation's symbol is in, or null.
Section *LinkerDriver::target(const Obj &o, uint32_t symIdx) {
  if (symIdx >= o.symbols.size())
    return nullptr;
  const Sym &sym = o.symbols[symIdx];
  if (sym.global()) {
    Def *d = ctx.def(sym.name);
    return d ? d->sec : nullptr;
  }
  return o.section(sym.shndx);
}

// Mark the sections the program reaches and remove the others. The roots are
// __start, the constructor and destructor tables and the sections that ask to
// stay (without --gc-sections, every section). A frame description is kept when
// its function is, and then keeps its LSDA and its CIE, with the personality
// function.
void LinkerDriver::collectGarbage() {
  std::vector<Section *> work;
  auto mark = [&](Section *s) {
    if (s && !s->live) {
      s->live = true;
      work.push_back(s);
    }
  };
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections)
      if (!s->removed &&
          (!ctx.arg.gc || s->retain || s->name.starts_with(".init_array") ||
           s->name.starts_with(".fini_array") ||
           s->name.starts_with(".preinit_array") || s->name == ".text.__start"))
        mark(s);
  if (Def *d = ctx.def("__start"))
    mark(d->sec);
  if (ctx.arg.segmentKB)
    for (StringRef name : {segmentFault, segmentConfig})
      if (Def *d = ctx.def(name))
        mark(d->sec);

  for (;;) {
    while (!work.empty()) {
      Section *s = work.back();
      work.pop_back();
      if (s->name == ".eh_frame")
        continue; // its records are marked below
      for (const Reloc &r : s->relocs)
        if (r.type != R_68K_NONE)
          mark(target(*s->obj, r.sym));
    }
    bool more = false;
    for (Obj *o : ctx.objs) {
      for (Section *sec : o->sections) {
        if (sec->removed)
          continue;
        for (EhRecord &rec : sec->fdes) {
          if (rec.live || rec.cie < 0 || rec.relocs.empty())
            continue;
          Section *fn = target(*o, rec.relocs[0].sym);
          if (!fn || !fn->live)
            continue;
          for (EhRecord *r : {&rec, &sec->fdes[rec.cie]}) {
            if (r->live)
              continue;
            r->live = true;
            more = true;
            for (const Reloc &rel : r->relocs)
              if (Section *t = target(*o, rel.sym); t != sec)
                mark(t);
          }
          sec->live = true;
        }
      }
    }
    if (work.empty() && !more)
      break;
  }

  for (Obj *o : ctx.objs) {
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      if (!s->live) {
        s->removed = true;
        continue;
      }
      // (A section that holds only the terminator, as crtend.o has, becomes
      // empty: the linker writes one terminator after all of them.)
      if (s->name != ".eh_frame")
        continue;
      // Keep only the live records. The CIE pointer of an FDE is the
      // distance back to its CIE, so it is computed again, and the
      // relocations move with their records.
      std::vector<uint8_t> out;
      std::vector<Reloc> relocs;
      std::vector<uint32_t> newOff(s->fdes.size());
      for (size_t i = 0; i < s->fdes.size(); ++i) {
        const EhRecord &rec = s->fdes[i];
        if (!rec.live)
          continue;
        uint32_t at = out.size();
        newOff[i] = at;
        out.insert(out.end(), s->data.begin() + rec.off,
                   s->data.begin() + rec.off + rec.size);
        if (rec.cie >= 0)
          write32be(&out[at + 4], at + 4 - newOff[rec.cie]);
        for (Reloc r : rec.relocs) {
          r.off = r.off - rec.off + at;
          relocs.push_back(r);
        }
      }
      s->rebuilt = std::move(out);
      s->data = s->rebuilt;
      s->size = s->rebuilt.size();
      s->relocs = std::move(relocs);
    }
  }
}

// Whether an offset in a code section is the start of a function.
bool LinkerDriver::isFunction(Section *s, uint32_t off) {
  if (off == 0)
    return true;
  auto [it, isNew] = functionStarts.try_emplace(s->obj);
  if (isNew)
    for (const Sym &sym : s->obj->symbols)
      if (sym.type == STT_FUNC)
        it->second.insert({sym.shndx, sym.value});
  return it->second.count({s->index, off});
}

// Where a relocation of an object points: the section and the offset in it.
// (A common, absolute or undefined symbol has no section.)
std::pair<Section *, uint32_t> LinkerDriver::pointee(const Obj &o,
                                                     const Reloc &r) {
  if (r.type == R_68K_NONE || r.sym >= o.symbols.size())
    return {nullptr, 0};
  const Sym &sym = o.symbols[r.sym];
  if (sym.global()) {
    Def *d = ctx.def(sym.name);
    if (!d || !d->sec)
      return {nullptr, 0};
    return {d->sec, d->sym->value + r.addend};
  }
  return {sym.shndx < SHN_LORESERVE ? o.section(sym.shndx) : nullptr,
          sym.value + r.addend};
}

// Whether a section holds constants that can be loaded with a segment.
bool LinkerDriver::ownsConstants(Section *s) {
  return s->kind == Kind::Rodata && !s->removed && s->live &&
         !s->obj->library && s->name != ".eh_frame" && s->align <= 4 &&
         llvm::all_of(s->relocs, [](const Reloc &r) {
           return r.type == R_68K_NONE ||
                  (r.type == R_68K_32 && r.off % 2 == 0);
         });
}

// Find the jump tables of switch statements: constants with addresses inside
// one function, and no user but that function. They go into its segment.
void LinkerDriver::attachTables(const DenseSet<Section *> &movable) {
  DenseMap<Section *, Section *> user; // null: more than one
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      for (const Reloc &r : s->relocs)
        if (Section *t = pointee(*o, r).first; t && t->kind == Kind::Rodata) {
          auto [it, isNew] = user.try_emplace(t, s);
          if (!isNew && it->second != s)
            it->second = nullptr;
        }
    }
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections) {
      Section *f = user.lookup(s);
      if (!f || f->kind != Kind::Text || !movable.count(f) || !ownsConstants(s))
        continue;
      bool inside = false, elsewhere = false;
      for (const Reloc &r : s->relocs)
        if (auto [t, off] = pointee(*o, r);
            t && t->kind == Kind::Text && !isFunction(t, off))
          (t == f ? inside : elsewhere) = true;
      if (inside && !elsewhere)
        attached[f].push_back(s);
    }
}

// Find who uses each constant that can be loaded, directly or through other
// constants. The function gives the number of a code section or of a jump
// table in it, or -1 for what stays in the image.
DenseMap<Section *, LinkerDriver::Users>
LinkerDriver::usersOf(function_ref<int(Section *)> of) {
  constexpr size_t many = 24; // with more users it stays in the image
  DenseMap<Section *, Users> users;
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections)
      if (of(s) < 0 && ownsConstants(s))
        users[s];
  SmallVector<Section *, 0> todo;
  auto use = [&](Section *from, const Users &u) {
    for (const Reloc &r : from->relocs) {
      auto [t, off] = pointee(*from->obj, r);
      auto it = t ? users.find(t) : users.end();
      if (it == users.end() || t == from || it->second.resident)
        continue;
      Users &v = it->second;
      size_t before = v.by.size();
      if (!u.resident)
        for (int n : u.by)
          if (auto at = llvm::lower_bound(v.by, n); at == v.by.end() || *at != n)
            v.by.insert(at, n);
      if (u.resident || v.by.size() > many) {
        v.resident = true;
        v.by.clear();
      } else if (v.by.size() == before) {
        continue;
      }
      todo.push_back(t);
    }
  };
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      auto it = users.find(s);
      if (it == users.end()) {
        int n = of(s);
        use(s, n < 0 ? Users{{}, true} : Users{{n}, false});
        continue;
      }
      // An address inside a function that is not a jump table of its own.
      for (const Reloc &r : s->relocs)
        if (auto [t, off] = pointee(*o, r);
            t && t->kind == Kind::Text && of(t) >= 0 && !isFunction(t, off)) {
          it->second = {{}, true};
          todo.push_back(s);
          break;
        }
    }
  while (!todo.empty()) {
    Section *s = todo.pop_back_val();
    Users u = users[s];
    use(s, u);
  }
  return users;
}

// Put the constants that only segments use into pages: one for each segment,
// for what it alone uses, and small ones for what several share. A page is
// loaded with the first segment that needs it, and stays: a pointer to a
// constant may be anywhere.
void LinkerDriver::placeConstants() {
  constexpr uint32_t least = 512, most = 2048;
  DenseMap<Section *, Users> users =
      usersOf([](Section *s) { return s->segment; });
  std::vector<std::pair<Section *, const Users *>> list;
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections)
      if (auto it = users.find(s); it != users.end() && !it->second.by.empty())
        list.push_back({s, &it->second});
  llvm::stable_sort(list, [](const auto &a, const auto &b) {
    if ((a.second->by.size() == 1) != (b.second->by.size() == 1))
      return a.second->by.size() == 1;
    return a.second->by < b.second->by;
  });
  const std::vector<int> *last = nullptr;
  for (auto [s, u] : list) {
    bool same = last && *last == u->by, alone = u->by.size() == 1;
    size_t size = pages.empty() ? 0 : pages.back().data.size();
    if (!same && (alone || !last || last->size() == 1 || size >= least))
      pages.emplace_back();
    else if (!alone && size && size + s->size > most)
      pages.emplace_back();
    last = &u->by;
    std::vector<uint8_t> &c = pages.back().data;
    s->page = pages.size() - 1;
    s->addr = alignUp(c.size(), std::max<uint32_t>(s->align, 1));
    c.resize(s->addr);
    c.insert(c.end(), s->data.begin(), s->data.end());
  }
}

// How a reference into a segment is made.
//  Self: within the segment, relocated with it.
//  Entry: through the jump table.
//  Patch: the runtime writes the address into the image when it loads the
//         segment. This is for the jump tables of switch statements, which
//         only their own function reads.
LinkerDriver::Ref LinkerDriver::refInto(Section *from, const Reloc &r,
                                        Section *to, uint32_t off) {
  if (to->kind != Kind::Text) // a jump table that is in its function's segment
    return Ref::Self;
  if (from->kind != Kind::Text && from->segment >= 0)
    return isFunction(to, off) ? Ref::Entry : Ref::Self;
  if (from->kind == Kind::Text) {
    if (from->segment == to->segment) {
      // A call or jump: jsr or jmp with an absolute address. The address of
      // a function is its entry everywhere, so that it stays good.
      uint16_t op = r.off >= 2 ? read16be(&from->data[r.off - 2]) : 0;
      // --segment-trace: calls of other functions use the entry too, so that
      // the runtime sees each function's first call.
      bool call = op == 0x4eb9 || op == 0x4ef9;
      if (!isFunction(to, off) ||
          (call && (from == to || !ctx.arg.segmentTrace)))
        return Ref::Self;
    }
    return Ref::Entry;
  }
  return isFunction(to, off) ? Ref::Entry : Ref::Patch;
}

// Put the program's code into segments. Resident are the libraries given
// with -l, the code with frame descriptions (the unwinder needs it in one
// place), what --resident names, what is reached with a PC-relative
// reference, and what the function that loads a segment can reach: the
// program may have memcpy or a division of its own, which that function gets
// in place of a library's, and which would need itself to be loaded.
bool LinkerDriver::makeSegments() {
  const Config &c = ctx.arg;
  if (!c.segmentKB)
    return true;
  for (StringRef name : {segmentFault, segmentConfig})
    if (Def *d = ctx.def(name); !d || !d->sec) {
      error("--segment-size needs the C library (its " + name + ")");
      return false;
    }
  std::vector<GlobPattern> globs;
  for (const std::string &g : c.resident) {
    Expected<GlobPattern> p = GlobPattern::create(g);
    if (!p) {
      error("--resident " + g + ": " + toString(p.takeError()));
      return false;
    }
    globs.push_back(std::move(*p));
  }
  DenseSet<Section *> keep;
  if (Def *d = ctx.def("__start"))
    keep.insert(d->sec);
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      for (const EhRecord &rec : s->fdes)
        if (rec.live && rec.cie >= 0 && !rec.relocs.empty())
          keep.insert(target(*o, rec.relocs[0].sym));
      for (const Reloc &r : s->relocs)
        if (r.type != R_68K_32 && r.type != R_68K_NONE)
          if (Section *t = pointee(*o, r).first; t && t != s) {
            keep.insert(t);
            keep.insert(s);
          }
    }
  auto named = [&](StringRef name) {
    return llvm::any_of(globs, [&](GlobPattern &g) { return g.match(name); });
  };
  if (!globs.empty()) {
    for (const Def &d : ctx.defs)
      if (d.sec && named(d.name))
        keep.insert(d.sec);
    for (Obj *o : ctx.objs)
      for (const Sym &sym : o->symbols)
        if (!sym.global() && sym.type == STT_FUNC &&
            sym.shndx < SHN_LORESERVE && named(sym.name))
          if (Section *s = o->section(sym.shndx))
            keep.insert(s);
  }
  // But not __start, whose address it takes, nor main: they lead everywhere.
  DenseSet<Section *> reached;
  for (StringRef name : {"__start", "main"})
    if (Def *d = ctx.def(name); d && d->sec)
      reached.insert(d->sec);
  SmallVector<Section *, 0> todo{ctx.def(segmentFault)->sec};
  while (!todo.empty()) {
    Section *s = todo.pop_back_val();
    if (!s || !reached.insert(s).second)
      continue;
    keep.insert(s);
    for (const Reloc &r : s->relocs)
      if (r.type != R_68K_NONE)
        todo.push_back(pointee(*s->obj, r).first);
  }

  // A table that the program itself has of addresses inside a function (labels
  // as values): the program can keep such an address for the next call, by
  // when the segment may be somewhere else. The compiler's own tables, of
  // switch statements, have no symbol.
  for (Obj *o : ctx.objs) {
    DenseSet<uint32_t> named;
    for (const Sym &sym : o->symbols)
      if (sym.type == STT_OBJECT)
        named.insert(sym.shndx);
    for (Section *s : o->sections) {
      if (s->removed || s->kind == Kind::Text || !named.count(s->index))
        continue;
      for (const Reloc &r : s->relocs)
        if (auto [t, off] = pointee(*o, r); t && t->kind == Kind::Text &&
                                            !o->library && !isFunction(t, off))
          if (keep.insert(t).second && c.verbose)
            message(t->name + " stays in memory: " + s->name +
                    " has addresses inside it");
    }
  }

  std::vector<Section *> order;
  DenseSet<Section *> taken;
  auto add = [&](Section *s) {
    if (s && !s->removed && s->live && s->kind == Kind::Text &&
        !s->obj->library && !keep.count(s) && taken.insert(s).second)
      order.push_back(s);
  };
  if (!c.segmentOrder.empty()) {
    std::optional<MemoryBufferRef> mb = readFile(c.segmentOrder);
    if (!mb)
      return false;
    SmallVector<StringRef, 0> names;
    mb->getBuffer().split(names, '\n', -1, false);
    for (StringRef n : names) {
      if (Def *d = ctx.def(n.trim())) {
        add(d->sec);
        continue;
      }
      // A local name: "file.o:name" as the map file has it.
      auto it = localFunctions.find(n.trim());
      if (localFunctions.empty()) {
        for (Obj *o : ctx.objs)
          for (const Sym &sym : o->symbols)
            if (!sym.global() && sym.type == STT_FUNC &&
                sym.shndx < SHN_LORESERVE)
              localFunctions.try_emplace(sym.name, o->section(sym.shndx));
        it = localFunctions.find(n.trim());
      }
      if (it != localFunctions.end())
        add(it->second);
    }
  }
  size_t ordered = order.size();
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections)
      add(s);

  attachTables(taken);
  // A function with many constants of its own comes last and begins a segment,
  // so that they are not loaded for the sake of another function. (Those that
  // --segment-order names stay in their place.)
  DenseMap<Section *, int> number;
  for (auto [i, s] : llvm::enumerate(order)) {
    number[s] = i;
    for (Section *t : attached.lookup(s))
      number[t] = i;
  }
  std::vector<uint32_t> constants(order.size());
  for (auto &[s, u] : usersOf([&](Section *s) {
         auto it = number.find(s);
         return it == number.end() ? -1 : it->second;
       }))
    if (u.by.size() == 1)
      constants[u.by[0]] += s->size;
  auto heavy = [&](Section *s) { return constants[number[s]] >= 4096; };
  std::stable_partition(order.begin() + ordered, order.end(),
                        [&](Section *s) { return !heavy(s); });
  uint32_t limit = c.segmentKB * 1024;
  for (auto [i, s] : llvm::enumerate(order)) {
    uint32_t align = std::max<uint32_t>(s->align, 4), size = s->size;
    const std::vector<Section *> tables = attached.lookup(s);
    for (Section *t : tables)
      size = alignUp(size, 4) + t->size;
    if (segments.empty() || i == ordered || (i > ordered && heavy(s)) ||
        alignUp(segments.back().code.size(), align) + size > limit)
      segments.emplace_back();
    Segment &g = segments.back();
    auto put = [&](Section *s, uint32_t align) {
      s->addr = alignUp(g.code.size(), align);
      s->segment = segments.size() - 1;
      s->placed = true;
      g.code.resize(s->addr);
      g.code.insert(g.code.end(), s->data.begin(), s->data.end());
      g.sections.push_back(s);
    };
    put(s, align);
    for (Section *t : tables)
      put(t, 4);
  }
  placeConstants();
  if (segments.size() > 0xffff) {
    error("more than 65535 segments: give a larger --segment-size");
    return false;
  }

  // The jump table: an entry for each function that is called from outside
  // its segment or whose address is taken.
  for (Obj *o : ctx.objs)
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      for (const Reloc &r : s->relocs) {
        auto [t, off] = pointee(*o, r);
        if (t && t->segment >= 0 && refInto(s, r, t, off) == Ref::Entry)
          entries.insert({{(uint32_t)t->segment, t->addr + off}, 0});
      }
    }
  uint32_t n = 0;
  for (auto &[key, index] : entries) {
    Segment &g = segments[key.first];
    if (g.entries.empty())
      g.firstEntry = n;
    g.entries.push_back(key.second);
    index = n++;
  }
  return true;
}

// Which constructor or destructor table a section is part of: 0 none,
// 1 .preinit_array, 2 .init_array, 3 .fini_array. A name that only begins
// with the table's (picolibc's .fini_array_onexit) is part of it too.
int tableOf(StringRef name) {
  int n = 0;
  for (StringRef t : {".preinit_array", ".init_array", ".fini_array"}) {
    ++n;
    if (name.starts_with(t))
      return n;
  }
  return 0;
}

// The priority of a table section, from the digits its name ends in
// (.init_array.101), or 65536; after those (65537) a section whose name only
// begins with the table's, such as picolibc's .fini_array_onexit (the
// function that runs the atexit list). GNU linker scripts put those last
// (KEEP (*(.fini_array*)) after the sorted ones), so that __libc_fini_array,
// which walks the table backwards, runs the atexit functions before the
// destructors.
uint64_t priorityOf(StringRef name) {
  for (StringRef t : {".preinit_array", ".init_array", ".fini_array"})
    if (name.starts_with(t) && name != t && name.substr(t.size(), 1) != ".")
      return 65537;
  StringRef tail = name.substr(name.rfind('.') + 1);
  uint64_t p;
  if (tail.empty() || !llvm::all_of(tail, isDigit) || tail.getAsInteger(10, p))
    return 65536;
  return p;
}

// Lay out the image: text, read-only data, data, then bss and the common
// symbols, and give every symbol its address.
bool LinkerDriver::layout() {
  uint64_t pos = 0;
  uint64_t tables[4][2] = {};
  uint64_t ehStart = 0, ehEnd = 0;
  auto place = [&](Section *s, bool align) {
    if (align)
      pos = alignUp(pos, s->align);
    s->addr = pos;
    s->placed = true;
    pos += s->size;
    placed.push_back(s);
  };
  auto each = [&](function_ref<void(Section *)> fn) {
    for (Obj *o : ctx.objs)
      for (Section *s : o->sections)
        if (!s->removed && s->segment < 0 && s->page < 0)
          fn(s);
  };

  for (Kind kind : {Kind::Text, Kind::Rodata, Kind::Data, Kind::Bss}) {
    kindStart[(int)kind] = pos;
    if (kind == Kind::Data) {
      // The tables come first, each in one piece and by priority.
      for (int t = 1; t <= 3; ++t) {
        std::vector<Section *> secs;
        each([&](Section *s) {
          if (s->kind == Kind::Data && tableOf(s->name) == t)
            secs.push_back(s);
        });
        llvm::stable_sort(secs, [](const Section *a, const Section *b) {
          return priorityOf(a->name) < priorityOf(b->name);
        });
        pos = alignUp(pos, 4);
        tables[t][0] = pos;
        for (Section *s : secs)
          place(s, false);
        tables[t][1] = pos;
      }
    }
    each([&](Section *s) {
      if (s->kind == kind && !s->placed && s->name != ".eh_frame")
        place(s, true);
    });
    if (kind == Kind::Rodata) {
      // Every .eh_frame in one piece, and a zero word that ends it. Zeros
      // between the pieces would end it too, so there is no other alignment.
      pos = alignUp(pos, 4);
      ehStart = pos;
      each([&](Section *s) {
        if (s->name == ".eh_frame" && !s->placed)
          place(s, false);
      });
      ehEnd = pos;
      pos += 4;
    }
    if (kind == Kind::Data) {
      pos = alignUp(pos, 4);
      jumpTable = pos;
      pos += 8 * entries.size();
      segmentTable = pos;
      pos += segmentRecord * segments.size();
      pageTable = pos;
      pos += pageRecord * pages.size();
    }
  }

  ctx.setValue("__eh_frame_start", true, ehStart);
  ctx.setValue("__eh_frame_end", true, ehEnd);
  ctx.setValue("__preinit_array_start", true, tables[1][0]);
  ctx.setValue("__preinit_array_end", true, tables[1][1]);
  ctx.setValue("__init_array_start", true, tables[2][0]);
  ctx.setValue("__init_array_end", true, tables[2][1]);
  ctx.setValue("__fini_array_start", true, tables[3][0]);
  ctx.setValue("__fini_array_end", true, tables[3][1]);
  ctx.setValue("__bothinit_array_start", true, tables[1][0]);
  ctx.setValue("__bothinit_array_end", true, tables[2][1]);
  // No .eh_frame_hdr: the unwinder then searches .eh_frame itself.
  ctx.setValue("__eh_frame_hdr_start", false, 0);
  ctx.setValue("__eh_frame_hdr_end", false, 0);
  for (const Def &d : ctx.defs) {
    if (ctx.value(d.name)) {
      error("duplicate symbol: " + d.name + "\n>>> defined by the linker");
      return false;
    }
    if (!d.sec) {
      ctx.setValue(d.name, false, d.sym->value);
    } else if (d.sec->segment >= 0) {
      // Its entry in the jump table, when it has one.
      auto it = entries.find(
          {(uint32_t)d.sec->segment, d.sec->addr + d.sym->value});
      if (it != entries.end())
        ctx.setValue(d.name, true, jumpTable + 8 * it->second);
    }
    else if (d.sec->placed)
      ctx.setValue(d.name, true, (uint64_t)d.sec->addr + d.sym->value);
  }

  // Common symbols go at the end of bss, by name.
  std::map<StringRef, std::pair<uint32_t, uint32_t>> commons;
  for (Obj *o : ctx.objs) {
    for (const Sym &s : o->symbols) {
      if (!s.global() || s.shndx != secCommon)
        continue;
      auto it = commons.try_emplace(s.name, 0, 1).first;
      it->second.first = std::max(it->second.first, s.size);
      it->second.second = std::max(it->second.second, s.value);
    }
  }
  // LLVM gives large arrays an alignment of 16 of its own accord. More than
  // that is something the program asked for.
  bool warned = false;
  auto checkAlign = [&](const Twine &what, uint32_t align, uint32_t size) {
    if (align <= 16 || !size || warned)
      return;
    warned = true;
    warn(what + " needs an alignment of " + Twine(align) +
         " bytes, but Mac OS aligns a code resource to 4 at the most");
  };
  for (auto &[name, c] : commons) {
    if (ctx.value(name))
      continue;
    checkAlign("the common symbol " + name, c.second, c.first);
    pos = alignUp(pos, c.second);
    ctx.setValue(name, true, pos);
    pos += c.first;
  }

  // The table of pointers goes after bss, where __start finds it.
  pos = alignUp(pos, 4);
  if (pos > 0x7fffffff) {
    error("the image is too large");
    return false;
  }
  ctx.setValue("__reloc_table", false, pos);
  kindStart[4] = pos;
  image.assign(pos, 0);
  // (An executable section without contents is in the text, and stays zero.)
  for (Section *s : placed) {
    if (!s->data.empty())
      memcpy(&image[s->addr], s->data.data(), s->data.size());
    checkAlign(s->obj->path + ": " + s->name, s->align, s->size);
  }
  return true;
}

// Apply a relocation that is in a segment or points into one.
bool LinkerDriver::segmentReloc(const Obj &o, Section *s, const Reloc &r,
                                Section *t, uint32_t off) {
  auto bad = [&](const Twine &what) {
    error(o.path + ": " + s->name + "+0x" + utohexstr(r.off, true) + ": " +
          what);
    return false;
  };
  bool inSegment = s->segment >= 0 || s->page >= 0;
  std::vector<uint8_t> &out = s->segment >= 0 ? segments[s->segment].code
                              : s->page >= 0  ? pages[s->page].data
                                              : image;
  uint32_t at = s->addr + r.off;
  if (r.off + 4 > s->size && r.type == R_68K_32)
    return bad("relocation outside the section's contents");
  if (r.type != R_68K_32) {
    // Only within one section: makeSegments keeps the others resident.
    int64_t d = (int64_t)off - r.off;
    if (t != s)
      return bad("PC-relative reference out of a segment");
    if (r.type == R_68K_PC32 || r.type == R_68K_PLT32)
      write32be(&out[at], d);
    else if ((r.type == R_68K_PC16 || r.type == R_68K_PLT16) && isInt<16>(d))
      write16be(&out[at], d);
    else if ((r.type == R_68K_PC8 || r.type == R_68K_PLT8) && isInt<8>(d))
      out[at] = d;
    else
      return bad("the reference does not fit, or has an unknown type");
    return true;
  }
  if (at & 1 && inSegment)
    return bad("a pointer at an odd address in a segment");
  if (t && t->page >= 0) {
    if (!inSegment)
      return bad("reference to constants that are not in the image");
    write32be(&out[at], t->addr + off);
    if (s->page == t->page)
      pages[s->page].self.push_back(at);
    else if (s->page >= 0)
      pages[s->page].near[t->page].push_back(at);
    else
      segments[s->segment].near[t->page].push_back(at);
    return true;
  }
  if (t && t->segment >= 0) {
    switch (refInto(s, r, t, off)) {
    case Ref::Self:
      write32be(&out[at], t->addr + off);
      segments[s->segment].self.push_back(at);
      return true;
    case Ref::Patch:
      segments[t->segment].patches.push_back({at, t->addr + off});
      return true;
    case Ref::Entry: {
      auto it = entries.find({(uint32_t)t->segment, t->addr + off});
      if (it == entries.end())
        return bad("no jump table entry");
      write32be(&out[at], jumpTable + 8 * it->second);
      break;
    }
    }
  } else if (t) {
    if (!t->placed)
      return bad("reference to a removed section");
    write32be(&out[at], t->addr + off);
  } else {
    const Sym &sym = o.symbols[r.sym];
    Value *v = sym.global() ? ctx.value(sym.name) : nullptr;
    if (sym.global() && !v && sym.bind != STB_WEAK) {
      error("undefined symbol: " + sym.name + "\n>>> referenced by " + o.path);
      return false;
    }
    write32be(&out[at], (v ? v->value : sym.global() ? 0 : sym.value) +
                            r.addend);
    if (!v || !v->rel)
      return true;
  }
  if (s->segment >= 0)
    segments[s->segment].outer.push_back(at);
  else if (s->page >= 0)
    pages[s->page].outer.push_back(at);
  else
    fixups.push_back(at);
  return true;
}

// Write the jump table, the table of segments and the data fork. A segment
// in the data fork is
//
//   4 bytes  'SEG8'
//   6 longs  the size of the code; the number of entries and of patches; the
//            bytes of the first two lists of relocations; the number of pages
//            of constants that it refers to
//   code     (a multiple of 4 bytes)
//   entries  a long each: the function's offset in the code
//   patches  two longs each: an offset in the image, and one in the code
//   pages    two shorts each: the page's number, and the bytes of its list
//   lists    the pointers to add the segment's address to, those to add the
//            image's address to, and those for each of the pages: a byte with
//            the distance from the last one in words, or 255 and the distance
//            in three bytes
//
// After the segments come the pages of constants: 'CON8', the bytes of the
// first two lists, the constants (a multiple of 4 bytes), and the pages and
// the lists as above.
bool LinkerDriver::finishSegments() {
  Value *config = ctx.value(segmentConfig), *fault = ctx.value(segmentFault);
  if (!config || read32be(&image[config->value]) != 0x53454738) {
    error(segmentConfig + " does not start with its magic number");
    return false;
  }
  auto pointer = [&](uint32_t at, uint32_t to) {
    write32be(&image[at], to);
    fixups.push_back(at);
  };
  auto list = [](std::vector<uint32_t> &v) {
    llvm::sort(v);
    std::vector<uint8_t> out;
    uint32_t last = 0;
    for (uint32_t at : v) {
      uint32_t d = (at - last) / 2;
      last = at;
      if (d < 255) {
        out.push_back(d);
      } else {
        out.insert(out.end(), {255, uint8_t(d >> 16), uint8_t(d >> 8),
                               uint8_t(d)});
      }
    }
    return out;
  };
  auto put = [&](uint32_t v) {
    dataFork.resize(dataFork.size() + 4);
    write32be(&dataFork[dataFork.size() - 4], v);
  };
  auto append = [&](const std::vector<uint8_t> &v) {
    dataFork.insert(dataFork.end(), v.begin(), v.end());
  };
  // The pages that a segment or a page refers to, and all the lists.
  auto putLists = [&](std::vector<uint32_t> &self, std::vector<uint32_t> &outer,
                      std::map<uint32_t, std::vector<uint32_t>> &near) {
    std::vector<uint8_t> lists;
    for (auto &[page, at] : near) {
      std::vector<uint8_t> l = list(at);
      if (page > 0xffff || l.size() > 0xffff)
        error("too many constants for --segment-size");
      put(page << 16 | l.size());
      lists.insert(lists.end(), l.begin(), l.end());
    }
    append(list(self));
    append(list(outer));
    append(lists);
  };
  uint32_t largest = 0, constantBytes = 0;
  for (size_t i = 0; i < segments.size(); ++i) {
    Segment &g = segments[i];
    g.code.resize(alignUp(g.code.size(), 4));
    std::vector<uint8_t> self = list(g.self), outer = list(g.outer);
    uint32_t start = dataFork.size();
    put(0x53454738); // 'SEG8'
    put(g.code.size());
    put(g.entries.size());
    put(g.patches.size());
    put(self.size());
    put(outer.size());
    put(g.near.size());
    dataFork.insert(dataFork.end(), g.code.begin(), g.code.end());
    for (uint32_t off : g.entries)
      put(off);
    for (auto [at, off] : g.patches) {
      put(at);
      put(off);
    }
    putLists(g.self, g.outer, g.near);
    uint32_t size = dataFork.size() - start;
    dataFork.resize(alignUp(dataFork.size(), 4));
    uint32_t kept =
        g.code.size() + 4 * g.entries.size() + 8 * g.patches.size();
    // The size of a block is that of the largest segment, but for the few with
    // a large function or many patches, which get blocks of their own size.
    if (kept <= ctx.arg.segmentKB * (1024 + 1024 / 16))
      largest = std::max(largest, kept);

    uint32_t rec = segmentTable + segmentRecord * i;
    write32be(&image[rec], start);
    write32be(&image[rec + 4], size);
    write32be(&image[rec + 8], kept);
    pointer(rec + 12, jumpTable + 8 * g.firstEntry);
    write32be(&image[rec + 24], g.near.size());
    for (size_t k = 0; k < g.entries.size(); ++k) {
      uint32_t e = jumpTable + 8 * (g.firstEntry + k);
      write16be(&image[e], 0x4eb9);
      pointer(e + 2, fault->value);
      write16be(&image[e + 6], i);
    }
  }
  for (auto [i, p] : llvm::enumerate(pages)) {
    uint32_t rec = pageTable + pageRecord * i, start = dataFork.size();
    p.data.resize(alignUp(p.data.size(), 4));
    constantBytes += p.data.size();
    put(0x434f4e38); // 'CON8'
    put(list(p.self).size());
    put(list(p.outer).size());
    append(p.data);
    putLists(p.self, p.outer, p.near);
    write32be(&image[rec], start);
    write32be(&image[rec + 4], dataFork.size() - start);
    write32be(&image[rec + 8], p.data.size());
    write32be(&image[rec + 12], p.near.size());
    dataFork.resize(alignUp(dataFork.size(), 4));
  }
  uint32_t at = config->value;
  write32be(&image[at + 4], segments.size());
  pointer(at + 8, segmentTable);
  write32be(&image[at + 12], largest + segmentHeader);
  write32be(&image[at + 16], ctx.arg.segmentCacheKB * 1024);
  write32be(&image[at + 20], pages.size());
  pointer(at + 24, pageTable);
  if (ctx.arg.verbose)
    message(Twine(segments.size()) + " segments, " + Twine(dataFork.size()) +
            " bytes; " + Twine(entries.size()) + " entries; " +
            Twine(constantBytes) + " bytes of constants in " +
            Twine(pages.size()) + " pages");
  return true;
}

bool LinkerDriver::applyRelocs() {
  for (Obj *o : ctx.objs) {
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      for (const Reloc &r : s->relocs) {
        if (r.type == R_68K_NONE)
          continue;
        if (!segments.empty()) {
          auto [t, off] = pointee(*o, r);
          if (s->segment >= 0 || s->page >= 0 ||
              (t && (t->segment >= 0 || t->page >= 0))) {
            if (!segmentReloc(*o, s, r, t, off))
              return false;
            continue;
          }
        }
        auto where = [&]() -> std::string {
          return (o->path + ": " + s->name + "+0x" + utohexstr(r.off, true))
              .str();
        };
        if (r.sym >= o->symbols.size()) {
          error(where() + ": bad symbol index in relocation");
          return false;
        }
        const Sym &sym = o->symbols[r.sym];
        bool rel;
        int64_t value;
        if (sym.global()) {
          if (Value *v = ctx.value(sym.name)) {
            rel = v->rel;
            value = v->value;
          } else if (sym.bind == STB_WEAK) {
            rel = false; // undefined weak
            value = 0;
          } else {
            error("undefined symbol: " + sym.name + "\n>>> referenced by " +
                  o->path);
            return false;
          }
        } else if (sym.shndx == secAbs) {
          rel = false;
          value = sym.value;
        } else {
          Section *t = o->section(sym.shndx);
          if (!t) {
            error(o->path + ": relocation in " + s->name +
                  " against a removed or non-allocated section");
            return false;
          }
          rel = true;
          value = (uint64_t)t->addr + sym.value;
        }
        uint64_t at = (uint64_t)s->addr + r.off;
        unsigned width =
            r.type == R_68K_32 || r.type == R_68K_PC32 || r.type == R_68K_PLT32
                ? 4
            : r.type == R_68K_16 || r.type == R_68K_PC16 ||
                    r.type == R_68K_PLT16
                ? 2
                : 1;
        if (s->kind == Kind::Bss || r.off > s->size ||
            width > s->size - r.off) {
          error(where() + ": relocation outside the section's contents");
          return false;
        }
        int64_t S = value + r.addend;
        uint8_t *p = &image[at];
        switch (r.type) {
        case R_68K_32:
          write32be(p, (uint32_t)S);
          if (rel)
            fixups.push_back(at);
          break;
        case R_68K_16:
        case R_68K_8:
          if (rel) {
            error(where() + ": 16-bit or 8-bit absolute address");
            return false;
          }
          // A symbol's value has 32 bits, and may stand for a negative
          // number. The field can hold it with or without a sign.
          S = (int32_t)S;
          if (r.type == R_68K_16 ? !isInt<16>(S) && !isUInt<16>(S)
                                 : !isInt<8>(S) && !isUInt<8>(S)) {
            error(where() + ": value does not fit the relocation");
            return false;
          }
          if (r.type == R_68K_16)
            write16be(p, (uint16_t)S);
          else
            *p = (uint8_t)S;
          break;
        case R_68K_PC32:
        case R_68K_PC16:
        case R_68K_PC8:
        case R_68K_PLT32:
        case R_68K_PLT16:
        case R_68K_PLT8: {
          if (!rel && sym.global() && !ctx.value(sym.name)) {
            // The code tests the function's address first, so it must be 0
            // there. Only code that takes the address in 32 bits gets that.
            // (The SDK's macapp.py compiles again with -mcmodel=large when it
            // finds "16-bit PC-relative" in the message.)
            error(where() + ": " + Twine(8 * width) +
                  "-bit PC-relative reference to undefined weak symbol " +
                  sym.name +
                  (width == 2 ? ": compile with -mcmodel=large" : ""));
            return false;
          }
          if (!rel) {
            error(where() + ": PC-relative reference to absolute " + sym.name);
            return false;
          }
          int64_t d = S - (int64_t)at;
          if (width == 4) {
            write32be(p, (uint32_t)d);
          } else if (width == 2) {
            if (!isInt<16>(d)) {
              error(where() + ": " + (sym.name.empty() ? s->name : sym.name) +
                    " is too far for a 16-bit PC-relative reference");
              return false;
            }
            write16be(p, (uint16_t)d);
          } else {
            if (!isInt<8>(d)) {
              error(where() + ": 8-bit branch out of range");
              return false;
            }
            *p = (uint8_t)d;
          }
          break;
        }
        default:
          error(where() + ": unsupported relocation type " + Twine(r.type));
          return false;
        }
      }
    }
  }

  if (!segments.empty() && !finishSegments())
    return false;

  Value *start = ctx.value("__start");
  if (!start || start->value != 0) {
    error("__start must come first (put start.o first)");
    return false;
  }
  if (!ctx.value("main")) {
    error("no main");
    return false;
  }
  llvm::sort(fixups);
  size_t at = image.size();
  image.resize(at + 4 + 4 * fixups.size());
  write32be(&image[at], fixups.size());
  for (uint32_t f : fixups)
    write32be(&image[at += 4], f);
  return true;
}

// Write --stack and --stack-paint into the C library's __mac_stack_config
// (magic 'STAK', size, flags), from which its start-up makes the stack.
bool LinkerDriver::setStack() {
  constexpr uint32_t magic = 0x5354414b;
  const Config &c = ctx.arg;
  if (!c.codeResource.empty())
    return true;
  Value *v = ctx.value(stackConfig);
  if (!v || !v->rel) {
    if (c.stack || c.stackPaint) {
      error("--stack and --stack-paint need the C library (its " + stackConfig +
            "), which sets the stack at start-up");
      return false;
    }
    return true;
  }
  if ((uint64_t)v->value + 12 > image.size() ||
      read32be(&image[v->value]) != magic) {
    error(stackConfig + " does not start with its magic number");
    return false;
  }
  write32be(&image[v->value + 4], c.stack);
  write32be(&image[v->value + 8], c.stackPaint ? 1 : 0);
  return true;
}

// Resolve the C library's memory plan (its __mac_memory_config), write it
// back, and take the SIZE resource's partition from it. A program without the
// structure keeps the partition that --size and --min-size give. The whole
// image counts against the partition, as in checkMemory.
bool LinkerDriver::setMemoryPlan() {
  Config &c = ctx.arg;
  if (!c.codeResource.empty())
    return true;
  Value *v = ctx.value(pef::memoryConfigName);
  if (!v || !v->rel)
    return true;
  MutableArrayRef<uint8_t> config;
  if (v->value >= 0 && (uint64_t)v->value <= image.size())
    config = MutableArrayRef<uint8_t>(image).drop_front(v->value);
  // The object's own size (st_size), when the object file gives one.
  if (Def *d = ctx.def(pef::memoryConfigName); d && d->sym && d->sym->size)
    config = config.take_front(d->sym->size);
  return pef::applyMemoryPlan(pef::MemCpu::M68k, config, c.memory, image.size(),
                              c.stack, ctx.value("pthread_create") != nullptr,
                              c.sizeGiven, c.sizeKB, c.minSizeKB);
}

// Stop when the partition and stack options cannot work: the Segment Loader
// loads the whole image into the partition, beside the stack and the heap. A
// partition that has room for the image but not for the least heap is an error
// for a program that says how it uses the partition (the options for that, or
// the C library's structures), and else a warning.
bool LinkerDriver::checkMemory() {
  const Config &c = ctx.arg;
  if (!c.codeResource.empty())
    return true;
  if (c.sizeKB == 0) {
    error("--size 0: the partition must be at least 1 KiB");
    return false;
  }
  if (c.minSizeKB && (*c.minSizeKB == 0 || *c.minSizeKB > c.sizeKB)) {
    error("--min-size " + Twine(*c.minSizeKB) +
          ": the minimum partition must be from 1 to --size (" +
          Twine(c.sizeKB) + ") KiB");
    return false;
  }
  if (c.stack && c.stack < minStack) {
    error("--stack " + Twine(c.stack) + ": the stack must be at least " +
          Twine(minStack) + " bytes");
    return false;
  }
  uint32_t least = c.minSizeKB.value_or(c.sizeKB);
  uint64_t need = (uint64_t)image.size() + c.stack + minHeap;
  if (need <= (uint64_t)least * 1024)
    return true;
  auto has = [](StringRef name) {
    Value *v = ctx.value(name);
    return v && v->rel;
  };
  bool strict = c.minSizeKB || c.stack ||
                image.size() > (uint64_t)least * 1024 || has(stackConfig) ||
                has(pef::memoryConfigName);
  auto report = [&](const Twine &msg) { strict ? error(msg) : warn(msg); };
  report("a partition of " + Twine(least) + " KiB cannot hold the program (" +
         Twine(image.size()) + " bytes), " +
         (c.stack ? "the stack (" + Twine(c.stack) + " bytes) and " : Twine()) +
         Twine(minHeap / 1024) + " KiB of heap: give --size " +
         (c.minSizeKB ? "and --min-size " : "") + "of at least " +
         Twine((need + 1023) / 1024) + " KiB" +
         (c.stack ? ", or a smaller --stack" : ""));
  return !strict;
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

// The address that the debug file gives the image's first byte. It is not 0
// so that an address of 0 in the DWARF means "removed". A debugger moves the
// sections to where the image was loaded.
constexpr uint32_t debugBase = 0x10000000;

// Make the debug file: an ELF file that holds
//
//   .text, .rodata, .data, .bss   the image, at debugBase
//   .debug_*   the DWARF sections of every object that has a section in the
//              image, one object's after another's, with their relocations
//              applied
//   .symtab    the local and the global names
//
// and one program header, a segment that is the whole image.
//
// An address in the DWARF of a section that was removed becomes 0, or 1 in
// the range and location lists, where a pair of zeros ends a list.
std::vector<uint8_t> LinkerDriver::makeDebugFile() {
  struct Out {
    StringRef name;
    uint32_t type, flags, addr, size, align;
    std::vector<uint8_t> body;
    uint32_t link = 0, info = 0, entsize = 0;
    uint32_t nameOff = 0, offset = 0;
  };
  std::vector<Out> secs(1); // the null section
  static constexpr StringLiteral kindNames[] = {".text", ".rodata", ".data",
                                                ".bss"};
  for (int k = 0; k < 4; ++k) {
    Out s{kindNames[k],
          k == 3 ? SHT_NOBITS : SHT_PROGBITS,
          SHF_ALLOC | (k == 0 ? SHF_EXECINSTR : 0) | (k >= 2 ? SHF_WRITE : 0),
          (uint32_t)(debugBase + kindStart[k]),
          (uint32_t)(kindStart[k + 1] - kindStart[k]),
          k == 0 ? 2u : 4u,
          {}};
    if (k != 3)
      s.body.assign(image.begin() + kindStart[k],
                    image.begin() + kindStart[k + 1]);
    // The part starts where the one before it ends, which need not be aligned
    // as its first section asks.
    while (s.addr & (s.align - 1))
      s.align /= 2;
    secs.push_back(std::move(s));
  }
  // The section of an address in the image.
  auto sectionOf = [&](uint64_t addr) -> uint16_t {
    for (int k = 3; k > 0; --k)
      if (addr >= kindStart[k])
        return k + 1;
    return 1;
  };

  // Link the DWARF sections.
  bool warned = false;
  for (Obj *o : ctx.objs) {
    if (o->debug.empty() ||
        llvm::none_of(o->sections, [](Section *s) { return s->placed; }))
      continue;
    // Where each of the object's sections goes: the output section, and the
    // offset in it.
    std::vector<std::pair<size_t, uint32_t>> place;
    for (const DebugSection &d : o->debug) {
      size_t i = 5;
      while (i < secs.size() && secs[i].name != d.name)
        ++i;
      if (i == secs.size())
        secs.push_back({d.name, SHT_PROGBITS, 0, 0, 0, 1, {}});
      place.push_back({i, (uint32_t)secs[i].body.size()});
      secs[i].body.insert(secs[i].body.end(), d.data.begin(), d.data.end());
    }
    for (size_t di = 0; di < o->debug.size(); ++di) {
      const DebugSection &d = o->debug[di];
      std::vector<uint8_t> &body = secs[place[di].first].body;
      uint32_t tombstone =
          d.name == ".debug_ranges" || d.name == ".debug_loc" ? 1 : 0;
      for (const Reloc &r : d.relocs) {
        if (r.type == R_68K_NONE)
          continue;
        if (r.type != R_68K_32 || (uint64_t)r.off + 4 > d.data.size() ||
            r.sym >= o->symbols.size()) {
          if (!warned)
            warn(o->path + ": " + d.name + "+0x" + utohexstr(r.off, true) +
                 ": unsupported relocation in debug information");
          warned = true;
          continue;
        }
        uint8_t *p = &body[place[di].second + r.off];
        const Sym &sym = o->symbols[r.sym];
        std::optional<uint32_t> v;
        if (sym.global()) {
          if (Value *val = ctx.value(sym.name))
            v = (val->rel ? debugBase : 0) + val->value + r.addend;
        } else if (sym.shndx == secAbs) {
          v = sym.value + r.addend;
        } else if (sym.shndx < o->debugByIndex.size() &&
                   o->debugByIndex[sym.shndx] >= 0) {
          // An offset in one of the object's own DWARF sections.
          v = place[o->debugByIndex[sym.shndx]].second + sym.value + r.addend;
        } else if (Section *t = o->section(sym.shndx); t && t->placed) {
          v = debugBase + t->addr + sym.value + r.addend;
        }
        write32be(p, v.value_or(tombstone));
      }
    }
  }

  // The symbols: the local names of each object, then the global ones.
  struct ESym {
    StringRef name;
    uint32_t value, size;
    uint16_t shndx;
  };
  std::vector<ESym> locals, globals;
  for (Obj *o : ctx.objs) {
    for (const Sym &sym : o->symbols) {
      if (sym.name.empty() || sym.global() || sym.name.starts_with(".L"))
        continue;
      Section *t = o->section(sym.shndx);
      if (!t || !t->placed)
        continue;
      uint64_t addr = (uint64_t)t->addr + sym.value;
      locals.push_back(
          {sym.name, (uint32_t)(debugBase + addr), sym.size, sectionOf(addr)});
    }
  }
  for (const Value &v : ctx.values) {
    const Def *d = ctx.def(v.name);
    uint32_t size = d && d->sym ? d->sym->size : 0;
    if (v.rel)
      globals.push_back(
          {v.name, (uint32_t)(debugBase + v.value), size, sectionOf(v.value)});
    else
      globals.push_back({v.name, (uint32_t)v.value, size, SHN_ABS});
  }
  std::string strtab(1, '\0');
  std::vector<uint8_t> symtab(16 * (1 + locals.size() + globals.size()));
  size_t n = 1;
  for (const std::vector<ESym> *list : {&locals, &globals}) {
    for (const ESym &e : *list) {
      uint8_t *p = &symtab[16 * n++];
      write32be(p, strtab.size());
      strtab += e.name;
      strtab.push_back('\0');
      write32be(p + 4, e.value);
      write32be(p + 8, e.size);
      p[12] = (list == &locals ? STB_LOCAL : STB_GLOBAL) << 4 | STT_NOTYPE;
      write16be(p + 14, e.shndx);
    }
  }
  size_t symtabIdx = secs.size();
  Out sym{".symtab", SHT_SYMTAB, 0, 0, 0, 4, std::move(symtab)};
  sym.link = symtabIdx + 1;
  sym.info = 1 + locals.size();
  sym.entsize = 16;
  secs.push_back(std::move(sym));
  secs.push_back({".strtab", SHT_STRTAB, 0, 0, 0, 1,
                  std::vector<uint8_t>(strtab.begin(), strtab.end())});
  std::string shstr(1, '\0');
  for (Out &s : secs) {
    if (s.name.empty())
      continue;
    s.nameOff = shstr.size();
    shstr += s.name;
    shstr.push_back('\0');
  }
  uint32_t shstrOff = shstr.size();
  shstr += ".shstrtab";
  shstr.push_back('\0');
  Out names{".shstrtab",
            SHT_STRTAB,
            0,
            0,
            0,
            1,
            std::vector<uint8_t>(shstr.begin(), shstr.end())};
  names.nameOff = shstrOff;
  secs.push_back(std::move(names));

  // Lay the file out: the header, one program header, the sections, the
  // section headers. The image is one segment, in the file as in memory,
  // so that a debugger that is told where the segment was loaded
  // (gdb: "TextSeg=" in answer to qOffsets) moves all four sections.
  uint64_t pos = 52 + 32;
  uint64_t imageOff = pos;
  for (size_t i = 1; i < secs.size(); ++i) {
    Out &s = secs[i];
    if (i <= 4) {
      s.offset = imageOff + kindStart[i - 1];
      if (s.type != SHT_NOBITS)
        s.size = s.body.size();
      pos = imageOff + kindStart[3];
      continue;
    }
    pos = alignUp(pos, s.align);
    s.offset = pos;
    if (s.type != SHT_NOBITS) {
      s.size = s.body.size();
      pos += s.body.size();
    }
  }
  uint64_t shoff = alignUp(pos, 4);
  if (shoff + 40 * secs.size() > UINT32_MAX) {
    error("the debug file would be larger than 4 GiB");
    return {};
  }
  std::vector<uint8_t> out(shoff + 40 * secs.size());
  uint8_t *p = out.data();
  memcpy(p,
         "\x7f"
         "ELF",
         4);
  p[4] = ELFCLASS32;
  p[5] = ELFDATA2MSB;
  p[6] = EV_CURRENT;
  write16be(p + 16, ET_EXEC);
  write16be(p + 18, EM_68K);
  write32be(p + 20, EV_CURRENT);
  write32be(p + 24, debugBase); // __start
  write32be(p + 28, 52);        // the program header
  write32be(p + 32, shoff);
  write16be(p + 40, 52);
  write16be(p + 42, 32);
  write16be(p + 44, 1);
  uint8_t *ph = p + 52;
  write32be(ph + 0, PT_LOAD);
  write32be(ph + 4, imageOff);
  write32be(ph + 8, debugBase);
  write32be(ph + 12, debugBase);
  write32be(ph + 16, kindStart[3]);
  write32be(ph + 20, kindStart[4]);
  write32be(ph + 24, PF_R | PF_W | PF_X);
  write32be(ph + 28, 2);
  write16be(p + 46, 40);
  write16be(p + 48, secs.size());
  write16be(p + 50, secs.size() - 1);
  for (size_t i = 0; i < secs.size(); ++i) {
    const Out &s = secs[i];
    uint8_t *h = p + shoff + 40 * i;
    if (s.type == SHT_NULL)
      continue;
    write32be(h + 0, s.nameOff);
    write32be(h + 4, s.type);
    write32be(h + 8, s.flags);
    write32be(h + 12, s.addr);
    write32be(h + 16, s.offset);
    write32be(h + 20, s.size);
    write32be(h + 24, s.link);
    write32be(h + 28, s.info);
    write32be(h + 32, s.align);
    write32be(h + 36, s.entsize);
    if (!s.body.empty())
      memcpy(p + s.offset, s.body.data(), s.body.size());
  }
  return out;
}

void LinkerDriver::writeOutput() {
  const Config &c = ctx.arg;
  std::vector<pef::Resource> resources;
  std::vector<uint8_t> code;
  std::string what;
  if (!c.codeResource.empty()) {
    // One code resource: the image itself, with __start at offset 0.
    code = image;
    resources.push_back({c.codeResource, c.codeResourceID, code});
    what = c.codeResource + "," + std::to_string(c.codeResourceID);
  } else {
    // CODE 0: the sizes above and below A5, the jump table's size and
    // offset, then its one entry: offset in the segment, "move.w #1,-(sp)",
    // _LoadSeg.
    std::vector<uint8_t> code0(24);
    write32be(&code0[0], 32 + 8);
    write32be(&code0[4], 4);
    write32be(&code0[8], 8);
    write32be(&code0[12], 32);
    write16be(&code0[16], 0);
    write16be(&code0[18], 0x3f3c);
    write16be(&code0[20], 1);
    write16be(&code0[22], 0xa9f0);
    // CODE 1: the offset of its first jump table entry and the number of
    // entries, then the image.
    code = {0, 0, 0, 1};
    code.insert(code.end(), image.begin(), image.end());
    resources.push_back({"CODE", 0, code0});
    resources.push_back({"CODE", 1, code});
    resources.push_back({"SIZE", -1,
                         pef::makeSize(c.sizeKB, c.minSizeKB.value_or(c.sizeKB),
                                       c.backgroundOnly)});
    what = "CODE 1";
  }

  std::vector<uint8_t> macFile;
  if (!c.outputFile.empty()) {
    macFile = pef::makeMacBinary(c.name, c.type, c.creator, dataFork,
                                 pef::makeResourceFork(resources));
    if (errorCount())
      return;
  }

  // The program comes last: when another output fails, there is none.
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
    std::vector<const Value *> sorted;
    for (const Value &v : ctx.values)
      sorted.push_back(&v);
    llvm::stable_sort(sorted, [](const Value *a, const Value *b) {
      return a->value < b->value;
    });
    for (const Value *v : sorted)
      os << format("%08llx ", (unsigned long long)v->value)
         << (v->rel ? 'r' : 'a') << ' ' << v->name << '\n';
    // The code in the segments, for the SDK's segment-order.py: the segment,
    // the offset and size in it, and the function.
    if (!segments.empty()) {
      DenseMap<Section *, StringRef> names;
      for (Obj *o : ctx.objs)
        for (const Sym &sym : o->symbols)
          if (sym.type == STT_FUNC && sym.shndx < SHN_LORESERVE)
            if (Section *s = o->section(sym.shndx); s && s->segment >= 0) {
              StringRef &n = names[s];
              if (n.empty() || (sym.value == 0 && sym.global()))
                n = sym.name;
            }
      for (size_t i = 0; i < segments.size(); ++i)
        for (Section *s : segments[i].sections)
          os << "seg" << i << format(" %x %x ", s->addr, (uint32_t)s->size)
             << (names[s].empty() ? s->name : names[s]) << ' '
             << sys::path::filename(s->obj->path) << '\n';
    }
  }
  if (errorCount())
    return;
  if (!c.codeFile.empty())
    writeFile(c.codeFile, code);
  if (!c.outputFile.empty() && !errorCount())
    writeFile(c.outputFile, macFile);
  if (errorCount())
    return;
  if (c.verbose)
    message(Twine(code.size()) + " bytes in " + what);
}

void LinkerDriver::linkerMain(ArrayRef<const char *> args) {
  if (!parseArgs(args))
    return;
  for (const std::string &in : inputs) {
    StringRef s = in;
    if (s.consume_front("-l"))
      addLibrary(s);
    else
      addFile(s);
  }
  if (errorCount())
    return;
  if (ctx.arg.segmentKB)
    for (StringRef name : {segmentFault, segmentConfig})
      wanted.insert(CachedHashStringRef(name));
  selectMembers();
  if (errorCount())
    return;
  dropDuplicateGroups();
  if (!makeSymbolTable())
    return;
  collectGarbage();
  if (makeSegments() && layout() && applyRelocs() && setStack() && setMemoryPlan() &&
      checkMemory())
    writeOutput();
}
} // namespace

bool link(ArrayRef<const char *> args, raw_ostream &stdoutOS,
          raw_ostream &stderrOS, bool exitEarly, bool disableOutput) {
  auto *context = new CommonLinkerContext;
  context->e.initialize(stdoutOS, stderrOS, exitEarly, disableOutput);
  context->e.cleanupCallback = []() { ctx.reset(); };
  context->e.logName = args::getFilenameWithoutExe(args[0]);
  context->e.errorLimitExceededMsg = "too many errors emitted, stopping now";

  ctx.reset();
  LinkerDriver().linkerMain(args);
  return errorCount() == 0;
}
} // namespace lld::maccode
