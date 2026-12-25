//===- Options.td ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

include "CommonOptions.td"

def e : JoinedOrSeparate<["-"], "e">, MetaVarName<"<symbol>">,
        HelpText<"The function where the program starts (main)">;
def entry : Separate<["--"], "entry">, Alias<e>;
def entry_eq : Joined<["--"], "entry=">, Alias<e>;
defm imports : Eq<"imports", "<file>",
    "An import index: a JSON file with what the shared libraries export "
    "(default: imports.json in a -L directory); the first with a name counts">;
defm pef : Eq<"pef", "<file>", "Write the bare PEF container here">;
def main_task : F<"main-task">,
    HelpText<"Run main in a preemptive task (default: when the program's own "
             "code does not call the Toolbox or dlopen, nor both longjmp and "
             "signal or sigaction)">;
def no_main_task : F<"no-main-task">,
    HelpText<"Run main on the main thread, beside the other programs only "
             "when it waits">;
def carbon : F<"carbon">, HelpText<"Import from CarbonLib before others">;
def shared : F<"shared">, HelpText<"Write a library or a plug-in">;
defm export : Eq<"export", "<symbol>", "Export this symbol">;
defm plugin_host : Eq<"plugin-host", "<file>",
    "An import index with one library: export its names, for plug-ins">;
defm segment_size : Eq<"segment-size", "<KiB>",
    "Cut the code into segments of this size, loaded when they are called">;
defm segment_order : Eq<"segment-order", "<file>",
    "The order of the functions in the segments">;
def segment_trace : F<"segment-trace">,
    HelpText<"Let the program write the functions that it calls">;
defm resident : Eq<"resident", "<glob>",
    "Keep these functions in memory, not in a segment">;
