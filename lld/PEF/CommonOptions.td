//===- CommonOptions.td ---------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The options that the two linkers for classic Mac OS, pef-ld and code-ld,
// have in common.
//
//===----------------------------------------------------------------------===//

include "llvm/Option/OptParser.td"

class F<string name> : Flag<["--"], name>;

multiclass Eq<string name, string metavar, string help> {
  def NAME : Separate<["--"], name>, MetaVarName<metavar>, HelpText<help>;
  def NAME#_eq : Joined<["--"], name#"=">, Alias<!cast<Separate>(NAME)>;
}

def o : JoinedOrSeparate<["-"], "o">, MetaVarName<"<file>">,
        HelpText<"Write the Mac file here, in MacBinary form">;
def L : JoinedOrSeparate<["-"], "L">, MetaVarName<"<dir>">,
        HelpText<"Search this directory for libraries">;
def l : JoinedOrSeparate<["-"], "l">, MetaVarName<"<name>">,
        HelpText<"Link the library lib<name>.a">;

defm name : Eq<"name", "<name>", "The Mac file's name">;
defm creator : Eq<"creator", "<code>", "The Mac file's creator (four question marks)">;
defm type : Eq<"type", "<code>", "The Mac file's type (APPL)">;
defm map : Eq<"map", "<file>", "Write a link map here">;
defm debug_file : Eq<"debug-file", "<file>",
                     "Write the symbols and the DWARF here">;
defm size : Eq<"size", "<KiB>", "The memory partition the program asks for">;
defm min_size : Eq<"min-size", "<KiB>",
                   "The smallest partition the program accepts">;
defm stack : Eq<"stack", "<bytes>", "The size of the stack">;
def stack_paint : F<"stack-paint">,
                  HelpText<"Fill the stack to measure its use">;
def background_only : F<"background-only">,
                      HelpText<"The program has no user interface">;
def gc_sections : F<"gc-sections">,
                  HelpText<"Remove what nothing refers to (default)">;
def no_gc_sections : F<"no-gc-sections">, HelpText<"Keep everything">;
def verbose : F<"verbose">, HelpText<"Say what is linked">;
def version : F<"version">, HelpText<"Print the version and exit">;
def v : Flag<["-"], "v">, HelpText<"Print the version">;
def help : F<"help">, HelpText<"Print this help">;
def : Flag<["-"], "h">, Alias<help>;

// The C library's memory plan (MemoryPlan.h).
def grp_memory : OptionGroup<"memory">, HelpText<"MEMORY PLAN">;
let Group = grp_memory in {
defm pool : Eq<"pool", "<KiB>", "The heap's memory at start-up">;
defm pool_min : Eq<"pool-min", "<KiB>", "The least of it">;
defm toolbox : Eq<"toolbox", "<KiB>", "Memory left to the Toolbox">;
defm threads : Eq<"threads", "<count>", "The number of threads">;
defm thread_stack : Eq<"thread-stack", "<KiB>", "The stack of a thread">;
defm proxies : Eq<"proxies", "<count>", "The number of proxy threads">;
defm overflow_max : Eq<"overflow-max", "<KiB>",
                       "Memory to take from outside the partition">;
defm mem_flags : Eq<"mem-flags", "<list>", "Flags of the memory plan">;
defm program_size : Eq<"program-size", "<KiB>,<KiB>",
                       "The partition of the program's own SIZE resource">;
}
