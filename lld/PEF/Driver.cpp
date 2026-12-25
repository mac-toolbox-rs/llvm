//===- Driver.cpp ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A linker for classic Mac OS on PowerPC. It links the XCOFF objects that
// clang --target=powerpc-apple-macos9 makes into a PEF container (a Code
// Fragment Manager application), and wraps it as a Mac file with a 'cfrg' and
// a 'SIZE' resource, in MacBinary form.
//
// The objects are read by the XCOFF linker's input code. What differs from
// AIX is where undefined symbols come from, and the output:
//
// - A symbol that no object defines is imported from a shared library
//   (InterfaceLib and friends). The names each library exports come from an
//   import index, a JSON file that maps a library to its functions and data.
// - The Mac OS headers give each Toolbox function the assembler name
//   __imp_X. A reference to it goes to a definition of __imp_X if the
//   program has one, else to the import X, else to a program definition of X.
// - Csects that nothing reaches from the entry point or the constructor and
//   destructor tables are removed.
//
// The SIZE resource's partition comes from --size and --min-size or, for a
// program over the Mac SDK's C library, from its memory plan
// (__mac_memory_config), which the linker resolves with --pool, --threads
// and the other options of MemoryPlan.h.
//
//===----------------------------------------------------------------------===//

#include "Config.h"
#include "MacFile.h"
#include "lld/Common/Args.h"
#include "lld/Common/CommonLinkerContext.h"
#include "lld/Common/ErrorHandler.h"
#include "lld/Common/Memory.h"
#include "lld/Common/Version.h"
#include "llvm/ADT/CachedHashString.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/StringSaver.h"

using namespace llvm;
using namespace llvm::object;
using namespace llvm::opt;
using lld::xcoff::SymRef;
using lld::xcoff::symtabFind;

namespace lld::pef {
Ctx ctx;

bool readAt(sys::fs::file_t fd, void *to, uint64_t size, uint64_t off) {
  char *p = static_cast<char *>(to);
  while (size) {
    Expected<size_t> n =
        sys::fs::readNativeFileSlice(fd, MutableArrayRef<char>(p, size), off);
    if (!n) {
      consumeError(n.takeError());
      return false;
    }
    if (*n == 0)
      return false;
    p += *n;
    off += *n;
    size -= *n;
  }
  return true;
}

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

class PEFOptTable : public opt::OptTable {
public:
  PEFOptTable() : opt::OptTable(optionTables()) {
    setDashDashParsing(true); // every argument after "--" is an input
  }
};

constexpr StringLiteral importPrefix = "__imp_";

// The bounds of the constructor and destructor tables, which the linker
// defines when the program does not.
constexpr StringLiteral tableSymbols[] = {
    "__preinit_array_start", "__preinit_array_end",    "__init_array_start",
    "__init_array_end",      "__bothinit_array_start", "__bothinit_array_end",
    "__fini_array_start",    "__fini_array_end"};

// The global names that an object defines and refers to.
struct Names {
  std::vector<StringRef> defined, referenced;
};

// An object, whole or without the contents of its text section.
struct Input {
  MemoryBufferRef mb;
  StringRef path;      // the file that has the text, and
  uint64_t offset = 0; // where the object starts in it
  uint64_t size = 0;   // the object's size; 0 when mb is the whole object
  std::unique_ptr<MemoryBuffer> owned = {}; // mb's, when size is not 0
};

// A member of an archive, which is linked when the program needs it.
struct Member {
  StringRef archive;
  Input in;
  bool scanned = false;
  bool linked = false;
  Names names = {};
};

class LinkerDriver {
public:
  void linkerMain(ArrayRef<const char *> args);

private:
  bool entryGiven = false;
  bool hasCarbon = false; // an import index has CarbonLib
  bool parseArgs(ArrayRef<const char *> args);
  void addFile(StringRef path);
  void addLibrary(StringRef name);
  bool addInParts(StringRef path);
  void addObject(Input &in, StringRef archiveName, Names names);
  StringRef intern(StringRef name);
  void selectMembers();
  void readImports(StringRef path);
  void readPluginHost();
  void resolveUndefined();
  void makeTables();
  void markLive();

  std::vector<std::string> inputs; // files and "-l" names, in order
  std::vector<Input> objectFiles;
  std::vector<Member> pool; // the members of all archives, in order
  DenseSet<CachedHashStringRef> defined, wanted;
  UniqueStringSaver localNames{bAlloc()};
};

std::optional<MemoryBufferRef> readFile(StringRef path) {
  auto mbOrErr = MemoryBuffer::getFile(path, /*IsText=*/false,
                                       /*RequiresNullTerminator=*/false);
  if (auto ec = mbOrErr.getError()) {
    error("cannot open " + path + ": " + ec.message());
    return std::nullopt;
  }
  MemoryBufferRef ref = (*mbOrErr)->getMemBufferRef();
  xcoff::ctx.buffers.push_back(std::move(*mbOrErr));
  return ref;
}

// Read the command line into ctx.arg. Gives false when there is nothing to
// link.
bool LinkerDriver::parseArgs(ArrayRef<const char *> argsArr) {
  SmallVector<const char *, 64> argv(argsArr.begin() + 1, argsArr.end());
  cl::ExpansionContext ectx(saver().getAllocator(), cl::TokenizeGNUCommandLine);
  if (Error e = ectx.expandResponseFiles(argv)) {
    error(toString(std::move(e)));
    return false;
  }
  PEFOptTable table;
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
    table.printHelp(outs(), "pef-ld [options] file...",
                    "LLD linker for classic Mac OS on PowerPC");
    return false;
  }
  if (args.hasArg(OPT_v, OPT_version)) {
    message(getLLDVersion() + " (PEF linker)");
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
  c.creator =
      macRomanOption("--creator", args.getLastArgValue(OPT_creator, "????"));
  c.type = macRomanOption("--type", args.getLastArgValue(OPT_type, "APPL"));
  c.searchPaths = args.getAllArgValues(OPT_L);
  c.pefFile = args.getLastArgValue(OPT_pef);
  c.entry = args.getLastArgValue(OPT_e, "main");
  c.carbon = args.hasArg(OPT_carbon);
  // Several --imports are read in their order, and the first that has a name
  // counts: a plug-in names its host's index before the system's.
  c.importFiles = args.getAllArgValues(OPT_imports);
  if (llvm::is_contained(c.importFiles, ""))
    error("--imports: the file has no name");
  c.shared = args.hasArg(OPT_shared);
  if (const opt::Arg *a = args.getLastArg(OPT_main_task, OPT_no_main_task))
    c.mainTask = a->getOption().matches(OPT_main_task);
  c.pluginHost = args.getLastArgValue(OPT_plugin_host);
  c.exportNames = args.getAllArgValues(OPT_export);
  entryGiven = args.hasArg(OPT_e);
  for (const opt::Arg *a : args.filtered(OPT_segment_size)) {
    uint32_t kb;
    if (StringRef(a->getValue()).getAsInteger(10, kb) || kb < 16 || kb > 8192)
      error("--segment-size " + StringRef(a->getValue()) +
            ": give 16 to 8192 KiB");
    else
      c.segmentSize = kb * 1024;
  }
  c.segmentOrder = args.getLastArgValue(OPT_segment_order);
  c.segmentTrace = args.hasArg(OPT_segment_trace);
  c.residentGlobs = args.getAllArgValues(OPT_resident);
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
    setMemoryOption(a->getOption().getPrefixedName(), a->getValue(), c.memory);
  for (const opt::Arg *a : args.filtered(OPT_INPUT, OPT_l))
    inputs.push_back((a->getOption().matches(OPT_l) ? "-l" : "") +
                     std::string(a->getValue()));
  if (c.stack && c.stack < minStack)
    error("--stack " + Twine(c.stack) + ": the stack must be at least " +
          Twine(minStack) + " bytes");
  if (errorCount())
    return false;
  // A library has a main symbol only if --entry names one.
  if (c.shared && !entryGiven)
    c.entry.clear();
  if (c.shared && !c.pluginHost.empty()) {
    error("--plugin-host is for a program, not for --shared");
    return false;
  }
  if (c.segmentSize && c.shared) {
    error("--segment-size is for a program, not for --shared");
    return false;
  }
  if (!c.segmentSize && (!c.segmentOrder.empty() || c.segmentTrace)) {
    error("--segment-order and --segment-trace need --segment-size");
    return false;
  }
  if (c.segmentSize && !c.debugFile.empty()) {
    error("--segment-size does not work with --debug-file yet");
    return false;
  }
  xcoff::ctx.keepDebug = !c.debugFile.empty();
  if (c.outputFile.empty() && c.pefFile.empty()) {
    error("no output file (-o)");
    return false;
  }
  checkOutputPaths({{"-o", c.outputFile},
                    {"--pef", c.pefFile},
                    {"--map", c.mapFile},
                    {"--debug-file", c.debugFile}});
  if (!c.outputFile.empty()) {
    c.name = macFileName(args.getLastArgValue(OPT_name), c.outputFile);
    // The cfrg resource gives the length in one byte.
    if (c.name.size() > 255)
      error("--name: the name is longer than 255 characters");
  }
  if (inputs.empty())
    error("no input files");
  return errorCount() == 0;
}

// Read the symbol table of an XCOFF object for the global names. An object
// that cannot be read gives none: the error comes when it is linked.
Names scanNames(MemoryBufferRef mb) {
  Names names;
  if (identify_magic(mb.getBuffer()) != file_magic::xcoff_object_32)
    return names;
  Expected<std::unique_ptr<ObjectFile>> objOr =
      ObjectFile::createObjectFile(mb);
  if (!objOr) {
    consumeError(objOr.takeError());
    return names;
  }
  auto *obj = cast<XCOFFObjectFile>(objOr->get());
  uint32_t nsyms = obj->getNumberOfSymbolTableEntries();
  for (uint32_t i = 0; i < nsyms;) {
    DataRefImpl d;
    d.p = obj->getSymbolEntryAddressByIndex(i);
    XCOFFSymbolRef sym(d, obj);
    i += 1 + sym.getNumberOfAuxEntries();
    XCOFF::StorageClass sc = sym.getStorageClass();
    if (sc != XCOFF::C_EXT && sc != XCOFF::C_WEAKEXT)
      continue;
    Expected<StringRef> name = sym.getName();
    Expected<XCOFFCsectAuxRef> aux = sym.getXCOFFCsectAuxRef();
    if (!name || !aux) {
      consumeError(name.takeError());
      consumeError(aux.takeError());
      continue;
    }
    if (aux->getSymbolType() == XCOFF::XTY_ER)
      names.referenced.push_back(*name);
    else if (sym.getSectionNumber() != XCOFF::N_DEBUG)
      names.defined.push_back(*name);
  }
  return names;
}

// Read the contents of a csect that are not in memory yet, because the
// linker looks at them before it writes the program.
static void readContents(InputCsect *c) {
  if (!c->dataOffset)
    return;
  auto [path, start] = ctx.textOf.lookup(c->file);
  auto *p = bAlloc().Allocate<uint8_t>(c->size);
  Expected<sys::fs::file_t> fd = sys::fs::openNativeFileForRead(path);
  if (!fd) {
    error("cannot open " + path + ": " + toString(fd.takeError()));
    return;
  }
  if (!readAt(*fd, p, c->size, start + c->dataOffset))
    error("cannot read " + toString(c->file));
  (void)sys::fs::closeFile(*fd);
  c->data = ArrayRef<uint8_t>(p, c->size);
  c->dataOffset = 0;
}

// The linker's one copy of a name: the symbol table's, when it has the name.
StringRef LinkerDriver::intern(StringRef name) {
  auto it = xcoff::ctx.symtab.find(name);
  return it != xcoff::ctx.symtab.end() ? it->getKey() : localNames.save(name);
}

void LinkerDriver::addObject(Input &in, StringRef archiveName, Names names) {
  ObjFile *f = make<ObjFile>(in.mb, archiveName);
  f->textLeftOut = in.size;
  if (in.size)
    ctx.textOf[f] = {in.path, in.offset};
  xcoff::ctx.objects.push_back(f);
  f->parse();
  // What goes to the data section although it is in the text section.
  for (InputCsect *c : f->csects)
    if (c->dataOffset && c->smc != XCOFF::XMC_PR && c->smc != XCOFF::XMC_RO &&
        c->smc != XCOFF::XMC_DB && c->smc != XCOFF::XMC_GL &&
        c->smc != XCOFF::XMC_XO && c->smc != XCOFF::XMC_SV)
      readContents(c);
  // Keep the names and the data, and release the rest of the object: a large
  // program has hundreds of megabytes of symbol tables and relocations.
  if (in.owned) {
    for (InputCsect *c : f->csects) {
      c->name = intern(c->name);
      if (!c->data.empty())
        c->data = c->data.copy(bAlloc());
    }
    for (std::vector<StringRef> *list : {&names.defined, &names.referenced})
      for (StringRef &n : *list)
        n = intern(n);
    f->obj.reset();
    f->mb =
        MemoryBufferRef(StringRef(), saver().save(in.mb.getBufferIdentifier()));
    in.owned.reset();
  }
  for (StringRef n : names.defined)
    defined.insert(CachedHashStringRef(n));
  for (StringRef n : names.referenced)
    wanted.insert(CachedHashStringRef(n));
}

// Read the object of size bytes at offset off, but not the contents of its
// text section, nor of the sections that are not linked (a Rust library keeps
// its metadata in one). The result is an object with the headers, the data,
// the relocations and the symbols, with their places in the headers changed.
// Null when it is not a 32-bit object that this understands.
static std::unique_ptr<MemoryBuffer> readWithoutText(sys::fs::file_t fd,
                                                     uint64_t off,
                                                     uint64_t size,
                                                     StringRef name) {
  XCOFFFileHeader32 fh;
  if (size < sizeof fh || !readAt(fd, &fh, sizeof fh, off) ||
      fh.Magic != XCOFF::XCOFF32)
    return nullptr;
  uint64_t heads = sizeof fh + fh.AuxHeaderSize +
                   (uint64_t)fh.NumberOfSections * sizeof(XCOFFSectionHeader32);
  if (heads > size)
    return nullptr;
  std::vector<char> h(heads);
  if (!readAt(fd, h.data(), heads, off))
    return nullptr;
  auto *secs = reinterpret_cast<XCOFFSectionHeader32 *>(h.data() + sizeof fh +
                                                        fh.AuxHeaderSize);

  // The parts to read: their places in the file, and in the result.
  struct Part {
    uint64_t from, size, to;
  };
  std::vector<Part> parts;
  uint64_t end = heads;
  auto add = [&](uint64_t from, uint64_t n) -> uint32_t {
    end = alignTo(end, 4);
    parts.push_back({from, n, end});
    end += n;
    return parts.back().to;
  };
  for (unsigned i = 0; i < fh.NumberOfSections; ++i) {
    XCOFFSectionHeader32 &s = secs[i];
    uint32_t type = s.Flags & 0xffff;
    if (type == XCOFF::STYP_OVRFLO)
      return nullptr; // more than 65534 relocations: read it whole
    if (type == XCOFF::STYP_DATA && s.FileOffsetToRawData)
      s.FileOffsetToRawData = add(s.FileOffsetToRawData, s.SectionSize);
    if ((type == XCOFF::STYP_DATA || type == XCOFF::STYP_TEXT) &&
        s.NumberOfRelocations)
      s.FileOffsetToRelocationInfo =
          add(s.FileOffsetToRelocationInfo,
              (uint64_t)s.NumberOfRelocations * sizeof(XCOFFRelocation32));
  }
  if (fh.SymbolTableOffset) {
    // The string table comes after the symbols, and starts with its size.
    uint64_t from = fh.SymbolTableOffset;
    uint64_t syms = (uint64_t)(uint32_t)fh.NumberOfSymTableEntries *
                    XCOFF::SymbolTableEntrySize;
    support::ubig32_t strings;
    strings = 0;
    if (from + syms + 4 <= size && !readAt(fd, &strings, 4, off + from + syms))
      return nullptr;
    reinterpret_cast<XCOFFFileHeader32 *>(h.data())->SymbolTableOffset =
        add(from, syms + strings);
  }
  for (const Part &p : parts)
    if (p.from + p.size > size)
      return nullptr;
  std::unique_ptr<WritableMemoryBuffer> buf =
      WritableMemoryBuffer::getNewUninitMemBuffer(end, name);
  if (!buf)
    return nullptr;
  memcpy(buf->getBufferStart(), h.data(), heads);
  for (const Part &p : parts)
    if (!readAt(fd, buf->getBufferStart() + p.to, p.size, off + p.from))
      return nullptr;
  return buf;
}

// An object of another system, which somebody may have meant to link.
static bool isForeign(file_magic magic) {
  return magic == file_magic::bitcode || magic == file_magic::elf_relocatable ||
         magic == file_magic::macho_object ||
         magic == file_magic::coff_object || magic == file_magic::xcoff_object_64;
}

static void warnForeign(StringRef path, StringRef member) {
  warn(path + "(" + member +
       "): not a 32-bit XCOFF object; it and other such members are not "
       "linked");
}

// Read an archive's objects, or an object, without what the linker does not
// need until it writes the program. False when the file has to be read whole.
bool LinkerDriver::addInParts(StringRef path) {
  uint64_t fileSize;
  if (xcoff::ctx.keepDebug || sys::fs::file_size(path, fileSize))
    return false;
  Expected<sys::fs::file_t> fdOr = sys::fs::openNativeFileForRead(path);
  if (!fdOr) {
    consumeError(fdOr.takeError());
    return false;
  }
  sys::fs::file_t fd = *fdOr;
  scope_exit close([&] { (void)sys::fs::closeFile(fd); });
  StringRef file = saver().save(path);

  char magic[8];
  if (fileSize < sizeof magic || !readAt(fd, magic, sizeof magic, 0))
    return false;
  if (StringRef(magic, 8) != "!<arch>\n") {
    std::unique_ptr<MemoryBuffer> b = readWithoutText(fd, 0, fileSize, file);
    if (!b)
      return false;
    MemoryBufferRef mb = b->getMemBufferRef();
    objectFiles.push_back({mb, file, 0, fileSize, std::move(b)});
    return true;
  }

  std::vector<Member> members;
  std::string longNames, foreignName;
  bool foreign = false;
  for (uint64_t pos = 8; pos + 60 <= fileSize;) {
    char h[60];
    uint64_t size, nameSize = 0;
    if (!readAt(fd, h, sizeof h, pos) || h[58] != '`' || h[59] != '\n' ||
        StringRef(h + 48, 10).rtrim().getAsInteger(10, size))
      return false;
    uint64_t start = pos + 60;
    if (start + size > fileSize)
      return false;
    pos = start + alignTo(size, 2);
    StringRef field = StringRef(h, 16).rtrim();
    std::string name;
    if (field == "//") { // GNU: the long names
      longNames.resize(size);
      if (!readAt(fd, longNames.data(), size, start))
        return false;
      continue;
    }
    if (field == "/" || field == "/SYM64/")
      continue;                       // the index
    if (field.consume_front("#1/")) { // BSD: the name comes first
      if (field.getAsInteger(10, nameSize) || nameSize > size)
        return false;
      name.resize(nameSize);
      if (!readAt(fd, name.data(), nameSize, start))
        return false;
      name.resize(strnlen(name.data(), nameSize));
    } else if (field.consume_front("/")) {
      uint64_t at;
      if (field.getAsInteger(10, at) || at >= longNames.size())
        return false;
      StringRef s = StringRef(longNames).substr(at);
      s = s.take_until([](char c) { return c == '\n'; });
      s.consume_back("/");
      name = s.str();
    } else {
      field.consume_back("/");
      name = field.str();
    }
    start += nameSize;
    size -= nameSize;
    // Other members, and the metadata of a Rust library, are not for the
    // linker.
    char m[32];
    size_t have = std::min<uint64_t>(size, sizeof m);
    if (name == "lib.rmeta" || !readAt(fd, m, have, start))
      continue;
    file_magic magic = identify_magic(StringRef(m, have));
    if (isForeign(magic) && !foreign) {
      foreign = true;
      foreignName = name;
    }
    if (size < 20 || magic != file_magic::xcoff_object_32)
      continue;
    std::unique_ptr<MemoryBuffer> b = readWithoutText(fd, start, size, name);
    if (!b)
      return false;
    MemoryBufferRef mb = b->getMemBufferRef();
    members.push_back({file, {mb, file, start, size, std::move(b)}});
  }
  if (foreign)
    warnForeign(path, foreignName);
  for (Member &m : members)
    pool.push_back(std::move(m));
  return true;
}

void LinkerDriver::addFile(StringRef path) {
  if (addInParts(path))
    return;
  std::optional<MemoryBufferRef> mb = readFile(path);
  if (!mb)
    return;
  switch (identify_magic(mb->getBuffer())) {
  case file_magic::archive: {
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
      file_magic magic = identify_magic(member->getBuffer());
      if (magic == file_magic::xcoff_object_32)
        pool.push_back({mb->getBufferIdentifier(), {*member, {}}});
      else if (isForeign(magic)) {
        if (!foreign)
          warnForeign(path, member->getBufferIdentifier());
        foreign = true;
      }
    }
    if (err)
      error(path + ": " + toString(std::move(err)));
    xcoff::ctx.archives.push_back(std::move(*aOr));
    return;
  }
  case file_magic::xcoff_object_32:
    objectFiles.push_back({*mb, {}});
    return;
  default:
    error(path + ": not a 32-bit XCOFF object or an archive");
    return;
  }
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
// A member can stand in for an import: the libraries are not asked here.
void LinkerDriver::selectMembers() {
  auto needed = [&](const Member &m) {
    return llvm::any_of(m.names.defined, [&](StringRef n) {
      CachedHashStringRef key(n);
      return wanted.count(key) && !defined.count(key);
    });
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (Member &m : pool) {
      if (m.linked)
        continue;
      if (!m.scanned) {
        m.names = scanNames(m.in.mb);
        m.scanned = true;
      }
      if (!needed(m))
        continue;
      if (ctx.arg.verbose)
        message("linking " + m.in.mb.getBufferIdentifier() + " of " +
                m.archive);
      addObject(m.in, m.archive, std::move(m.names));
      m.linked = true;
      changed = true;
      break;
    }
  }
  // Release the members that the program does not need.
  std::vector<Member>().swap(pool);
}

// Read an import index: {"LibName": {"func": [...], "data": [...],
// "weak": bool}, ...}. When two libraries export a name, InterfaceLib has it
// first, and Apple's private libraries (with names such as
// "Apple;Carbon;Networking", which export public calls again) last. CarbonLib
// is left out, or with --carbon comes before all others.
void LinkerDriver::readImports(StringRef path) {
  std::optional<MemoryBufferRef> mb = readFile(path);
  if (!mb)
    return;
  Expected<json::Value> v = json::parse(mb->getBuffer());
  if (!v) {
    error(path + ": " + toString(v.takeError()));
    return;
  }
  const json::Object *libs = v->getAsObject();
  if (!libs) {
    error(path + ": not an import index");
    return;
  }
  hasCarbon |= libs->get("CarbonLib") != nullptr;
  std::vector<StringRef> order;
  for (const auto &kv : *libs)
    if (ctx.arg.carbon || kv.first != "CarbonLib")
      order.push_back(kv.first);
  auto rank = [](StringRef n) {
    return std::tuple(n != "CarbonLib", n != "InterfaceLib", n.contains(';'),
                      n);
  };
  llvm::sort(order,
             [&](StringRef a, StringRef b) { return rank(a) < rank(b); });
  for (StringRef lib : order) {
    const json::Object *o = libs->getObject(lib);
    if (!o) {
      error(path + ": bad entry for " + lib);
      continue;
    }
    bool weak = false;
    if (const json::Value *w = o->get("weak")) {
      if (std::optional<bool> b = w->getAsBoolean())
        weak = *b;
      else
        error(path + ": \"weak\" of " + lib + " is not true or false");
    }
    for (StringRef kind : {"func", "data"}) {
      const json::Array *names = o->getArray(kind);
      if (!names)
        continue;
      for (const json::Value &n : *names) {
        // An object has the name in the character set of its source file. That
        // is Mac OS Roman where the library's name is not ASCII.
        std::optional<std::string> name;
        if (std::optional<StringRef> s = n.getAsString())
          name = toMacRoman(*s);
        if (!name)
          continue;
        auto [it, inserted] = ctx.exports.try_emplace(*name, nullptr);
        if (!inserted)
          continue;
        auto *sym = make<ImportSym>();
        sym->lib = lib.str();
        sym->name = *name;
        sym->func = kind == "func";
        sym->weak = weak;
        it->second = sym;
      }
    }
  }
}

// Read the library that the program is for its plug-ins (--plugin-host): an
// import index with one library, all of whose functions and data the program
// exports. The program's fragment gets the library's name. The Code Fragment
// Manager looks for an import library first among the fragments that the
// process has, so a plug-in that was linked with the same index gets the
// program's own functions.
void LinkerDriver::readPluginHost() {
  Config &c = ctx.arg;
  std::optional<MemoryBufferRef> mb = readFile(c.pluginHost);
  if (!mb)
    return;
  Expected<json::Value> v = json::parse(mb->getBuffer());
  if (!v) {
    error(c.pluginHost + ": " + toString(v.takeError()));
    return;
  }
  const json::Object *libs = v->getAsObject();
  const json::Object *lib =
      libs && libs->size() == 1 ? libs->begin()->second.getAsObject() : nullptr;
  if (!lib) {
    error(c.pluginHost + ": not an import index with one library");
    return;
  }
  std::optional<std::string> name = toMacRoman(libs->begin()->first);
  if (!name) {
    error(c.pluginHost + ": the library's name has a character that Mac OS "
                         "Roman does not have");
    return;
  }
  c.fragmentName = *name;
  for (StringRef kind : {"func", "data"})
    if (const json::Array *names = lib->getArray(kind))
      for (const json::Value &n : *names)
        if (std::optional<StringRef> name = n.getAsString())
          c.exportNames.push_back(name->str());
}

// Say what each symbol that no object defines is: one of the bounds of the
// constructor and destructor tables, an import, or (for a Toolbox function
// that no library exports) a function of the program. What is left is an
// error where live code uses it, or 0 where all references are weak.
void LinkerDriver::resolveUndefined() {
  for (auto &e : xcoff::ctx.symtab) {
    Symbol *s = e.second;
    if (s->kind != Symbol::Undefined)
      continue;
    if (llvm::is_contained(tableSymbols, s->name)) {
      s->kind = Symbol::Defined;
      s->csect = ctx.tables; // makeTables sets the offset
      continue;
    }
    StringRef bare = s->name;
    bool code = bare.consume_front(".");
    bool toolbox = bare.consume_front(importPrefix);
    // A call to a name that is data in the program is a mistake, not a call
    // to a library's function of that name (Writer.cpp, resolve).
    if (code && !toolbox) {
      Symbol *data = symtabFind(bare);
      if (data && data->kind == Symbol::Defined)
        continue;
    }
    auto it = ctx.exports.find(bare);
    if (it != ctx.exports.end()) {
      s->kind = Symbol::Imported;
      ctx.imports[s] = {it->second, code};
      continue;
    }
    if (!toolbox)
      continue;
    Symbol *alt = symtabFind(((code ? "." : "") + bare).str());
    if (alt && alt->kind == Symbol::Defined) {
      s->kind = Symbol::Defined;
      s->csect = alt->csect;
      s->offset = alt->offset;
    }
  }
}

namespace {
// Which table a csect belongs to by its name: 0 none, 1 .preinit_array,
// 2 .init_array, 3 .fini_array. A name that only begins with the table's
// (picolibc's .fini_array_onexit) is part of it too.
int tableOf(StringRef name) {
  int n = 0;
  for (StringRef t : {".preinit_array", ".init_array", ".fini_array"}) {
    ++n;
    if (name.starts_with(t))
      return n;
  }
  return 0;
}

// clang's sinit/sterm priority of a C/GNU priority (mapToSinitPriority in
// PPCAsmPrinter.cpp), which keeps their order; beyond 65535, after it.
uint64_t sinitPriority(uint64_t p) {
  if (p <= 20)
    return p;
  if (p < 81)
    return 20 + (p - 20) * 16;
  if (p <= 1124)
    return 1004 + (p - 81);
  if (p < 64512)
    return 2047 + (p - 1124) * 33878;
  if (p <= 65535)
    return 2147482625u + (p - 64512);
  return 0x80000000u + std::min<uint64_t>(p - 65535, 0x7fffffff);
}

// Where a table csect goes among the __sinit/__sterm descriptors, which
// are ordered by the priority in their names. As code-ld orders the same
// sections (MacCode/Driver.cpp, priorityOf): .init_array.101 by its number;
// .init_array, where clang puts the constructors without a priority, at the
// default one (65535); and after all others a name that only begins with
// the table's, such as .fini_array_onexit. GNU linker scripts put those
// last (KEEP (*(.fini_array*)) after the sorted ones), so that
// __libc_fini_array, which walks the table backwards, runs the atexit
// functions before the destructors.
uint64_t tableKey(StringRef name) {
  for (StringRef t : {".preinit_array", ".init_array", ".fini_array"})
    if (name.starts_with(t) && name != t && name.substr(t.size(), 1) != ".")
      return uint64_t(1) << 32;
  StringRef tail = name.substr(name.rfind('.') + 1);
  uint64_t p;
  if (tail.empty() || !llvm::all_of(tail, isDigit) || tail.getAsInteger(10, p))
    return sinitPriority(65535);
  return sinitPriority(p);
}
} // namespace

// Build the constructor and destructor tables, which the C library runs
// from __init_array_start to __init_array_end and from __fini_array_end
// back to __fini_array_start. clang names each static constructor's
// descriptor __sinit<priority>_... and each destructor's __sterm<priority>_...,
// with the priority as 8 hex digits, for the AIX binder to collect; a csect
// named .preinit_array..., .init_array... or .fini_array... (a pointer that
// the program puts there itself) is part of its table too, as it is in
// ELF. Each table is ordered by priority, lowest first, and then in link
// order. Such a csect stays whenever its object is linked, in the data
// section even when it is read-only (a const pointer is an XMC_RO csect in
// .text with -mxcoff-roptrs): only data can hold a pointer that the loader
// relocates.
void LinkerDriver::makeTables() {
  struct Entry {
    uint64_t key;
    Symbol *desc;     // a __sinit or __sterm descriptor
    InputCsect *data; // or a csect of pointers
  };
  std::vector<Entry> lists[4];
  DenseSet<Symbol *> seen;
  for (ObjFile *f : xcoff::ctx.objects) {
    for (const SymRef &r : f->syms) {
      Symbol *s = r.sym;
      if (!s || !r.csect || s->kind != Symbol::Defined ||
          s->csect->smc != XCOFF::XMC_DS)
        continue;
      bool init = s->name.starts_with("__sinit");
      if (!init && !s->name.starts_with("__sterm"))
        continue;
      uint32_t priority;
      if (s->name.substr(7, 8).getAsInteger(16, priority) ||
          !seen.insert(s).second)
        continue;
      lists[init ? 2 : 3].push_back({priority, s, nullptr});
    }
    for (InputCsect *c : f->csects) {
      int t = tableOf(c->name);
      if (t && c->symType == XCOFF::XTY_SD &&
          (c->smc == XCOFF::XMC_RW || c->smc == XCOFF::XMC_RO) &&
          c->out != OutKind::Discard && c->size && c->size % 4 == 0)
        lists[t].push_back({tableKey(c->name), nullptr, c});
    }
  }

  // The pieces in order. A run of descriptors goes into one linker-made
  // csect: a program without table csects of its own (other than
  // .fini_array_onexit) has its tables in one, as before.
  InputCsect *run = ctx.tables;
  run->size = 0;
  ctx.tableParts = {run};
  uint32_t pos = 0, bounds[4][2] = {};
  for (int t = 1; t <= 3; ++t) {
    llvm::stable_sort(
        lists[t], [](const Entry &a, const Entry &b) { return a.key < b.key; });
    bounds[t][0] = pos;
    for (const Entry &e : lists[t]) {
      if (e.data) {
        readContents(e.data);
        e.data->out = OutKind::Data;
        e.data->alignLog2 = 2;
        ctx.tableParts.push_back(e.data);
        pos += e.data->size;
        run = nullptr;
        continue;
      }
      if (!run) {
        run = make<InputCsect>(*ctx.tables);
        run->size = 0;
        ctx.tableParts.push_back(run);
      }
      ctx.tableSlots[run].push_back(e.desc);
      run->size += 4;
      pos += 4;
    }
    bounds[t][1] = pos;
  }

  for (StringRef name : tableSymbols) {
    Symbol *s = symtabFind(name);
    if (!s || s->kind != Symbol::Defined || s->csect != ctx.tables)
      continue;
    s->offset = StringSwitch<uint32_t>(name)
                    .Case("__preinit_array_start", bounds[1][0])
                    .Case("__preinit_array_end", bounds[1][1])
                    .Case("__init_array_start", bounds[2][0])
                    .Case("__init_array_end", bounds[2][1])
                    .Case("__bothinit_array_start", bounds[1][0])
                    .Case("__bothinit_array_end", bounds[2][1])
                    .Case("__fini_array_start", bounds[3][0])
                    .Case("__fini_array_end", bounds[3][1]);
  }
}

// The archives of the C and C++ libraries. Their Toolbox calls work from any
// thread: they let the main thread make them.
static bool isLibrary(const ObjFile *f) {
  StringRef name = sys::path::filename(f->archiveName);
  return llvm::is_contained({"libc.a", "libmacos.a", "libmacconsole.a",
                             "libmacrt.a", "libmactask.a", "libunwind.a",
                             "libc++.a", "libc++abi.a"},
                            name);
}

// Mark the csects that the program reaches. A reference by name goes to the
// chosen definition, so of the copies of a weak csect (an inline function,
// a template, type information) only that one stays.
//
// It also sees whether the program's own code calls the Toolbox, which only
// the main thread may do. Without such a call main runs in a preemptive task.
// What a program loads with dlopen cannot be seen here, so that counts too.
// So does a program that may jump out of a signal handler: the main thread
// runs the handlers, and cannot jump into the task's stack.
void LinkerDriver::markLive() {
  std::vector<InputCsect *> work;
  // Without --gc-sections every csect stays, also the copies of a common
  // symbol that another object's definition replaced.
  std::vector<InputCsect *> all;
  for (ObjFile *f : xcoff::ctx.objects)
    for (InputCsect *c : f->csects)
      if (c->live || !ctx.arg.gc)
        all.push_back(c);
  for (InputCsect *c : all)
    c->live = false;

  auto mark = [&](InputCsect *c) {
    if (c && !c->live) {
      c->live = true;
      work.push_back(c);
    }
  };
  for (InputCsect *c : all)
    if (!ctx.arg.gc || c->isTOCAnchor())
      mark(c);
  for (InputCsect *c : ctx.tableParts) {
    if (c->file) {
      mark(c);
      continue;
    }
    c->live = true;
    for (Symbol *s : ctx.tableSlots.lookup(c))
      mark(s->csect);
  }
  if (!ctx.arg.entry.empty())
    mark(symtabFind(ctx.arg.entry)->csect);
  for (const std::string &name : ctx.arg.exportNames)
    mark(symtabFind(name)->csect);
  if (ctx.arg.segmentSize)
    for (StringRef name : {segmentFaultName, segmentConfigName})
      mark(symtabFind(name)->csect);

  bool toolbox = false; // the program's own code calls the Toolbox
  Symbol *jumps = nullptr, *handles = nullptr; // longjmp; signal, sigaction
  DenseSet<Symbol *> told;
  while (!work.empty()) {
    InputCsect *c = work.back();
    work.pop_back();
    for (const xcoff::Reloc &r : c->relocs) {
      const SymRef &ref = c->file->syms[r.symIdx];
      if (!ref.sym)
        mark(ref.csect);
      else if (ref.sym->kind == Symbol::Defined) {
        mark(ref.sym->csect);
        StringRef name = ref.sym->name;
        name.consume_front("."); // the code, and without it the descriptor
        if (name == "dlopen" && !isLibrary(c->file)) {
          toolbox = true;
          if (ctx.arg.verbose && told.insert(ref.sym).second)
            message("may call the Toolbox: " + toString(c->file) +
                    " uses dlopen");
        }
        if (!isLibrary(c->file)) {
          if (name == "longjmp")
            jumps = ref.sym;
          else if (name == "signal" || name == "sigaction")
            handles = ref.sym;
        }
      } else if (ref.sym->kind == Symbol::Imported && !isLibrary(c->file)) {
        // Of the system's libraries only these are for any thread.
        StringRef lib = ctx.imports.lookup(ref.sym).sym->lib;
        if (lib == "MathLib" || lib == "MPLibrary")
          continue;
        toolbox = true;
        if (ctx.arg.verbose && told.insert(ref.sym).second)
          message("calls the Toolbox: " + toString(c->file) + " uses " +
                  ref.sym->name + " of " + lib);
      }
    }
  }
  if (jumps && handles) {
    toolbox = true;
    if (ctx.arg.verbose)
      message("may jump out of a signal handler: the program uses longjmp and " +
              handles->name.ltrim('.'));
  }
  if (!ctx.arg.mainTask)
    ctx.arg.mainTask = !toolbox && !ctx.arg.stackPaint; // paints that stack
}

void LinkerDriver::linkerMain(ArrayRef<const char *> args) {
  if (!parseArgs(args))
    return;
  Config &c = ctx.arg;

  // The import index is imports.json in a library directory, unless
  // --imports names it.
  if (c.importFiles.empty()) {
    for (const std::string &dir : c.searchPaths) {
      SmallString<128> p(dir);
      sys::path::append(p, "imports.json");
      if (sys::fs::exists(p)) {
        c.importFiles.push_back(std::string(p));
        break;
      }
    }
  }
  for (const std::string &path : c.importFiles)
    readImports(path);
  if (c.carbon && !c.importFiles.empty() && !hasCarbon && !errorCount())
    error(c.importFiles.back() + ": has no CarbonLib, which --carbon needs");
  if (!c.pluginHost.empty())
    readPluginHost();

  ctx.tables = make<InputCsect>();
  ctx.tables->name = "__array_tables";
  ctx.tables->smc = XCOFF::XMC_RW;
  ctx.tables->symType = XCOFF::XTY_SD;
  ctx.tables->alignLog2 = 2;
  ctx.tables->out = OutKind::Data;

  for (const std::string &in : inputs) {
    StringRef s = in;
    if (s.consume_front("-l"))
      addLibrary(s);
    else
      addFile(s);
  }
  if (errorCount())
    return;

  // The objects named on the command line, then the archive members that
  // they and the entry point need.
  for (Input &in : objectFiles)
    addObject(in, "", scanNames(in.mb));
  if (!c.entry.empty())
    wanted.insert(CachedHashStringRef(saver().save(c.entry)));
  for (const std::string &name : c.exportNames)
    wanted.insert(CachedHashStringRef(saver().save(name)));
  if (c.segmentSize) {
    wanted.insert(CachedHashStringRef(segmentFaultName));
    wanted.insert(CachedHashStringRef(segmentConfigName));
  }
  selectMembers();
  if (errorCount())
    return;

  resolveUndefined();
  makeTables();

  if (!c.entry.empty()) {
    Symbol *e = symtabFind(c.entry);
    if (!e || e->kind != Symbol::Defined) {
      error("entry point " + c.entry + " is not defined");
      return;
    }
    if (e->csect->smc != XCOFF::XMC_DS) {
      error("entry point " + c.entry + " has no function descriptor");
      return;
    }
  }
  for (const std::string &name : c.exportNames) {
    Symbol *s = symtabFind(name);
    if (!s || s->kind != Symbol::Defined)
      error("exported symbol " + name + " is not defined");
  }
  if (c.segmentSize)
    for (StringRef name : {segmentFaultName, segmentConfigName}) {
      Symbol *s = symtabFind(name);
      if (!s || s->kind != Symbol::Defined)
        error("--segment-size needs the C library's " + name);
    }
  if (errorCount())
    return;

  markLive();
  writeResult();
}
} // namespace

bool link(ArrayRef<const char *> args, raw_ostream &stdoutOS,
          raw_ostream &stderrOS, bool exitEarly, bool disableOutput) {
  auto *context = new CommonLinkerContext;
  context->e.initialize(stdoutOS, stderrOS, exitEarly, disableOutput);
  context->e.cleanupCallback = []() {
    ctx.reset();
    xcoff::ctx.reset();
  };
  context->e.logName = args::getFilenameWithoutExe(args[0]);
  context->e.errorLimitExceededMsg = "too many errors emitted, stopping now";

  ctx.reset();
  xcoff::ctx.reset();
  LinkerDriver().linkerMain(args);
  return errorCount() == 0;
}
} // namespace lld::pef
