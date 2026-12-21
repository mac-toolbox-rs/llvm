//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

// This test checks that a catch clause does not take an exception of another
// type. Each exception reaches its handler only after the personality routine
// has read one or more other entries of the type table. On XCOFF targets the
// entries are offsets from the TOC base: with a wrong base, the first catch
// clause took every exception.

// UNSUPPORTED: no-exceptions

#include <cassert>

struct Base {
  virtual ~Base() {}
};
struct Derived : Base {};
struct Other {
  virtual ~Other() {}
};

static void throw_it(int what) {
  switch (what) {
  case 0:
    throw 1;
  case 1:
    throw 'c';
  case 2:
    throw 2.5;
  case 3:
    throw Base();
  case 4:
    throw Derived();
  case 5:
    throw static_cast<const char*>("text");
  case 6:
    throw Other();
  default:
    throw 7L;
  }
}

// The clauses of one frame, in an order in which most exceptions pass others.
static int one_frame(int what) {
  try {
    throw_it(what);
  } catch (int i) {
    assert(i == 1);
    return 0;
  } catch (char c) {
    assert(c == 'c');
    return 1;
  } catch (double d) {
    assert(d == 2.5);
    return 2;
  } catch (Derived&) {
    return 4;
  } catch (Base&) {
    return 3;
  } catch (const char* s) {
    assert(s[0] == 't');
    return 5;
  } catch (...) {
    return 6;
  }
  return -1;
}

// The frame that calls throw_it catches other types only.
static int two_frames(int what) {
  try {
    try {
      throw_it(what);
    } catch (unsigned) {
      return -2;
    } catch (Other*) {
      return -3;
    }
  } catch (Other&) {
    return 6;
  } catch (Base&) {
    return 3;
  } catch (...) {
    return 7;
  }
  return -1;
}

int main(int, char**) {
  for (int i = 0; i != 7; ++i)
    assert(one_frame(i) == i);
  assert(one_frame(7) == 6);

  assert(two_frames(0) == 7);
  assert(two_frames(2) == 7);
  assert(two_frames(3) == 3);
  assert(two_frames(4) == 3);
  assert(two_frames(5) == 7);
  assert(two_frames(6) == 6);

  return 0;
}
