//===- MacFile.cpp --------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MacFile.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include <chrono>
#include <map>

using namespace llvm;
using namespace llvm::support::endian;

namespace lld::pef {
static void put16(std::vector<uint8_t> &v, uint16_t x) {
  v.push_back(x >> 8);
  v.push_back(x);
}

static void put32(std::vector<uint8_t> &v, uint32_t x) {
  put16(v, x >> 16);
  put16(v, x);
}

static void putBytes(std::vector<uint8_t> &v, StringRef s) {
  v.insert(v.end(), s.bytes_begin(), s.bytes_end());
}

// The characters 0x80 to 0xff of Mac OS Roman.
static constexpr uint16_t macRomanTable[128] = {
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, 0x00E0,
    0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8, 0x00EA, 0x00EB,
    0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3, 0x00F2, 0x00F4, 0x00F6,
    0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC, 0x2020, 0x00B0, 0x00A2, 0x00A3,
    0x00A7, 0x2022, 0x00B6, 0x00DF, 0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8,
    0x2260, 0x00C6, 0x00D8, 0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5,
    0x2202, 0x2211, 0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6,
    0x00F8, 0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153, 0x2013,
    0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA, 0x00FF, 0x0178,
    0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02, 0x2021, 0x00B7, 0x201A,
    0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, 0x00CB, 0x00C8, 0x00CD, 0x00CE,
    0x00CF, 0x00CC, 0x00D3, 0x00D4, 0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9,
    0x0131, 0x02C6, 0x02DC, 0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD,
    0x02DB, 0x02C7,
};

std::optional<std::string> toMacRoman(StringRef s, std::string *bad) {
  std::string out;
  const UTF8 *p = s.bytes_begin(), *end = s.bytes_end();
  while (p != end) {
    if (*p < 0x80) {
      out.push_back(*p++);
      continue;
    }
    UTF32 c;
    if (convertUTF8Sequence(&p, end, &c, strictConversion) != conversionOK) {
      if (bad)
        *bad = "invalid UTF-8";
      return std::nullopt;
    }
    const uint16_t *it = llvm::find(macRomanTable, c);
    if (it == std::end(macRomanTable)) {
      if (bad)
        *bad = "U+" + utohexstr(c, /*LowerCase=*/false, /*Width=*/4);
      return std::nullopt;
    }
    out.push_back(0x80 + (it - macRomanTable));
  }
  return out;
}

std::string macRomanOption(StringRef option, StringRef value) {
  std::string bad;
  if (std::optional<std::string> s = toMacRoman(value, &bad))
    return *s;
  error(option + " " + value + ": has a character that Mac OS Roman does not " +
        "have (" + bad + ")");
  return std::string();
}

std::string macFileName(StringRef name, StringRef outputFile) {
  if (!name.empty())
    return macRomanOption("--name", name);
  // Leading dots do not start an extension: the name of ".bin" is ".bin".
  StringRef file = sys::path::filename(outputFile);
  size_t dots = std::min(file.find_first_not_of('.'), file.size());
  size_t ext = file.rfind('.');
  if (ext != StringRef::npos && ext > dots)
    file = file.take_front(ext);
  std::string bad;
  if (std::optional<std::string> s = toMacRoman(file, &bad))
    return *s;
  error("the name of the output file, " + file +
        ", has a character that Mac OS Roman does not have (" + bad +
        "): give --name");
  return std::string();
}

void checkOutputPaths(ArrayRef<std::pair<StringRef, StringRef>> outputs) {
  // The same file by another name: a path with ./ or from the root, or, when
  // both exist, a link or another case.
  auto same = [](StringRef a, StringRef b) {
    SmallString<128> x(a), y(b);
    for (SmallString<128> *p : {&x, &y}) {
      sys::fs::make_absolute(*p);
      sys::path::remove_dots(*p);
    }
    return x == y || (sys::fs::is_regular_file(a) && sys::fs::equivalent(a, b));
  };
  for (size_t i = 0; i < outputs.size(); ++i)
    for (size_t j = 0; j < i; ++j)
      if (!outputs[i].second.empty() && !outputs[j].second.empty() &&
          outputs[i].second != "/dev/null" &&
          same(outputs[i].second, outputs[j].second))
        error(outputs[j].first + " and " + outputs[i].first +
              " write the same file: " + outputs[i].second);
}

std::string fourCC(StringRef s) {
  std::string r = s.substr(0, 4).str();
  r.resize(4, ' ');
  return r;
}

std::vector<uint8_t> makeCfrg(StringRef name, uint32_t stack, uint32_t length) {
  name = name.substr(0, 255);
  std::vector<uint8_t> v;
  // The header: reserved words, version 1, more reserved words, one member.
  put32(v, 0);
  put32(v, 0);
  put16(v, 0);
  put16(v, 1);
  for (int i = 0; i < 4; ++i)
    put32(v, 0);
  put16(v, 0);
  put16(v, 1);
  // The member: a PowerPC application in the whole data fork.
  uint32_t size = alignTo(42 + 1 + name.size(), 4);
  size_t start = v.size();
  putBytes(v, "pwpc");
  put16(v, 0);    // reserved
  v.push_back(0); // update level
  v.push_back(0);
  put32(v, 0);      // current version
  put32(v, 0);      // old definition version
  put32(v, stack);  // application stack size
  put16(v, 0);      // application library directory
  v.push_back(1);   // an application
  v.push_back(1);   // in the data fork
  put32(v, 0);      // offset
  put32(v, length); // 0: to the end of the fork
  put32(v, 0);
  put16(v, 0);
  put16(v, 0);
  put16(v, size);
  v.push_back(name.size());
  putBytes(v, name);
  v.resize(start + size);
  return v;
}

std::vector<uint8_t> makeSize(uint32_t kb, uint32_t minKB,
                              bool backgroundOnly) {
  // canBackground, doesActivateOnFGSwitch, is32BitCompatible and
  // isHighLevelEventAware.
  uint16_t flags = 0x1000 | 0x0800 | 0x0080 | 0x0040;
  if (backgroundOnly)
    flags |= 0x0400;
  std::vector<uint8_t> v;
  put16(v, flags);
  put32(v, kb * 1024);
  put32(v, minKB * 1024);
  return v;
}

std::vector<uint8_t> makeResourceFork(ArrayRef<Resource> resources) {
  std::vector<uint8_t> data;
  // Type -> (id, offset of the data), with the types in order of appearance.
  std::vector<std::string> types;
  std::map<std::string, std::vector<std::pair<int16_t, uint32_t>>> refs;
  for (const Resource &r : resources) {
    if (data.size() > 0xffffff) {
      error("the resource " + r.type + " " + Twine(r.id) +
            " would start more than 16 MiB into the resource fork");
      return {};
    }
    if (!refs.count(r.type))
      types.push_back(r.type);
    refs[r.type].push_back({r.id, (uint32_t)data.size()});
    put32(data, r.data.size());
    data.insert(data.end(), r.data.begin(), r.data.end());
  }

  std::vector<uint8_t> typeList, refLists;
  put16(typeList, types.size() - 1);
  uint32_t refBase = 2 + 8 * types.size();
  for (const std::string &t : types) {
    putBytes(typeList, t);
    put16(typeList, refs[t].size() - 1);
    put16(typeList, refBase + refLists.size());
    for (auto [id, off] : refs[t]) {
      put16(refLists, id);
      put16(refLists, 0xffff); // no name
      put32(refLists, off);    // 24 bits, after 8 of attributes
      put32(refLists, 0);
    }
  }

  uint32_t mapSize = 28 + typeList.size() + refLists.size();
  std::vector<uint8_t> fork;
  put32(fork, 256);
  put32(fork, 256 + data.size());
  put32(fork, data.size());
  put32(fork, mapSize);
  fork.resize(256);
  fork.insert(fork.end(), data.begin(), data.end());
  // The map: a copy of the header, then the offsets of its two lists.
  size_t map = fork.size();
  fork.insert(fork.end(), fork.begin(), fork.begin() + 16);
  fork.resize(map + 24);
  put16(fork, 28);
  put16(fork, mapSize);
  fork.insert(fork.end(), typeList.begin(), typeList.end());
  fork.insert(fork.end(), refLists.begin(), refLists.end());
  return fork;
}

static uint16_t crc16(ArrayRef<uint8_t> b) {
  uint16_t crc = 0;
  for (uint8_t x : b) {
    crc ^= x << 8;
    for (int i = 0; i < 8; ++i)
      crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
  }
  return crc;
}

std::vector<uint8_t> makeMacBinaryHeader(StringRef name, StringRef type,
                                         StringRef creator, uint32_t dataSize,
                                         uint32_t resourceSize) {
  std::vector<uint8_t> h(128);
  name = name.substr(0, 63);
  h[1] = name.size();
  memcpy(&h[2], name.data(), name.size());
  memcpy(&h[65], fourCC(type).data(), 4);
  memcpy(&h[69], fourCC(creator).data(), 4);
  uint64_t now;
  std::optional<std::string> epoch = sys::Process::GetEnv("SOURCE_DATE_EPOCH");
  if (epoch && !epoch->empty() && StringRef(*epoch).getAsInteger(10, now)) {
    error("SOURCE_DATE_EPOCH is not a number: " + *epoch);
    return {};
  }
  if (!epoch || epoch->empty())
    now = std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch())
              .count();
  now += 2082844800; // seconds from 1904 to 1970
  write32be(&h[83], dataSize);
  write32be(&h[87], resourceSize);
  write32be(&h[91], now);
  write32be(&h[95], now);
  h[122] = h[123] = 129;
  write16be(&h[124], crc16(ArrayRef(h).take_front(124)));
  return h;
}

std::vector<uint8_t> makeMacBinary(StringRef name, StringRef type,
                                   StringRef creator, ArrayRef<uint8_t> dfork,
                                   ArrayRef<uint8_t> rfork) {
  std::vector<uint8_t> h =
      makeMacBinaryHeader(name, type, creator, dfork.size(), rfork.size());
  for (ArrayRef<uint8_t> fork : {dfork, rfork}) {
    h.insert(h.end(), fork.begin(), fork.end());
    h.resize(alignTo(h.size(), 128));
  }
  return h;
}
} // namespace lld::pef
