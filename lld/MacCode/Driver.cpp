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
      o->symbols.push_back(
          {name, sym.st_value, sym.st_size, sym.getBinding(), shndx});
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

class LinkerDriver {
public:
  void linkerMain(ArrayRef<const char *> args);

private:
  bool parseArgs(ArrayRef<const char *> args);
  void addFile(StringRef path);
  void addLibrary(StringRef name);
  void addObject(Obj *o);
  void selectMembers();
  void dropDuplicateGroups();
  bool makeSymbolTable();
  Section *target(const Obj &o, uint32_t symIdx);
  void collectGarbage();
  bool layout();
  bool applyRelocs();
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

void LinkerDriver::addFile(StringRef path) {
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
      pool.push_back({label, *member});
    } else if (magic == file_magic::bitcode ||
               magic == file_magic::elf_relocatable ||
               magic == file_magic::macho_object ||
               magic == file_magic::coff_object ||
               magic == file_magic::xcoff_object_32 ||
               magic == file_magic::xcoff_object_64) {
      if (!foreign)
        warn(label + ": not a 32-bit big-endian ELF file; it and other such "
                     "members are not linked");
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
      addFile(p);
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
      if (!m.obj && !(m.obj = readObject(m.label, m.mb)))
        return;
      bool needed = llvm::any_of(m.obj->symbols, [&](const Sym &s) {
        if (!s.global() || s.shndx == SHN_UNDEF)
          return false;
        CachedHashStringRef key(s.name);
        return wanted.count(key) && !defined.count(key);
      });
      if (!needed)
        continue;
      if (ctx.arg.verbose)
        message("linking " + m.label);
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
        if (!s->removed)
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
    if (kind == Kind::Data)
      pos = alignUp(pos, 4);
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
    if (!d.sec)
      ctx.setValue(d.name, false, d.sym->value);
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

bool LinkerDriver::applyRelocs() {
  for (Obj *o : ctx.objs) {
    for (Section *s : o->sections) {
      if (s->removed)
        continue;
      for (const Reloc &r : s->relocs) {
        if (r.type == R_68K_NONE)
          continue;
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
    macFile = pef::makeMacBinary(c.name, c.type, c.creator, {},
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
  selectMembers();
  if (errorCount())
    return;
  dropDuplicateGroups();
  if (!makeSymbolTable())
    return;
  collectGarbage();
  if (layout() && applyRelocs() && setStack() && setMemoryPlan() &&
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
